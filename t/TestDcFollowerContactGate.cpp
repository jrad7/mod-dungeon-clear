/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include "DcFollowerContactGate.h"
#include "DcLootPolicy.h"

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

TEST(DcFollowerContactGate, TestsTheMiddleLegWithSafeWaypoints)
{
    G3D::Vector3 const tank{0, 20, 0}, hostile{10, 0, 0};
    G3D::Vector3 const path[]{{0, -10, 0}, {8, -8, 0}, {12, -8, 0}, {20, -10, 0}};
    EXPECT_FALSE(EntersAhead(tank, path, hostile, 8, 3));
    EXPECT_TRUE(EntersAhead(tank, path, hostile, 8.1f, 3));
}

TEST(DcFollowerContactGate, RampOnlyEntersTheVerticalBandFarFromTheHostile)
{
    G3D::Vector3 const tank{-50, 0, 0}, hostile{0, 0, 0};
    G3D::Vector3 const ramp[]{{-20, 0, 0}, {20, 0, 40}};
    G3D::Vector3 const flat[]{{-20, 0, 0}, {20, 0, 0}};
    EXPECT_FALSE(EntersAhead(tank, ramp, hostile, 16, 3));
    EXPECT_TRUE(EntersAhead(tank, flat, hostile, 16, 3));
}

TEST(DcFollowerContactGate, CurvePaddingCatchesReachAndHeightExposures)
{
    G3D::Vector3 const tank{-30, 0, 0}, hostile{0, 0, 0};
    G3D::Vector3 const nearRadius[]{{-20, 5.2f, 0}, {20, 5.2f, 0}};
    EXPECT_FALSE(EntersAhead(tank, nearRadius, hostile, 5, 3));
    EXPECT_TRUE(EntersAhead(tank, nearRadius, hostile, 5, 3, 0.5f));
    G3D::Vector3 const nearHeight[]{{-20, 0, 3.2f}, {20, 0, 3.2f}};
    EXPECT_FALSE(EntersAhead(tank, nearHeight, hostile, 5, 3));
    EXPECT_TRUE(EntersAhead(tank, nearHeight, hostile, 5, 3, 0.5f));
}

TEST(DcFollowerContactGate, VerySmallIntrusionDoesNotBlockTheLootWalk)
{
    G3D::Vector3 const tank{0, 0, 0}, hostile{10, 0, 0};
    G3D::Vector3 const nudge[]{{5, 0, 0}, {5.1f, 0, 0}};
    G3D::Vector3 const walk[]{{5, 0, 0}, {5.5f, 0, 0}};
    EXPECT_FALSE(EntersAhead(tank, nudge, hostile, 6, 3));
    EXPECT_TRUE(EntersAhead(tank, walk, hostile, 6, 3));
}

TEST(DcFollowerContactGate, OnlyIdleAggressiveAttackableCreaturesCanBlockLoot)
{
    using Flag = bool NoticeState::*;
    struct Case { char const* description; Flag flag; bool value; };
    Case const exclusions[] = {
        {"defensive or passive", &NoticeState::aggressive, false},
        {"in combat", &NoticeState::engaged, true},
        {"evading", &NoticeState::evading, true},
        {"trigger", &NoticeState::trigger, true},
        {"totem", &NoticeState::totem, true},
        {"critter", &NoticeState::critter, true},
        {"civilian", &NoticeState::civilian, true},
        {"neutral", &NoticeState::neutral, true},
        {"immune to players", &NoticeState::immune, true},
        {"non-attackable", &NoticeState::nonAttackable, true},
    };
    NoticeState const ordinary{.aggressive = true};
    EXPECT_TRUE(CanNotice(ordinary));
    for (auto const& excluded : exclusions)
    {
        auto state = ordinary;
        state.*excluded.flag = excluded.value;
        EXPECT_FALSE(CanNotice(state)) << excluded.description;
    }
}

TEST(DcFollowerContactGate, PendingCorpseHoldDoesNotApplyToAnExplicitChestApproach)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    ObjectGuid const corpse{HighGuid::Unit, 641, 1u};
    ObjectGuid const chest{HighGuid::GameObject, 2843, 1u};
    ASSERT_EQ(gate.EvaluateExposure(pack, 1000, false), Decision::Hold);
    auto deferred = [&](ObjectGuid const& target)
    {
        return GuardsLootTarget(target) && gate.RetryDeferred(pack, 1001, false);
    };
    EXPECT_FALSE(deferred(chest));
    EXPECT_TRUE(deferred(corpse));
}

