/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "Spline.h"
#include "Ai/Dungeon/DungeonClear/DcPullContext.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPatrolIntercept.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearMath.h"
#include <gtest/gtest.h>

namespace
{
    using namespace DcPatrolIntercept;

    std::optional<int> Arrival(Movement::Spline<int> const& path, Point center, int horizon = FightLookaheadMs,
                               bool cyclic = false)
    {
        std::optional<int> hit;
        auto sample = [&](int i, float u)
        {
            G3D::Vector3 p;
            path.evaluate_percent(i, u, p);
            return Point{p.x, p.y, p.z};
        };
        int const segment = path.first();
        WalkSpline(sample(segment, .5f), segment, path.last(), segment, 2500, cyclic, horizon, horizon,
            [&](int i) { return path.length(i, i + 1); }, sample,
            [&](Point from, Point to, int start, int duration)
            {
                if (auto const interval = ReachInterval(from, to, center, 1.0f, 1.0f))
                    hit = start + static_cast<int>(std::ceil(duration * interval->first));
                return !hit;
            });
        return hit;
    }

    TEST(DcPatrolIntercept, UsesRemainingSplineAndActualTurnRatherThanHeading)
    {
        G3D::Vector3 const points[] = {{0, 0, 0}, {10, 0, 0}, {10, 10, 0}};
        Movement::Spline<int> patrol;
        patrol.init_spline(points, 3, Movement::SplineBase::ModeLinear);
        auto times = [&](auto const&, int i) { return 5000 * (i + 1 - patrol.first()); };
        patrol.initLengths(times);
        EXPECT_FALSE(Arrival(patrol, {2, 0, 0})); // behind the live cursor
        EXPECT_FALSE(Arrival(patrol, {15, 0, 0})); // linear extrapolation would hit
        EXPECT_FALSE(Arrival(patrol, {10, 7, 0}, 5400)); // outside the bounded lookahead
        auto const intercept = Arrival(patrol, {10, 7, 0});
        ASSERT_TRUE(intercept);
        EXPECT_NEAR(*intercept, 5500, 4);
        EXPECT_FALSE(Arrival(patrol, {10, 7, 8})); // upper floor is not an intercept
        EXPECT_FALSE(Arrival(patrol, {10, 14, 0})); // past the end of the launched spline
    }

    TEST(DcPatrolIntercept, LoopedPathCanReturnBehindTheLiveCursor)
    {
        G3D::Vector3 const points[] = {{0, 0, 0}, {10, 0, 0}, {10, 10, 0}};
        Movement::Spline<int> patrol;
        patrol.init_cyclic_spline(points, 3, Movement::SplineBase::ModeLinear, 0);
        auto times = [&](auto const&, int i) { return 5000 * (i + 1 - patrol.first()); };
        patrol.initLengths(times);

        EXPECT_FALSE(Arrival(patrol, {2, 0, 0}));
        auto const intercept = Arrival(patrol, {2, 0, 0}, FightLookaheadMs, true);
        ASSERT_TRUE(intercept);
        EXPECT_NEAR(*intercept, 13000, 4);
    }

    TEST(DcPatrolIntercept, ZeroDurationLoopTerminatesWithoutForecastMovement)
    {
        int durationCalls = 0;
        // Give a broken loop a timed segment on its third pass so it fails
        // the assertion rather than hanging the test process.
        int const elapsed = WalkSpline({0, 0, 0}, 0, 2, 0, 0, true, 1, 1,
            [&](int) { return ++durationCalls <= 4 ? 0 : 1; },
            [](int, float) { return Point{1, 0, 0}; },
            [](Point, Point, int, int) { return true; });
        EXPECT_EQ(elapsed, 0);
    }

    TEST(DcPatrolIntercept, DistancePrefilterRetainsReachAlongTheWholeSegment)
    {
        Point const origin{0, 0, 0};
        Point const stand{3, 4, 0};
        EXPECT_TRUE(MightReach(origin, origin, stand, 5.f));
        EXPECT_FALSE(MightReach(origin, origin, stand, 4.99f));
        EXPECT_TRUE(MightReach({-10, 0, 0}, {10, 0, 0}, stand, 4.f));
    }

    TEST(DcPatrolIntercept, ProspectiveCampFindsCampOnlyContactWithoutReusingAnUnrelatedCamp)
    {
        DcPullContext pull;
        ObjectGuid const target = ObjectGuid::Create<HighGuid::Unit>(100, 1);
        ObjectGuid const other = ObjectGuid::Create<HighGuid::Unit>(100, 2);
        pull.PublishCamp(Position{25, 0, 0}, 100, target);
        Point const from{25, -10, 0}, to{25, 10, 0};
        auto const footprint = [&](ObjectGuid guid, uint32 at)
        {
            Point const camp = pull.HasProspectiveCampFor(guid, at)
                ? Point{pull.camp.GetPositionX(), pull.camp.GetPositionY(), pull.camp.GetPositionZ()}
                : Point{-30, 0, 0};
            return FightFootprint{{0, 0, 0}, camp};
        };
        EXPECT_TRUE(footprint(target, 101).MightReach(from, to, 5.f));
        EXPECT_FALSE(footprint(other, 101).MightReach(from, to, 5.f));
        EXPECT_FALSE(footprint(target, 100 + DC_CAMP_PUBLISH_FRESH_MS).MightReach(from, to, 5.f));
        pull.PublishCamp(Position{25, 0, 0}, 102);
        EXPECT_FALSE(footprint(target, 103).MightReach(from, to, 5.f));
    }

