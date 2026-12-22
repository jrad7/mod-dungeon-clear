/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcPatrolIntercept.h"

#include <array>
#include <span>

#include "Ai/Dungeon/DungeonClear/Action/DcActionShared.h"
#include "Ai/Dungeon/DungeonClear/DcApproachState.h"
#include "Ai/Dungeon/DungeonClear/DcPullContext.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatFlag.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLeaderSignal.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTargeting.h"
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
        Creature* patrol = nullptr;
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
        std::array<Player*, MAXRAIDSIZE> party;
        std::size_t count = 0;
        party[count++] = &tank;
        if (Group* group = tank.GetGroup())
            for (GroupReference* ref = group->GetFirstMember(); ref; ref = ref->next())
                if (Player* member = ref->GetSource(); member && member != &tank && member->IsAlive() &&
                    member->GetMap() == tank.GetMap() && tank.GetExactDist(member) <= 45.0f)
                    party[count++] = member;

        PatrolProbe result;
        CreatureGroup const* const pack = target.GetFormation();
        auto inspect = [&](Creature* patrol)
        {
            bool const moving = !patrol->movespline->Finalized();
            bool const tracked = patrol->GetGUID().GetRawValue() == heldPatrol;
            if (!patrol->IsAlive() || patrol->IsInCombat() || patrol->IsInEvadeMode() || patrol->IsCivilian() ||
                !patrol->IsHostileTo(&tank) || !patrol->HasReactState(REACT_AGGRESSIVE) || patrol->IsNeutralToAll() ||
                patrol->IsMoveInLineOfSightDisabled() || patrol->IsImmuneToPC())
                return false;
            auto constexpr assists = static_cast<std::uint16_t>(GroupAIFlags::GROUP_AI_FLAG_ASSIST_MASK);
            bool const partOfPack = patrol == &target ||
                (pack && patrol->GetFormation() == pack && (pack->GetMembers().at(&target).groupAI & assists));
            bool const waypoint = patrol->GetMotionMaster()->GetCurrentMovementGeneratorType() == WAYPOINT_MOTION_TYPE;
            bool const worldSpline = !patrol->movespline->onTransport && !patrol->movespline->isFalling();
            bool const canIntercept = worldSpline &&
                Scope(moving, waypoint, partOfPack, tracked) == ProbeScope::InterceptAndSafety;
            if (!canIntercept && !result.holdSafe)
                return false;

            float const zBase = CREATURE_Z_ATTACK_RANGE + patrol->m_CombatDistance + patrol->GetObjectSize();
            auto const sight = [&](Point from, Point to)
            {
                return tank.GetMap()->isInLineOfSight(from.x, from.y, from.z + 1.5f, to.x, to.y, to.z + 1.5f,
                            tank.GetPhaseMask(), LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing);
            };
            std::array<Stand, MAXRAIDSIZE> standing;
            float fightReach = 0.0f, fightZ = 0.0f;
            for (std::size_t i = 0; i < count; ++i)
            {
                Player* member = party[i];
                float const size = member->GetObjectSize();
                float const aggro = patrol->InSamePhase(member) && patrol->IsValidAttackTarget(member)
                    ? patrol->GetAggroRange(member) : 0.f;
                float const reach = aggro > 0.f ? aggro + patrol->m_CombatDistance + patrol->GetObjectSize() + size : 0.f;
                standing[i] = {At(*member), reach, patrol->CanFly() ? reach : zBase + size};
                fightReach = std::max(fightReach, standing[i].reach);
                fightZ = std::max(fightZ, standing[i].zReach);
            }
            auto threatensParty = [&](Point from, Point to, int start, int duration)
            {
                return std::ranges::any_of(std::span(standing).first(count), [&](Stand const& s)
                {
                    return ThreatensStand(from, to, s, start, duration, static_cast<int>(remaining));
                });
            };
            // Safety is independent of pull eligibility and movement type. Do
            // not rely on a single LOS ray to justify waiting inside aggro range:
            // a patrol rounding a corner or a follower shuffling can open LOS.
            Point const here = At(*patrol);
            if (result.holdSafe && threatensParty(here, here, 0, 0))
                result.holdSafe = false;
            if (!canIntercept && (!result.holdSafe || !moving || !worldSpline))
                return false;

            Intercept hit;
            auto consume = [&](Point from, Point to, int start, int duration)
            {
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
                if (canIntercept && !hit.patrol && start <= result.fight.ms)
                {
                    auto test = [&](Point where)
                    {
                        if (auto const hitMs = firstContact(where, fightReach, fightZ); hitMs && *hitMs < hit.ms)
                            hit = {patrol, *hitMs};
                    };
                    test(At(target));
                    test(At(camp));
                    if (pack)
                        for (auto const& [member, formation] : pack->GetMembers())
                            if (member != &target && member != patrol && member->IsAlive() && target.GetExactDist(member) < 12.0f &&
                                (formation.groupAI & assists))
                                test(At(*member));
                }
                if (result.holdSafe && threatensParty(from, to, start, duration))
                    result.holdSafe = false;
                return (result.holdSafe && start + duration <= static_cast<int>(remaining)) ||
                       (canIntercept && !hit.patrol && start + duration < result.fight.ms);
            };
            if (moving)
                WalkPatrol(*patrol, consume);
            else
                consume(here, here, 0, 0); // a known patrol may be dwelling inside the fight footprint
            if (hit.ms < result.fight.ms)
                result.fight = hit;
            return false; // inspect all pathers: a different one may reach the held party first
        };
        Creature* ignored = nullptr;
        Acore::CreatureSearcher<decltype(inspect)> searcher(&tank, ignored, inspect);
        Cell::VisitObjects(&tank, searcher, 75.0f);
        return result;
    }

    State& Guard(AiObjectContext* context)
    {
        return context->GetValue<DcApproachState&>(DcKey::ApproachState)->Get().patrolIntercept;
    }

    void PauseTagClock(AiObjectContext* context, std::uint32_t now, std::uint32_t heldFor)
    {
        DcPullContext& pull = context->GetValue<DcPullContext&>(DcKey::PullContext)->Get();
        if (pull.phase == DcPullPhase::Advancing)
            pull.phaseSince += std::min(now - pull.phaseSince, heldFor);
    }

    bool Expire(AiObjectContext* context, State& guard, std::uint32_t now)
    {
        auto const heldFor = guard.Expire(now);
        if (!heldFor)
            return false;
        PauseTagClock(context, now, std::min(*heldFor, WaitLimitMs));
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
            if (Expire(context, guard, now))
                ai->SetNextCheckDelay(0);
            else
                ScheduleExpiry(bot, started, guard.Remaining(now));
        }, Milliseconds(remaining));
    }
}

