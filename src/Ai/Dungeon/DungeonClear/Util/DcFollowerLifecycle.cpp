/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcFollowerLifecycle.h"

#include "DungeonClearUtil.h"   // DC_PULL_* log macros

#include "DungeonClearMath.h"
#include "DungeonClearTuning.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLabTap.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "AttackersValue.h"
#include "CellImpl.h"
#include "Config.h"
#include "Creature.h"
#include "CreatureGroups.h"
#include "GameObject.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "ItemTemplate.h"
#include "LootMgr.h"
#include "Log.h"
#include "ObjectMgr.h"
#include "InstanceScript.h"
#include "LootObjectStack.h"
#include "Map.h"
#include "ModelIgnoreFlags.h"
#include "MotionMaster.h"
#include "ObjectAccessor.h"
#include "Pet.h"
#include "PathGenerator.h"
#include "Player.h"
#include "PlayerbotAIConfig.h"
#include "Playerbots.h"
#include "PlayerbotAI.h"
#include "Chat.h"
#include "ServerFacade.h"
#include "Timer.h"
#include "World.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "Ai/Dungeon/DungeonClear/Util/ChunkedPathfinder.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonPathFollower.h"
#include "Ai/Dungeon/DungeonClear/Util/NavmeshSnap.h"
#include "Ai/Dungeon/DungeonClear/Value/DungeonClearLiveBossValue.h"

namespace
{
    // GUIDs of players that currently carry a DC follow-tank MoveFollow
    // generator. Mutated from the follow-tank action (bot AI update) and read by
    // the reaper (world update); both run on the world
    // thread today, but the set is tiny and the lock is uncontended, so guard it
    // anyway to stay correct if bot updates ever move off-thread.
    std::set<ObjectGuid> g_dcFollowingPlayers;
    std::mutex g_dcFollowingMutex;

    // One release schedule for passive followers and movement-only healer holds.
    DcCampHolds g_dcCampHolds;
    std::mutex g_dcPassiveMutex;

    // Followers are released from passive on a short delay AFTER the leader
    // commits the pull (flips to Engage), so the tank gets a head start on
    // threat before DPS pile on. Maps a follower GUID to the getMSTime()
    // deadline at which it drops passive. Only the graceful Engage transition is
    // delayed; a hard exit (run ended / paused / leader gone) and the
    // camp-safety valve release immediately. Guarded by g_dcPassiveMutex.
    std::map<ObjectGuid, uint32> g_dcPlayerReleaseAt;

    // Pets are released from passive on a further delay AFTER their owner: a pet
    // freed the instant its owner drops passive charges in and bodies the pack
    // before the tank has settled aggro, botching the pull. Maps a follower GUID
    // to the getMSTime() deadline at which its pet flips back to REACT_DEFENSIVE.
    // Guarded by g_dcPassiveMutex.
    std::map<ObjectGuid, uint32> g_dcPetReleaseAt;
}

// Flip any pets whose post-owner-release grace window has elapsed back to
// REACT_DEFENSIVE. Kept separate from the player sweep below because pet
// releases outlive g_dcCampHolds: the owner is dropped from the registry the
// instant it's freed, but its pet stays scheduled here for a few more seconds.
static void ReapPetReleases()
{
    std::vector<ObjectGuid> due;
    {
        std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
        if (g_dcPetReleaseAt.empty())
            return;
        uint32 const now = getMSTime();
        for (auto it = g_dcPetReleaseAt.begin(); it != g_dcPetReleaseAt.end();)
        {
            // getMSTime() wraps ~every 49 days; the signed-diff test stays
            // correct across the wrap where (now >= deadline) would not.
            if (int32(now - it->second) >= 0)
            {
                due.push_back(it->first);
                it = g_dcPetReleaseAt.erase(it);
            }
            else
                ++it;
        }
    }

    for (ObjectGuid guid : due)
    {
        Player* player = ObjectAccessor::FindPlayer(guid);
        if (!player || !player->IsInWorld())
            continue;
        if (Pet* pet = player->GetPet())
            pet->SetReactState(REACT_DEFENSIVE);
    }
}