    TEST(DcPatrolIntercept, CalledFormationMemberBeyondTwelveYardsExtendsTheForecast)
    {
        FightFootprint footprint{{0, 0, 0}, {-10, 0, 0}};
        Point const from{30, -5, 0}, to{30, 5, 0};
        EXPECT_FALSE(footprint.MightReach(from, to, 20.f));

        Point const member{15, 0, 0};
        footprint.IncludeMember(member);
        ASSERT_TRUE(footprint.MightReach(from, to, 20.f));
        EXPECT_TRUE(ReachInterval(from, to, member, 20.f, 6.f));
    }

    TEST(DcPatrolIntercept, StandSafetyChecksContactAfter32Segments)
    {
        Stand const stand{{33, 0, 0}, .5f, 1.f};
        std::optional<int> unsafeAt;
        WalkSpline({0, 0, 0}, 0, 40, 0, 0, false, WaitLimitMs, WaitLimitMs,
            [](int) { return 100; },
            [](int i, float u) { return Point{static_cast<float>(i) + u, 0, 0}; },
            [&](Point from, Point to, int start, int duration)
            {
                if (!ThreatensStand(from, to, stand, start, duration, WaitLimitMs))
                    return true;
                unsafeAt = start;
                return false;
            });
        EXPECT_EQ(unsafeAt, 3200);
    }

    TEST(DcPatrolIntercept, VerticalBandRejectsOverheadAndClipsRamp)
    {
        Stand const stand{{0, 0, 0}, 20.f, 6.f};
        Point const overhead{12, 0, 8};
        EXPECT_FALSE(ThreatensStand(overhead, overhead, stand, 0, 0, WaitLimitMs));
        EXPECT_FALSE(ReachInterval({-30, 12, 8}, {30, 12, 8}, stand.at, stand.reach, stand.zReach));
        EXPECT_TRUE(ReachInterval({-30, 12, 8}, {30, 12, 8}, stand.at, stand.reach, 9.f));

        auto const ramp = ReachInterval({0, 0, 10}, {20, 0, 0}, {20, 0, 0}, 15.f, 4.f);
        ASSERT_TRUE(ramp);
        EXPECT_NEAR(ramp->first, .6f, .001f);
        auto const reverse = ReachInterval({20, 0, 0}, {0, 0, 10}, {20, 0, 0}, 15.f, 4.f);
        ASSERT_TRUE(reverse);
        EXPECT_NEAR(reverse->last, .4f, .001f);
    }

    TEST(DcPatrolIntercept, ForecastHonoursWaypointAndTrackingRules)
    {
        EXPECT_EQ(Scope(true, false, false, false), ProbeScope::SafetyOnly);
        EXPECT_EQ(Scope(false, true, false, false), ProbeScope::SafetyOnly);
        EXPECT_EQ(Scope(false, true, false, true), ProbeScope::InterceptAndSafety);
    }

    TEST(DcPatrolIntercept, FormationAssistsInTheInitiatorsDirection)
    {
        EXPECT_TRUE(CallsFormation(true, true, false));
        EXPECT_FALSE(CallsFormation(false, true, false));
        EXPECT_FALSE(CallsFormation(true, false, true));
        EXPECT_TRUE(CallsFormation(false, false, true));
    }

    TEST(DcPatrolIntercept, DeadlineReleasesAtSevenSeconds)
    {
        State wait;
        Point const at{1, 2, 3};
        ASSERT_TRUE(wait.Update(101, 1, at, 42));
        EXPECT_FALSE(wait.Expire(7100));
        EXPECT_EQ(wait.Expire(7101), 7000u);
        EXPECT_FALSE(wait.Expire(7102));
        EXPECT_FALSE(wait.Update(8000, 2, at, 42));
    }

