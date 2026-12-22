/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "Spline.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPatrolIntercept.h"
#include <gtest/gtest.h>

namespace
{
    using namespace DcPatrolIntercept;

    std::optional<int> Arrival(Movement::Spline<int> const& path, Point center, int horizon = FightLookaheadMs)
    {
        std::optional<int> hit;
        auto sample = [&](int i, float u)
        {
            G3D::Vector3 p;
            path.evaluate_percent(i, u, p);
            return Point{p.x, p.y, p.z};
        };
        int const segment = path.first();
        WalkSpline(sample(segment, .5f), segment, path.last(), segment, 2500, false, horizon, horizon,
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

    TEST(DcPatrolIntercept, DeadlineExpiresWithoutAnotherPullEvaluation)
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
        ASSERT_FALSE(wait.Update(8000, 3, b, 0));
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

    TEST(DcPatrolIntercept, CombatEntryClearsBothTheWaitAndTheSpentBudget)
    {
        State wait;
        Point const stand{1, 2, 3};
        ASSERT_TRUE(wait.Update(500, 99, stand, 42));
        EXPECT_EQ(wait.TrackedPatrol(), 42u);
        wait.EndForCombat();
        EXPECT_FALSE(wait.Holding());
        EXPECT_EQ(wait.TrackedPatrol(), 0u);
        EXPECT_TRUE(wait.Update(900, 99, stand, 42));
    }
}