TEST(DcFollowerContactGate, CorpseSkipExpiresOnTimeAcrossClockRollover)
{
    constexpr uint32 justBeforeWrap = 0xFFFF'FFF0u;
    uint32 const expiry = DcLootPolicy::SkipExpiry(justBeforeWrap, 60'000);
    EXPECT_FALSE(DcLootPolicy::SkipExpired(justBeforeWrap, expiry));
    EXPECT_FALSE(DcLootPolicy::SkipExpired(0u, expiry));
    EXPECT_FALSE(DcLootPolicy::SkipExpired(59'983u, expiry));
    EXPECT_TRUE(DcLootPolicy::SkipExpired(59'984u, expiry));

    uint32 const atSentinel = DcLootPolicy::SkipExpiry(justBeforeWrap, 16);
    EXPECT_FALSE(DcLootPolicy::SkipExpired(0u, atSentinel));
    EXPECT_TRUE(DcLootPolicy::SkipExpired(1u, atSentinel));
    uint32 const sticky = DcLootPolicy::SkipExpiry(justBeforeWrap, DcLootPolicy::LOOT_SKIP_STICKY);
    EXPECT_FALSE(DcLootPolicy::SkipExpired(justBeforeWrap, sticky));
    EXPECT_FALSE(DcLootPolicy::SkipExpired(60'000u, sticky));
}

TEST(DcFollowerContactGate, LootRetryDoesNotExtendDeadlineAndExpirySkipsCorpse)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    EXPECT_FALSE(gate.RetryDeferred(pack, 1000, false));
    ASSERT_EQ(gate.EvaluateExposure(pack, 1000, false), Decision::Hold);
    EXPECT_TRUE(gate.RetryDeferred(pack, 1499, false));
    EXPECT_FALSE(gate.RetryDeferred(pack, 1500, false));
    ASSERT_EQ(gate.EvaluateExposure(pack, 6900, false), Decision::Hold);
    EXPECT_TRUE(gate.RetryDeferred(pack, 6999, false));
    EXPECT_FALSE(gate.RetryDeferred(pack, 7000, false));
    EXPECT_EQ(gate.EvaluateExposure(pack, 7000, false), Decision::SkipTimeout);
    EXPECT_EQ(gate.EvaluateExposure(pack, 9000, false), Decision::SkipTimeout);
}

TEST(DcFollowerContactGate, DetectingTankLootYieldRechecksExposureAndSkipsImmediately)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    ASSERT_EQ(gate.EvaluateExposure(pack, 1000, false), Decision::Hold);
    EXPECT_TRUE(gate.RetryDeferred(pack, 1001, false));
    EXPECT_FALSE(gate.RetryDeferred(pack, 1001, true));
    EXPECT_EQ(gate.EvaluateExposure(pack, 1001, true), Decision::SkipTankYield);
}

TEST(DcFollowerContactGate, SkippingForTankYieldDoesNotSpendAContactHold)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    EXPECT_EQ(gate.EvaluateExposure(pack, 1000, true), Decision::SkipTankYield);
    EXPECT_FALSE(gate.RetryDeferred(pack, 1001, false));
    EXPECT_EQ(gate.EvaluateExposure(pack, 9000, false), Decision::Hold);
    EXPECT_EQ(gate.EvaluateExposure(pack, 15000, false), Decision::SkipTimeout);
}

TEST(DcFollowerContactGate, SamePackRenewsOnlyAfterTwelveSecondsWithoutExposure)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    ASSERT_EQ(gate.EvaluateExposure(pack, 1000, false), Decision::Hold);
    ASSERT_EQ(gate.EvaluateExposure(pack, 7000, false), Decision::SkipTimeout);
    EXPECT_EQ(gate.EvaluateExposure(pack, 18999, false), Decision::SkipTimeout);
    EXPECT_EQ(gate.EvaluateExposure(pack, 30999, false), Decision::Hold);
}

TEST(DcFollowerContactGate, DifferentDirectTargetGetsABudgetBeforeThereIsAVerdict)
{
    Episode gate;
    auto const first = Pack::ForApproach(1, 0, 0, 2, 3);
    auto const next = Pack::ForApproach(1, 0, 0, 4, 3);
    ASSERT_EQ(gate.EvaluateExposure(first, 1000, false), Decision::Hold);
    ASSERT_EQ(gate.EvaluateExposure(first, 7000, false), Decision::SkipTimeout);
    EXPECT_EQ(gate.EvaluateExposure(next, 7001, false), Decision::Hold);
    auto const planned = Pack::ForApproach(1, 0, 4, 5, 3);
    auto const tagged = Pack::ForApproach(1, 4, 5, 6, 3);
    EXPECT_TRUE(gate.RetryDeferred(planned, 7002, false));
    EXPECT_TRUE(gate.RetryDeferred(tagged, 7002, false));
    EXPECT_EQ(gate.EvaluateExposure(tagged, 13001, false), Decision::SkipTimeout);
}

TEST(DcFollowerContactGate, DifferentInstanceDoesNotInheritTheRetryOrSpentBudget)
{
    Episode gate;
    Pack const first{1, 2, 3}, next{1, 2, 4};
    ASSERT_EQ(gate.EvaluateExposure(first, 1000, false), Decision::Hold);
    EXPECT_FALSE(gate.RetryDeferred(next, 1001, false));
    ASSERT_EQ(gate.EvaluateExposure(first, 7000, false), Decision::SkipTimeout);
    EXPECT_EQ(gate.EvaluateExposure(next, 7001, false), Decision::Hold);
}

TEST(DcFollowerContactGate, ReplacementTankDoesNotInheritRetryOrSpentBudget)
{
    Episode gate;
    Pack const first{1, 2, 3}, replacement{4, 2, 3};
    ASSERT_EQ(gate.EvaluateExposure(first, 1000, false), Decision::Hold);
    EXPECT_FALSE(gate.RetryDeferred(replacement, 1001, false));
    ASSERT_EQ(gate.EvaluateExposure(first, 7000, false), Decision::SkipTimeout);
    EXPECT_EQ(gate.EvaluateExposure(replacement, 7001, false), Decision::Hold);
}

TEST(DcFollowerContactGate, ResetAtContactOrNewRunClearsRetryAndExpiredHold)
{
    Episode gate;
    Pack const pack{1, 2, 3};
    EXPECT_EQ(gate.EvaluateExposure(pack, 1000, false), Decision::Hold);
    gate.Reset();
    EXPECT_FALSE(gate.RetryDeferred(pack, 1001, false));
    EXPECT_EQ(gate.EvaluateExposure(pack, 1001, false), Decision::Hold);
    EXPECT_EQ(gate.EvaluateExposure(pack, 7001, false), Decision::SkipTimeout);
    gate.Reset();
    EXPECT_EQ(gate.EvaluateExposure(pack, 7002, false), Decision::Hold);
}
