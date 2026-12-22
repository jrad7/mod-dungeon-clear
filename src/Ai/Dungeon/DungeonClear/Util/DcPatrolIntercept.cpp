/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcPatrolIntercept.h"

#include <array>

#include "Ai/Dungeon/DungeonClear/Action/DcActionShared.h"
#include "Ai/Dungeon/DungeonClear/Data/ScriptedPullRegistry.h"
#include "Ai/Dungeon/DungeonClear/DcApproachState.h"
#include "Ai/Dungeon/DungeonClear/DcPullContext.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcBossStandDown.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatFlag.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLeaderSignal.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcNoStopZone.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTargeting.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTickMemo.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearUtil.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonEventExecutor.h"
#include "CellImpl.h"
#include "Creature.h"
#include "CreatureGroups.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MoveSpline.h"
#include "Playerbots.h"
#include "World.h"

namespace
{
    using namespace DcPatrolIntercept;

    Point At(Position const& loc) { return {loc.GetPositionX(), loc.GetPositionY(), loc.GetPositionZ()}; }
    Point At(G3D::Vector3 const& p) { return {p.x, p.y, p.z}; }

    // The next waypoint leg may be pathfound around terrain. Until the
    // movement generator launches it, only this live spline is authoritative.
    template<class Consume>
    void WalkPatrol(Creature& patrol, Consume consume)
    {
        Movement::MoveSpline const& move = *patrol.movespline;
        auto const& spline = move._Spline();
        int const segment = move._currentSplineIdx();
        WalkSpline(At(patrol), spline.first(), spline.last(), segment,
            move.timePassed() - spline.length(segment), move.isCyclic(), FightLookaheadMs,
            spline.mode() == Movement::SplineBase::ModeLinear ? FightLookaheadMs : 250,
            [&](int i) { return spline.length(i, i + 1); },
            [&](int i, float u)
            {
                G3D::Vector3 p;
                spline.evaluate_percent(i, u, p);
                return At(p);
            }, consume);
    }

    struct Intercept
    {
        std::uint64_t patrol = 0;
        int ms = FightLookaheadMs + 1;
    };

    struct PatrolProbe
    {
        Intercept fight;
        bool holdSafe = true;
    };