void DcPatrolIntercept::OnEnterCombat(Player* member)
{
    // A follower can make first contact while the leader is still noncombat.
    if (!member->GetMap()->IsDungeon())
        return;

    Player* leader = DcLeaderSignal::FindLeaderTank(member);
    if (!leader || leader->GetMap() != member->GetMap())
        return;

    if (PlayerbotAI* ai = GET_PLAYERBOT_AI(leader))
        Guard(ai->GetAiObjectContext()).EndForCombat();
}

bool DcPatrolIntercept::TryHold(Player* bot, AiObjectContext* context, Unit* pending, Position const* plan)
{
    if (!DcLeaderSignal::IsDungeonClearLeader(bot))
        return false;

    State& guard = Guard(context);
    uint32 const now = getMSTime();
    Point const here = At(*bot);
    Creature* const target = pending ? pending->ToCreature() : nullptr;
    if (bot->IsInCombat() || DcCombatFlag::AnyPartyEngagement(bot))
    {
        guard.EndForCombat();
        return false;
    }
    if (Expire(context, guard, now))
        return false;

    bool const wasHolding = guard.Holding();
    std::uint64_t const pullKey = target ? target->GetGUID().GetRawValue() : 0;
    bool const validPull = target && target->IsAlive() && !target->IsInCombat() &&
        bot->GetExactDist(target) <= 40.0f && !DcTargeting::IsDungeonBossEntry(context, target->GetEntry()) &&
        !DcTargeting::IsBossSummon(target);
    if (!wasHolding && (!validPull || guard.SpentAt(pullKey, here)))
        return false;

    DcPullContext& pull = context->GetValue<DcPullContext&>(DcKey::PullContext)->Get();
    // The governor already holds when one nearby patrol tips Dynamic mode's
    // pack-size estimate. Don't start a second budget for that same wait.
    if (!wasHolding && pull.patrolWaitSince && pull.decisionTarget == target->GetGUID())
        return false;
    Position const& camp = plan ? *plan : pull.HasCamp() && pull.phase != DcPullPhase::Idle
        ? pull.camp : static_cast<Position const&>(*bot);
    PatrolProbe const probe = validPull
        ? Probe(*bot, *target, camp, guard.Remaining(now), guard.TrackedPatrol()) : PatrolProbe{};
    bool const safe = probe.fight.patrol && probe.holdSafe && !bot->HasUnitState(UNIT_STATE_FLEEING | UNIT_STATE_CONFUSED) &&
                      !DcActionShared::DcInGroundEffect(context);
    std::uint32_t const decisionAt = getMSTime();
    if (Expire(context, guard, decisionAt))
        return false;
    std::uint32_t const heldFor = guard.HeldFor(decisionAt);
    std::uint64_t const patrol = safe ? probe.fight.patrol->GetGUID().GetRawValue() : 0;
    if (!guard.Update(decisionAt, pullKey, here, patrol))
    {
        if (wasHolding)
            PauseTagClock(context, decisionAt, heldFor);
        return false;
    }

    DcMovement::StopBot(bot, DcMovement::Stop::Hold);
    if (!wasHolding)
        ScheduleExpiry(bot, decisionAt, guard.Remaining(getMSTime()));
    return true;
}