    TEST(DcPatrolIntercept, ChainedReholdsCannotRenewASpentTargetOrStand)
    {
        State wait;
        Point const a{1, 2, 3}, b{20, 2, 3}, c{40, 2, 3};
        ASSERT_TRUE(wait.Update(101, 1, a, 42));
        ASSERT_TRUE(wait.Update(5000, 2, a, 42));
        EXPECT_EQ(wait.Expire(7101), 7000u);
        EXPECT_FALSE(wait.Update(7200, 3, a, 42));
        EXPECT_FALSE(wait.Update(7300, 1, b, 42));
        EXPECT_FALSE(wait.Update(7400, 2, b, 42));
        ASSERT_TRUE(wait.Update(7500, 3, b, 42));
        ASSERT_EQ(wait.End(8000), 500u);
        EXPECT_FALSE(wait.Update(8100, 4, a, 42));
        EXPECT_FALSE(wait.Update(8200, 3, c, 42));
        EXPECT_TRUE(wait.Update(8300, 4, c, 42));
    }

    TEST(DcPatrolIntercept, MovingPackCanMakeAStandUnsafeWithoutBeingTheIntercept)
    {
        // An independent patroller is about to enter combat range; the pending
        // target itself is a waypoint mover (or an assisting formation follower).
        EXPECT_EQ(Scope(true, true, true, false), ProbeScope::SafetyOnly);
        EXPECT_EQ(Scope(true, false, true, false), ProbeScope::SafetyOnly);
        EXPECT_EQ(Scope(true, true, false, false), ProbeScope::InterceptAndSafety);
        Stand const footprint{{1, 2, 3}, 20.0f, 6.0f};
        EXPECT_FALSE(ThreatensStand({25, 2, 3}, {10, 2, 3}, footprint, 0, 5000, 1333));
        EXPECT_TRUE(ThreatensStand({25, 2, 3}, {10, 2, 3}, footprint, 0, 5000, 1334));
    }

    TEST(DcPatrolIntercept, RefusesStationaryAggroWithoutTreatingItAsAnIntercept)
    {
        Point const here{-18.24f, -812.90f, 19.77f};
        Stand const stand{here, 20.0f, 6.0f};
        Point const hostile{-23.14f, -832.18f, 19.50f};
        ASSERT_EQ(Scope(false, false, true, false), ProbeScope::SafetyOnly);
        ASSERT_TRUE(ThreatensStand(hostile, hostile, stand, 0, 0, WaitLimitMs));
        Point const upstairs{hostile.x, hostile.y, hostile.z + 10.0f};
        EXPECT_FALSE(ThreatensStand(upstairs, upstairs, stand, 0, 0, WaitLimitMs));
        EXPECT_FALSE(ThreatensStand({50, -812.90f, 19.77f}, here, stand, 6600, 5000, WaitLimitMs));
    }

    TEST(DcPatrolIntercept, HoldingDoesNotExhaustAnActiveDetourStallBudget)
    {
        std::uint32_t lastProgress = 1000;
        float best = 40.f;
        uint32 const holdAt = lastProgress + DC_PULL_AVOID_STALL_MS - 1;
        ASSERT_TRUE(DungeonClearMath::ShouldKeepAvoidDetour(
            holdAt, 40.f, DC_PULL_AVOID_STALL_MS, DC_PULL_AVOID_PROGRESS_YD, lastProgress, best));

        State wait;
        ASSERT_TRUE(wait.Update(holdAt, 99, {0, 0, 0}, 42));
        uint32 const resume = holdAt + 6000;
        auto const heldFor = wait.End(resume);
        ASSERT_TRUE(heldFor);
        CreditClock(lastProgress, resume, *heldFor);
        EXPECT_TRUE(DungeonClearMath::ShouldKeepAvoidDetour(
            resume, 40.f, DC_PULL_AVOID_STALL_MS, DC_PULL_AVOID_PROGRESS_YD, lastProgress, best));
        EXPECT_FALSE(DungeonClearMath::ShouldKeepAvoidDetour(
            resume + 1, 40.f, DC_PULL_AVOID_STALL_MS, DC_PULL_AVOID_PROGRESS_YD, lastProgress, best));
    }

    TEST(DcPatrolIntercept, LateReleaseCreditsOnlyTheWaitBudget)
    {
        std::uint32_t phaseSince = 1000;
        CreditClock(phaseSince, 10000, 8000);
        EXPECT_EQ(10000u - phaseSince, 2000u);
    }

    TEST(DcPatrolIntercept, FollowerCombatEntryPreservesTheAdvancingBudget)
    {
        State wait;
        Point const stand{1, 2, 3};
        // The tank has spent four seconds Advancing when the hold starts.
        std::uint32_t phaseSince = 1000;
        std::uint32_t standSince = 8000;
        ASSERT_TRUE(wait.Update(5000, 99, stand, 42));
        auto const heldFor = wait.EndForCombat(11001);
        ASSERT_TRUE(heldFor);
        CreditClock(phaseSince, 11001, *heldFor);
        CreditClock(standSince, 11001, *heldFor);
        EXPECT_EQ(11001u - phaseSince, 4000u);
        EXPECT_EQ(11001u - standSince, 0u);
        EXPECT_FALSE(wait.EndForCombat(11002)); // a second party member cannot credit it again
        EXPECT_TRUE(wait.Update(12000, 99, stand, 42));
    }
}