void DcFollowerLifecycle::MarkFollowing(ObjectGuid player)
{
    std::lock_guard<std::mutex> lock(g_dcFollowingMutex);
    g_dcFollowingPlayers.insert(player);
}
void DcFollowerLifecycle::UnmarkFollowing(ObjectGuid player)
{
    std::lock_guard<std::mutex> lock(g_dcFollowingMutex);
    g_dcFollowingPlayers.erase(player);
}
void DcFollowerLifecycle::ReapOrphanedFollows()
{
    std::lock_guard<std::mutex> lock(g_dcFollowingMutex);
    if (g_dcFollowingPlayers.empty())
        return;

    for (auto it = g_dcFollowingPlayers.begin(); it != g_dcFollowingPlayers.end();)
    {
        Player* player = ObjectAccessor::FindPlayer(*it);

        // Player left the world (logged out, bot despawned): nothing to clear,
        // and the GUID would otherwise linger forever. Drop it.
        if (!player || !player->IsInWorld())
        {
            it = g_dcFollowingPlayers.erase(it);
            continue;
        }

        // AI still ticking -> its own follow-tank teardown owns this generator;
        // leave the mark in place and move on.
        if (GET_PLAYERBOT_AI(player))
        {
            ++it;
            continue;
        }

        // AI gone but the player is still in world (a self-bot toggled out of bot
        // mode). Cancel the leftover continuous follow so movement control reverts
        // to the human; a real player has no AI to self-heal it otherwise.
        if (player->GetMotionMaster() &&
            player->GetMotionMaster()->GetCurrentMovementGeneratorType() == FOLLOW_MOTION_TYPE)
        {
            if (player->isMoving())
                player->StopMoving();
            player->GetMotionMaster()->Clear();
            LOG_INFO("playerbots.dungeonclear",
                     "[DC:{}] reaped orphaned follow generator (self-bot left bot "
                     "mode) -> movement control returned to player",
                     player->GetName());
        }

        it = g_dcFollowingPlayers.erase(it);
    }
}
void DcFollowerLifecycle::EnsureTankBearForm(Player* bot)
{
    if (!bot || bot->getClass() != CLASS_DRUID)
        return;
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(bot);
    if (!botAI)
        return;
    // Already shifted into a bear form — nothing to do.
    if (botAI->HasAnyAuraOf(bot, "bear form", "dire bear form", nullptr))
        return;
    // Prefer dire bear form (more armor + the bear/dire-bear HP bonus); the
    // dire-bear action's alternatives fall back to plain bear form, but invoke
    // it explicitly too so an untrained dire bear still shifts.
    if (!botAI->DoSpecificAction("dire bear form", Event(), true))
        botAI->DoSpecificAction("bear form", Event(), true);
}

DcCampHolds::Kind DcFollowerLifecycle::CampHold(ObjectGuid follower)
{
    std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
    return g_dcCampHolds.Get(follower);
}

