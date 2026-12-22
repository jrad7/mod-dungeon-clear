/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option) any later version.
 */

#include "gtest/gtest.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/ZulFarrakRamp.h"

using DcZulFarrakRamp::IsDownhillChase;
using DcZulFarrakRamp::IsHoldingPhase;
using DcZulFarrakRamp::ReachStepEnd;

TEST(DcZulFarrakRampTest, HoldEndsAtBossSpawnEvenIfCombatOutlastsTheWaves)
{
    EXPECT_FALSE(IsHoldingPhase(0));   // untouched or reset
    EXPECT_TRUE(IsHoldingPhase(1));    // cages open
    EXPECT_TRUE(IsHoldingPhase(5));    // wave two
    EXPECT_FALSE(IsHoldingPhase(6));   // both bosses spawn
    EXPECT_FALSE(IsHoldingPhase(7));   // Bly's crew descends
    EXPECT_FALSE(IsHoldingPhase(12));  // encounter done
}

TEST(DcZulFarrakRampTest, MeleeCanInterceptShortOfTheLineButNotFollowBeyondIt)
{
    EXPECT_FALSE(IsDownhillChase(1250.0f, ReachStepEnd({1886, 1250, 30}, {1886, 1234, 30}, 3).y));
    EXPECT_TRUE(IsDownhillChase(1241.0f, ReachStepEnd({1886, 1241, 30}, {1886, 1234, 30}, 3).y));
}

TEST(DcZulFarrakRampTest, SpellReachKeepsItsStandoffAndAllowsAnInRangeCast)
{
    EXPECT_FALSE(IsDownhillChase(1250.0f, ReachStepEnd({1886, 1250, 30}, {1886, 1210, 30}, 33).y));
    EXPECT_TRUE(IsDownhillChase(1241.0f, ReachStepEnd({1886, 1241, 30}, {1886, 1200, 30}, 33).y));
    EXPECT_FALSE(IsDownhillChase(1241.0f, ReachStepEnd({1886, 1241, 30}, {1886, 1220, 10}, 33).y));
}

TEST(DcZulFarrakRampTest, ReachStepAccountsForTheStairsHeight)
{
    // The flat target is in melee range; the lower target has the same Y but
    // actually needs a step that carries the bot below the line.
    EXPECT_FALSE(IsDownhillChase(1240.5f, ReachStepEnd({1886, 1240.5f, 25}, {1886, 1238.5f, 25}, 3).y));
    EXPECT_TRUE(IsDownhillChase(1240.5f, ReachStepEnd({1886, 1240.5f, 25}, {1886, 1238.5f, 18}, 3).y));
}

TEST(DcZulFarrakRampTest, LineAndUphillRecoveryStayOpen)
{
    EXPECT_FALSE(IsDownhillChase(1250.0f, 1240.0f));
    EXPECT_TRUE(IsDownhillChase(1240.0f, 1239.0f));
    EXPECT_FALSE(IsDownhillChase(1235.0f, 1238.0f));
    EXPECT_FALSE(IsDownhillChase(1235.0f, 1235.0f));
    EXPECT_TRUE(IsDownhillChase(1235.0f, 1234.0f));
}
