/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include "DcFollowerContactGate.h"

using namespace DcFollowerContactGate;

TEST(DcFollowerContactGate, FindsAnUnsafeDetourEvenWhenTheEndpointIsSafe)
{
    G3D::Vector3 const tank{0, 5, 0}, hostile{10, 0, 0};
    G3D::Vector3 const detour[]{{0, 0, 0}, {9, 0, 0}, {0, -5, 0}};
    G3D::Vector3 const direct[]{{0, 0, 0}, {0, -5, 0}};
    EXPECT_TRUE(EntersAhead(tank, detour, hostile, 5, 3));
    EXPECT_FALSE(EntersAhead(tank, direct, hostile, 5, 3));
}

TEST(DcFollowerContactGate, PermitsAWithdrawalAndAnApproachThatStaysBehindTheTank)
{
    G3D::Vector3 const hostile{10, 0, 0};
    G3D::Vector3 const withdraw[]{{8, 0, 0}, {5, 0, 0}};
    G3D::Vector3 const approach[]{{0, 0, 0}, {7, 0, 0}};
    EXPECT_FALSE(EntersAhead({0, 0, 0}, withdraw, hostile, 6, 3));
    EXPECT_FALSE(EntersAhead({8, 0, 0}, approach, hostile, 6, 3));
    EXPECT_TRUE(EntersAhead({5, 0, 0}, approach, hostile, 6, 3));
}

TEST(DcFollowerContactGate, DoesNotHoldForAnUnreachableFloor)
{
    G3D::Vector3 const path[]{{0, 0, 5}, {10, 0, 5}};
    EXPECT_FALSE(EntersAhead({0, 0, 5}, path, {10, 0, 0}, 12, 3));
    EXPECT_TRUE(EntersAhead({0, 0, 5}, path, {10, 0, 0}, 12, 6));
}

TEST(DcFollowerContactGate, SafeAlternativesDoNotRestartTheTimeout)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    EXPECT_EQ(gate.Evaluate(pack, 1000, true), Decision::Hold);
    EXPECT_EQ(gate.Evaluate(pack, 6500, false), Decision::Continue);
    EXPECT_EQ(gate.Evaluate(pack, 6999, true), Decision::Hold);
    EXPECT_EQ(gate.Evaluate(pack, 7000, true), Decision::Timeout);
    EXPECT_EQ(gate.Evaluate(pack, 9000, true), Decision::Timeout);
}

TEST(DcFollowerContactGate, VetoThrottlesSiblingMovesWithoutExtendingTheDeadline)
{
    Episode gate;
    Pack const pack{1, 2, 3}, next{1, 4, 3};
    EXPECT_FALSE(gate.RetryDeferred(pack, 1000));
    ASSERT_EQ(gate.Evaluate(pack, 1000, true), Decision::Hold);
    EXPECT_TRUE(gate.RetryDeferred(pack, 1001));
    EXPECT_FALSE(gate.RetryDeferred(next, 1001));
    EXPECT_TRUE(gate.RetryDeferred(pack, 1499));
    EXPECT_FALSE(gate.RetryDeferred(pack, 1500));

    ASSERT_EQ(gate.Evaluate(pack, 6900, true), Decision::Hold);
    EXPECT_TRUE(gate.RetryDeferred(pack, 6999));
    EXPECT_FALSE(gate.RetryDeferred(pack, 7000));
    EXPECT_EQ(gate.Evaluate(pack, 7000, true), Decision::Timeout);
    EXPECT_FALSE(gate.RetryDeferred(pack, 7001));
}

TEST(DcFollowerContactGate, ChangingTheStandingDecisionStartsAFreshBudgetWithoutATag)
{
    Episode gate;
    auto const first = Pack::ForApproach(1, 0, 2, 3);
    auto const next = Pack::ForApproach(1, 0, 4, 3);
    ASSERT_EQ(gate.Evaluate(first, 1000, true), Decision::Hold);
    ASSERT_EQ(gate.Evaluate(first, 7000, true), Decision::Timeout);

    ASSERT_EQ(gate.Evaluate(next, 7001, true), Decision::Hold);
    // The actual tag owns the same budget even if the planner changes its decision.
    auto const tagged = Pack::ForApproach(1, 4, 5, 3);
    EXPECT_TRUE(gate.RetryDeferred(tagged, 7002));
    EXPECT_EQ(gate.Evaluate(tagged, 13001, true), Decision::Timeout);
}

TEST(DcFollowerContactGate, ContactReleasesImmediatelyAndAnotherPackGetsItsOwnBudget)
{
    Episode gate;
    Pack const first{1, 2, 3}, next{1, 4, 3};
    EXPECT_EQ(gate.Evaluate(first, 1000, true), Decision::Hold);
    gate.Reset();
    EXPECT_FALSE(gate.RetryDeferred(first, 1500));
    EXPECT_EQ(gate.Evaluate(first, 8000, true), Decision::Hold);
    EXPECT_EQ(gate.Evaluate(first, 14000, true), Decision::Timeout);
    EXPECT_EQ(gate.Evaluate(next, 14001, true), Decision::Hold);
}