    PatrolProbe Probe(Player& tank, Creature& target, Position const& camp, std::uint32_t remaining,
                      std::uint64_t heldPatrol)
    {
        float const aggroRate = sWorld->getRate(RATE_CREATURE_AGGRO);
        if (aggroRate <= 0.f)
            return {};
        float const rangeCap = MAX_AGGRO_RADIUS * aggroRate;

        struct PartyMember
        {
            Player* player;
            Point at;
            float size;
        };
        std::array<PartyMember, MAXRAIDSIZE> party;
        std::size_t count = 0;
        float maxSize = 0.0f;
        auto add = [&](Player& player)
        {
            float const size = player.GetObjectSize();
            party[count++] = {&player, At(player), size};
            maxSize = std::max(maxSize, size);
        };
        add(tank);
        if (Group* group = tank.GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource(); member && member != &tank && member->IsAlive() &&
                    member->GetMap() == tank.GetMap() && tank.GetExactDistSq(member) <= 45.0f * 45.0f)
                    add(*member);

        PatrolProbe result;
        CreatureGroup const* const pack = target.GetFormation();
        bool const callsPack = pack && [&]
        {
            FormationInfo const& initiator = pack->GetMembers().at(&target);
            return CallsFormation(pack->GetLeader() == &target,
                initiator.HasGroupFlag(static_cast<std::uint16_t>(GroupAIFlags::GROUP_AI_FLAG_MEMBER_ASSIST_LEADER)),
                initiator.HasGroupFlag(static_cast<std::uint16_t>(GroupAIFlags::GROUP_AI_FLAG_LEADER_ASSIST_MEMBER)));
        }();
        auto const assists = [&](Creature const* member)
        {
            return member != &target && member->IsAlive() && !member->GetVictim() &&
                   member->IsValidAttackTarget(&tank);
        };
        FightFootprint footprint{At(target), At(camp)};
        if (callsPack)
            for (auto const& [member, info] : pack->GetMembers())
                if (assists(member))
                    footprint.IncludeMember(At(*member));

        int const waitMs = static_cast<int>(remaining);
        auto inspect = [&](Creature* patrol)
        {
            bool const moving = !patrol->movespline->Finalized();
            bool const tracked = patrol->GetGUID().GetRawValue() == heldPatrol;
            if (!patrol->IsAlive() || patrol->IsInCombat() || patrol->IsInEvadeMode() || patrol->IsCivilian() ||
                !patrol->IsHostileTo(&tank) || !patrol->HasReactState(REACT_AGGRESSIVE) || patrol->IsNeutralToAll() ||
                patrol->IsMoveInLineOfSightDisabled() || patrol->IsImmuneToPC())
                return false;
            bool const partOfPack = patrol == &target ||
                (callsPack && patrol->GetFormation() == pack && assists(patrol));
            bool const waypoint = patrol->GetMotionMaster()->GetCurrentMovementGeneratorType() == WAYPOINT_MOTION_TYPE;
            bool const worldSpline = !patrol->movespline->onTransport && !patrol->movespline->isFalling();
            bool const canIntercept = worldSpline &&
                Scope(moving, waypoint, partOfPack, tracked) == ProbeScope::InterceptAndSafety;
            float const buffer = patrol->m_CombatDistance + patrol->GetObjectSize();
            float const maxReach = rangeCap + buffer + maxSize;
            float const zBase = CREATURE_Z_ATTACK_RANGE + buffer;
            auto const sight = [&](Point from, Point to)
            {
                return tank.GetMap()->isInLineOfSight(from.x, from.y, from.z + 1.5f, to.x, to.y, to.z + 1.5f,
                            tank.GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
            };
            std::array<std::optional<Stand>, MAXRAIDSIZE> standing;
            auto const stand = [&](std::size_t i) -> Stand const&
            {
                auto& saved = standing[i];
                if (!saved)
                {
                    auto const& member = party[i];
                    float const aggro = patrol->InSamePhase(member.player) && patrol->IsValidAttackTarget(member.player)
                        ? patrol->GetAggroRange(member.player) : 0.f;
                    // Leave a size margin for a follower or patrol shuffling during the hold.
                    float const reach = aggro > 0.f ? aggro + buffer + member.size : 0.f;
                    saved = Stand{member.at, reach, patrol->CanFly() ? reach : zBase + member.size};
                }
                return *saved;
            };
            auto threatensParty = [&](Point from, Point to, int start, int duration)
            {
                if (start > waitMs)
                    return false;
                for (std::size_t i = 0; i < count; ++i)
                    if (MightReach(from, to, party[i].at, maxReach) &&
                        ThreatensStand(from, to, stand(i), start, duration, waitMs))
                        return true;
                return false;
            };
            // Safety is independent of pull eligibility and movement type. Do
            // not rely on a single LOS ray to justify waiting inside aggro range:
            // a patrol rounding a corner or a follower shuffling can open LOS.
            Point const here = At(*patrol);
            if (threatensParty(here, here, 0, 0))
                return true; // CreatureSearcher stops after the first unsafe stand.
            if (!canIntercept && (!moving || !worldSpline))
                return false;

            bool unsafe = false;
            Intercept hit;
            auto consume = [&](Point from, Point to, int start, int duration)
            {
                if (threatensParty(from, to, start, duration))
                {
                    unsafe = true;
                    return false;
                }

                auto firstContact = [&](Point area, float radius, float z) -> std::optional<int>
                {
                    auto const inside = radius > 0.f ? ReachInterval(from, to, area, radius, z) : std::nullopt;
                    if (!inside)
                        return std::nullopt;
                    for (float const u : {inside->first, (inside->first + inside->last) * 0.5f, inside->last})
                        if (sight({std::lerp(from.x, to.x, u), std::lerp(from.y, to.y, u), std::lerp(from.z, to.z, u)}, area))
                            return start + static_cast<int>(std::ceil(u * duration));
                    return std::nullopt;
                };
                if (canIntercept && !hit.patrol && start <= result.fight.ms &&
                    footprint.MightReach(from, to, maxReach))
                {
                    float fightReach = 0.0f, fightZ = 0.0f;
                    for (std::size_t i = 0; i < count; ++i)
                    {
                        Stand const& s = stand(i);
                        fightReach = std::max(fightReach, s.reach);
                        fightZ = std::max(fightZ, s.zReach);
                    }
                    auto test = [&](Point where)
                    {
                        if (auto const hitMs = firstContact(where, fightReach, fightZ); hitMs && *hitMs < hit.ms)
                            hit = {patrol->GetGUID().GetRawValue(), *hitMs};
                    };
                    test(footprint.target);
                    test(footprint.camp);
                    if (callsPack)
                        for (auto const& [member, info] : pack->GetMembers())
                        {
                            Point const at = At(*member);
                            if (MightReach(from, to, at, fightReach) && assists(member))
                                test(at);
                        }
                }
                return start + duration <= waitMs ||
                       (canIntercept && !hit.patrol && start + duration < result.fight.ms);
            };
            if (moving)
                WalkPatrol(*patrol, consume);
            else
                consume(here, here, 0, 0); // a known patrol may be dwelling inside the fight footprint
            if (hit.ms < result.fight.ms)
                result.fight = hit;
            return unsafe;
        };
        Creature* unsafe = nullptr;
        Acore::CreatureSearcher<decltype(inspect)> searcher(&tank, unsafe, inspect);
        Cell::VisitObjects(&tank, searcher, 75.0f);
        result.holdSafe = !unsafe;
        return result;
    }

    DcTickMemo::PatrolProbe const& GetProbe(AiObjectContext* context, Player& tank, Creature& target,
                                           Position const& camp, std::uint32_t remaining,
                                           std::uint64_t tracked)
    {
        auto& memo = context->GetValue<DcTickMemo&>(DcKey::TickMemo)->Get();
        memo.EnsureFresh(getMSTime());
        auto& saved = memo.patrolProbe;
        std::uint64_t const guid = target.GetGUID().GetRawValue();
        Point const here = At(tank), campAt = At(camp);
        if (saved.target != guid || saved.tracked != tracked || saved.remaining != remaining ||
            here != Point{saved.tank[0], saved.tank[1], saved.tank[2]} ||
            campAt != Point{saved.camp[0], saved.camp[1], saved.camp[2]})
        {
            PatrolProbe const probe = Probe(tank, target, camp, remaining, tracked);
            saved = {guid, tracked, probe.fight.patrol, {here.x, here.y, here.z},
                     {campAt.x, campAt.y, campAt.z}, remaining, probe.holdSafe};
        }
        return saved;
    }

    State& Guard(AiObjectContext* context)
    {
        return context->GetValue<DcApproachState&>(DcKey::ApproachState)->Get().patrolIntercept;
    }

    bool Finish(Player* bot, AiObjectContext* context, std::uint32_t now,
                std::optional<std::uint32_t> heldFor, char const* reason)
    {
        if (!heldFor)
            return false;
        DcPullContext& pull = context->GetValue<DcPullContext&>(DcKey::PullContext)->Get();
        if (pull.phase == DcPullPhase::Advancing)
        {
            CreditClock(pull.phaseSince, now, *heldFor);
            if (pull.scriptedAtStandMs)
                CreditClock(pull.scriptedAtStandMs, now, *heldFor);
        }
        else if (pull.phase == DcPullPhase::Idle && pull.avoidSinceMs && !pull.avoidGaveUp)
            CreditClock(pull.avoidSinceMs, now, *heldFor);
        DC_PULL_DEBUG("[DC:{}] patrol intercept: release ({}, {} ms)",
                      bot->GetName(), reason, *heldFor);
        return true;
    }

    void ScheduleExpiry(Player* bot, std::uint32_t started, std::uint32_t remaining)
    {
        // Route, loot and readiness can bypass pull actions for many seconds.
        // Expire on the player's map clock even if no action reevaluates us.
        bot->m_Events.AddEventAtOffset([bot, started]
        {
            PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
            if (!ai)
                return;
            AiObjectContext* context = ai->GetAiObjectContext();
            State& guard = Guard(context);
            std::uint32_t const now = getMSTime();
            if (!guard.StartedAt(started))
                return; // this timer belongs to an ended lease, not the next one
            if (Finish(bot, context, now, guard.Expire(now), "deadline"))
                ai->SetNextCheckDelay(0);
            else
                ScheduleExpiry(bot, started, guard.Remaining(now));
        }, Milliseconds(remaining));
    }
}

void DcPatrolIntercept::OnEnterCombat(Player* member)
{
    // A follower can make first contact while the leader is still noncombat.
    if (!member || !member->GetMap() || !member->GetMap()->IsDungeon())
        return;

    Player* leader = DcLeaderSignal::FindLeaderTank(member);
    if (!leader || leader->GetMap() != member->GetMap())
        return;

    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(leader))
    {
        AiObjectContext* context = ai->GetAiObjectContext();
        std::uint32_t const now = getMSTime();
        Finish(leader, context, now, Guard(context).EndForCombat(now), "combat");
    }
}