void DcFollowerLifecycle::ApplyFollowerPassive(Player* follower)
{
    if (!follower)
        return;
    PlayerbotAI* botAI = GET_PLAYERBOT_AI(follower);
    if (!botAI)
        return;

    if (CampHold(follower->GetGUID()) != DcCampHolds::Kind::None)
        return;

    // Fresh hold -> fresh camp-safety grace latch. The latch lives in the
    // follower's own pull-context copy and is never Reset() there (the FSM reset
    // runs on the leader), so a stale timestamp from a previous hold would
    // defeat PullSafetyGrace and fire the valve on the first qualifying tick.
    botAI->GetAiObjectContext()
        ->GetValue<DcPullContext&>(DcKey::PullContext)->Get().campSafetySince = 0;

    // Borrowing +stay also activates return-to-stay and evicts follow/guard.
    // Block autonomous chase in the two multipliers instead. No saved point or
    // player strategy is ours to change, even if orders change mid-pull.
    if (PlayerbotAI::IsHeal(follower))
    {
        {
            std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
            g_dcCampHolds.Add(follower->GetGUID(), DcCampHolds::Kind::Healer);
            g_dcPetReleaseAt.erase(follower->GetGUID());
        }
        DC_PULL_DEBUG("[DC:{}] advanced-pull: healer held at camp", follower->GetName());
        DcLabTap::Passive(follower->GetGUID().GetRawValue(), true);
        return;
    }

    // A passive the player set themselves is left entirely alone: don't add a
    // duplicate, and don't record it (so we never strip it on release).
    if (botAI->HasStrategy("passive", BOT_STATE_COMBAT))
        return;

    botAI->ChangeStrategy("+passive", BOT_STATE_COMBAT);
    if (Pet* pet = follower->GetPet())
        pet->SetReactState(REACT_PASSIVE);

    {
        std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
        g_dcCampHolds.Add(follower->GetGUID(), DcCampHolds::Kind::Passive);
        // Re-holding within the post-release grace window: cancel the pending
        // pet release so the pet we just set passive isn't flipped back.
        g_dcPetReleaseAt.erase(follower->GetGUID());
    }
    DcLabTap::Passive(follower->GetGUID().GetRawValue(), true);

    DC_PULL_DEBUG("[DC:{}] advanced-pull: held passive at camp", follower->GetName());
}
void DcFollowerLifecycle::RemoveFollowerPassive(Player* follower)
{
    if (!follower)
        return;

    DcCampHolds::Kind hold;
    {
        std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
        hold = g_dcCampHolds.Release(follower->GetGUID());
        if (hold == DcCampHolds::Kind::None)
            return;
        g_dcPlayerReleaseAt.erase(follower->GetGUID());
    }
    DcLabTap::Passive(follower->GetGUID().GetRawValue(), false);

    if (hold == DcCampHolds::Kind::Healer)
        return;  // no strategies or pet state to restore

    if (PlayerbotAI* botAI = GET_PLAYERBOT_AI(follower))
    {
        if (botAI->HasStrategy("passive", BOT_STATE_COMBAT))
            botAI->ChangeStrategy("-passive", BOT_STATE_COMBAT);

        // Hold the pet passive a little longer than its owner: releasing them in
        // lockstep lets the pet bolt in and pull aggro off the tank before he's
        // settled. Schedule the flip back to REACT_DEFENSIVE; ReapPetReleases
        // (ticked from ReapStrandedPassives) applies it once the delay elapses.
        // A non-positive delay reverts to the old immediate release.
        float const delaySec = DcSettings::GetFloat(follower, "PullPetReleaseDelay");
        if (delaySec > 0.0f && follower->GetPet())
        {
            std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
            g_dcPetReleaseAt[follower->GetGUID()] =
                getMSTime() + uint32(delaySec * 1000.0f);
        }
        else if (Pet* pet = follower->GetPet())
            pet->SetReactState(REACT_DEFENSIVE);

        DC_PULL_DEBUG("[DC:{}] advanced-pull: released from passive", follower->GetName());
    }
}
void DcFollowerLifecycle::ReapStrandedPassives()
{
    // Apply any due pet releases first: these persist after the owner has been
    // dropped from g_dcCampHolds, so they must run even when no holds remain.
    ReapPetReleases();

    std::vector<ObjectGuid> marked;
    {
        std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
        marked = g_dcCampHolds.Snapshot();
    }

    for (ObjectGuid guid : marked)
    {
        Player* player = ObjectAccessor::FindPlayer(guid);

        // Player gone, or its AI was deleted (self-bot left bot mode): we can no
        // longer drive a ChangeStrategy, so just drop the mark. The strategy was
        // never persisted to the DB (direct ChangeStrategy doesn't Save), so it
        // evaporates with the engine anyway.
        if (!player || !player->IsInWorld() || !GET_PLAYERBOT_AI(player))
        {
            std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
            g_dcCampHolds.Release(guid);
            g_dcPlayerReleaseAt.erase(guid);
            continue;
        }

        uint32 phase = 0;
        Position camp;
        bool const inPull = DcLeaderSignal::GetLeaderPullInfo(player, phase, camp);

        // Release this follower the moment the leader leaves a holding phase.
        // GetLeaderPullInfo returns true for Engage too (only Idle returns
        // false), so a plain !inPull test would keep the party passive through
        // the entire camp fight: the tank flips to Engage on arrival but only
        // drops to Idle out of combat — which never happens while it's tanking.
        // Gate on IsPullPhaseHolding instead so Engage releases the party (per
        // the DcPullPhase contract: "Idle and Engage release them"), along with
        // pull off / dc off / paused / leader gone. The single authoritative
        // teardown — fires regardless of the follower's own engine state.
        // A standing camp-safety release (the valve fired but the drag was KEPT —
        // see DcPullContext::SafetyRelease) strips the party's passive at once
        // even though the leader is still in a holding phase: the whole point of
        // the release is that the held followers fight back NOW.
        bool const released = DcLeaderSignal::IsLeaderPullHoldReleased(player);
        // A fresh scout aggro holds the party passive while the leader is still
        // at Idle (DcPullContext::scoutAggroMs — the gap before the maneuver's
        // first combat tick flips Idle -> Returning). GetLeaderCampHold is the
        // one authority on that; without asking it, this reaper stripped the
        // hold the follower actions had just applied, every tick (Pull Lab,
        // scout-aggro-while-idle: ~216 on/off flips in 2.5s, a DPS opening on
        // the Waiter mid-flap) — undoing ee6a971f.
        Position holdCamp;
        bool holdPassive = false;
        bool const scoutHold = !released && phase == static_cast<uint32>(DcPullPhase::Idle) &&
                               DcLeaderSignal::GetLeaderCampHold(player, holdCamp, holdPassive) && holdPassive;
        if (!scoutHold && (!inPull || !DcLeaderSignal::IsPullPhaseHolding(phase) || released))
        {
            // The graceful pull commit (leader reached camp and flipped to
            // Engage, so inPull is still true) can hold the party passive a
            // little longer to give the tank a threat head start before DPS
            // pile on — the player-side analogue of PullPetReleaseDelay, and the
            // clock the pet delay then stacks on. A hard exit (run ended,
            // paused, dc off, leader gone -> !inPull) always releases at once,
            // as does a zero delay — and so does a camp-safety release, whether
            // the drag was kept (released above) or the pull was aborted into
            // Engage (partyReleased survives that transition for exactly this).
            float const delaySec =
                (inPull && !released) ? DcSettings::GetFloat(player, "PullPlayerReleaseDelay") : 0.0f;
            if (delaySec <= 0.0f)
            {
                RemoveFollowerPassive(player);
                continue;
            }

            uint32 const now = getMSTime();
            bool releaseNow = false;
            {
                std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
                auto it = g_dcPlayerReleaseAt.find(guid);
                if (it == g_dcPlayerReleaseAt.end())
                    // First Engage tick for this follower — arm the timer.
                    g_dcPlayerReleaseAt[guid] = now + uint32(delaySec * 1000.0f);
                else if (int32(now - it->second) >= 0)
                    releaseNow = true;
            }
            if (releaseNow)
                RemoveFollowerPassive(player);
            continue;
        }

        // Still in a holding phase. If a graceful-release timer was armed (a
        // brief Engage flicker, or the leader re-entered a hold), disarm it so
        // the party isn't dropped mid-hold.
        {
            std::lock_guard<std::mutex> lock(g_dcPassiveMutex);
            g_dcPlayerReleaseAt.erase(guid);
        }

        // Camp-safety valve: a held, passive follower taking real damage (a
        // patrol clipped camp, or the pull went sideways) can't defend itself —
        // release the party so it can fight back. This is an emergency, so it
        // bypasses the graceful release delay entirely. Two refinements over the
        // original raw HP% check (both mirror the CC-assist gate's shape):
        //   1. Attribution: damage from the pack being DRAGGED is an ordinary
        //      drag taking splash, not a failed pull — the valve must not throw
        //      the drag away for it. Only a non-pull attacker qualifies.
        //   2. Grace (PullSafetyGrace): the qualifying state must persist, so a
        //      single stray hit that the follower shrugs off doesn't dump the
        //      whole maneuver on a flicker.
        // The release itself KEEPS an in-flight drag (ReleaseLeaderPullHold):
        // aborting a Returning drag fights the pack wherever the party happens
        // to be standing — the exact over-pull the drag exists to prevent.
        // Through DcSettings (cached conf read + per-run override), not raw
        // sConfigMgr — a per-tick GetOption here re-walks the config map and
        // re-logs a missing-property warning every tick a pull is held.
        float const safetyHp = DcSettings::GetFloat(player, "PullSafetyHpPct");
        if (player->IsInCombat() && safetyHp > 0.0f &&
            player->GetHealthPct() < safetyHp)
        {
            // Attacker attribution: does EVERYTHING currently hitting this
            // follower belong to the pack being dragged? Same destination-pack
            // test as EnRoutePackAvoidPoint: the tagged target itself, its
            // formation, or proximity to it for the (common) unformationed pack.
            bool attackerIsPullTarget = false;
            ObjectGuid const pullGuid = DcLeaderSignal::GetLeaderPullTarget(player);
            Unit* const pullTarget =
                pullGuid ? ObjectAccessor::GetUnit(*player, pullGuid) : nullptr;
            if (pullTarget && !player->getAttackers().empty())
            {
                CreatureGroup const* targetGroup = pullTarget->ToCreature()
                    ? pullTarget->ToCreature()->GetFormation() : nullptr;
                uint32 const targetFormation = targetGroup ? targetGroup->GetId() : 0u;
                constexpr float kPackRadius = 12.0f;  // = EnRoutePackAvoidPoint's
                attackerIsPullTarget = true;
                for (Unit* a : player->getAttackers())
                {
                    if (!a || a == pullTarget)
                        continue;
                    Creature const* c = a->ToCreature();
                    CreatureGroup const* grp = c ? c->GetFormation() : nullptr;
                    if (targetFormation && grp && grp->GetId() == targetFormation)
                        continue;
                    if (pullTarget->GetExactDist2d(a) <= kPackRadius)
                        continue;
                    attackerIsPullTarget = false;
                    break;
                }
            }

            // Latch lives in the FOLLOWER's own pull-context copy (the leader's
            // copy carries the FSM; a follower's is otherwise unused) — armed
            // fresh per hold by ApplyFollowerPassive.
            uint32& since = GET_PLAYERBOT_AI(player)->GetAiObjectContext()
                ->GetValue<DcPullContext&>(DcKey::PullContext)->Get().campSafetySince;
            uint32 const graceMs =
                uint32(DcSettings::GetFloat(player, "PullSafetyGrace") * 1000.0f);
            uint32 sinceOut = since;
            bool const trip = DungeonClearMath::ShouldTripCampSafety(
                /*inCombat*/ true, player->GetHealthPct(), safetyHp,
                attackerIsPullTarget, since, getMSTime(), graceMs, sinceOut);
            since = sinceOut;
            if (trip)
            {
                DC_PULL_INFO("[DC:{}] advanced-pull SAFETY: passive follower at "
                             "{:.0f}% in combat with a non-pull attacker -> "
                             "releasing party",
                             player->GetName(), player->GetHealthPct());
                DcLeaderSignal::ReleaseLeaderPullHold(player);
                RemoveFollowerPassive(player);
            }
        }
        else
        {
            // Not qualifying at all — keep the grace latch clear so the next
            // qualifying spell starts its own grace from scratch.
            if (PlayerbotAI* ai = GET_PLAYERBOT_AI(player))
                ai->GetAiObjectContext()
                    ->GetValue<DcPullContext&>(DcKey::PullContext)->Get().campSafetySince = 0;
        }
    }
}