template<class ResolveTarget>
static bool TryPatrolHold(Player* bot, AiObjectContext* context, ResolveTarget resolveTarget, Position const* plan)
{
    if (!DcLeaderSignal::IsDungeonClearLeader(bot))
        return false;

    State& guard = Guard(context);
    uint32 const now = getMSTime();
    if (bot->IsInCombat())
    {
        Finish(bot, context, now, guard.EndForCombat(now), "combat");
        return false;
    }
    if (Finish(bot, context, now, guard.Expire(now), "deadline"))
        return false;

    if (DcCombatFlag::AnyPartyEngagement(bot))
    {
        Finish(bot, context, now, guard.EndForCombat(now), "combat");
        return false;
    }
    auto end = [&](std::uint32_t at, char const* reason)
    {
        Finish(bot, context, at, guard.End(at), reason);
        return false;
    };
    if (!DcSettings::GetBool(bot, "PullPatrolWait"))
        return end(now, "disabled");
    if (DungeonEventExecutor::IsPullOwningEventDriving(bot, context) ||
        DcNoStopZone::IsInNoStopZone(bot, context) || DcBossStandDown::IsActive(bot))
        return end(now, "stand-down");

    Unit* const pending = resolveTarget();
    Creature* const target = pending ? pending->ToCreature() : nullptr;
    if (!target || !target->IsAlive() || target->IsInCombat() ||
        bot->GetExactDistSq(target) > 40.0f * 40.0f || DcTargeting::IsDungeonBossEntry(context, target->GetEntry()) ||
        DcTargeting::IsBossSummon(target))
        return end(now, "no valid trash target");

    bool const wasHolding = guard.Holding();
    ObjectGuid const targetGuid = target->GetGUID();
    std::uint64_t const pullKey = targetGuid.GetRawValue();
    Point const here = At(*bot);
    if (!wasHolding && guard.SpentAt(pullKey, here))
        return false;

    DcPullContext& pull = context->GetValue<DcPullContext&>(DcKey::PullContext)->Get();
    // An authored gate owns the approach and its timer. Do not interrupt its hold
    // point movement or credit the same time to both watchdogs.
    ScriptedPullStage const* const stage = pull.scriptedStage >= 0
        ? ScriptedPullRegistry::Find(bot->GetMapId(), pull.scriptedStage) : nullptr;
    if ((stage && stage->gateBossEntry) || ScriptedPullRegistry::GatedStageOf(target))
        return end(now, "scripted patrol gate");
    // The governor already holds when one nearby patrol tips Dynamic mode's
    // pack-size estimate. Don't start a second budget for that same wait.
    if (!wasHolding && pull.patrolWaitSince && pull.decisionTarget == targetGuid)
        return false;
    uint32 const probeAt = getMSTime();
    bool const hasCamp = pull.phase == DcPullPhase::Idle
        ? pull.HasProspectiveCampFor(targetGuid, probeAt) : pull.HasCamp();
    Position const& camp = plan ? *plan : hasCamp ? pull.camp : static_cast<Position const&>(*bot);
    auto const& probe = GetProbe(context, *bot, *target, camp, guard.Remaining(probeAt), guard.TrackedPatrol());
    std::uint32_t const decisionAt = getMSTime();
    if (Finish(bot, context, decisionAt, guard.Expire(decisionAt), "deadline"))
        return false;
    if (!probe.safe || bot->HasUnitState(UNIT_STATE_FLEEING | UNIT_STATE_CONFUSED) ||
        (probe.patrol && DcActionShared::DcInGroundEffect(context)))
        return end(decisionAt, "unsafe stand");
    if (!probe.patrol)
        return end(decisionAt, "path clear");
    if (!guard.Update(decisionAt, pullKey, here, probe.patrol))
        return false;

    DcMovement::StopBot(bot, DcMovement::Stop::Hold);
    if (!wasHolding)
    {
        DC_PULL_DEBUG("[DC:{}] patrol intercept: hold (approaching patrol {}, trash {})",
                      bot->GetName(), ObjectGuid(probe.patrol).ToString(), target->GetGUID().ToString());
        ScheduleExpiry(bot, decisionAt, guard.Remaining(getMSTime()));
    }
    return true;
}

bool DcPatrolIntercept::TryHold(Player* bot, AiObjectContext* context, Unit* pending, Position const* plan)
{
    return TryPatrolHold(bot, context, [pending] { return pending; }, plan);
}

bool DcPatrolIntercept::TryHoldApproach(Player* bot, AiObjectContext* context, PlayerbotAI* botAI)
{
    return TryPatrolHold(bot, context, [botAI] { return DcTargeting::GetPullTarget(botAI); }, nullptr);
}
