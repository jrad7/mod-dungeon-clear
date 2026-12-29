/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

// Authored-data lints for the scripted trash pulls of the Temple of Ahn'Qiraj (531). No world state: these pin the
// rows against the spawns and waypoint paths they were measured from.

#include "gtest/gtest.h"

#include <algorithm>
#include <cmath>

#include "Ai/Dungeon/DungeonClear/Data/ScriptedPullRegistry.h"

namespace
{
    struct Point
    {
        float x, y, z;
    };

    // Vem's path, acore_world.waypoint_data 876030: the part nearest the Brainwasher pack.
    Point const kVemPatrol[] = {
        {-8556.57f, 2155.94f, -5.4f}, {-8548.77f, 2163.43f, -3.6f}, {-8541.42f, 2166.77f, -3.4f},
        {-8555.97f, 2160.38f, -4.6f}, {-8570.55f, 2154.37f, -7.2f}, {-8590.43f, 2156.98f, -6.8f},
    };

    ScriptedPullStage const* AhnQirajStage(uint32 bossEntry)
    {
        for (ScriptedPullStage const* s : ScriptedPullRegistry::Rows(531))
            if (s->bossEntry == bossEntry)
                return s;
        return nullptr;
    }
}

TEST(DcTempleOfAhnQirajPullTest, BrainwasherStageHoldsItsFivePackSpawns)
{
    ScriptedPullStage const* stage = AhnQirajStage(15544);
    ASSERT_NE(stage, nullptr);

    // acore_world.creature, formation 87604.
    Point const kSpawns[] = {
        {-8548.2f, 2130.4f, -2.7f}, {-8551.4f, 2118.2f, -1.7f}, {-8541.6f, 2134.8f, -2.5f},
        {-8550.4f, 2110.0f, -0.9f}, {-8544.8f, 2124.6f, -1.8f},
    };
    for (Point const& p : kSpawns)
        EXPECT_TRUE(ScriptedPullRegistry::InPack(*stage, p.x, p.y, p.z)) << p.x << ", " << p.y;
    EXPECT_TRUE(ScriptedPullRegistry::IsPackEntry(*stage, 15233));
    EXPECT_TRUE(ScriptedPullRegistry::IsPackEntry(*stage, 15247));

    // A tank that reaches the stand spot has one in cast range.
    float nearest = 100.0f;
    for (Point const& p : kSpawns)
        nearest = std::min(nearest, std::hypot(stage->standX - p.x, stage->standY - p.y));
    EXPECT_LT(nearest, 30.0f);
}

TEST(DcTempleOfAhnQirajPullTest, BrainwasherStageFightsOutOfTheBugTriosReach)
{
    ScriptedPullStage const* stage = AhnQirajStage(15544);
    ASSERT_NE(stage, nullptr);

    for (Point const& p : kVemPatrol)
    {
        EXPECT_GT(std::hypot(stage->campX - p.x, stage->campY - p.y), 100.0f);
        EXPECT_GT(std::hypot(stage->standX - p.x, stage->standY - p.y), 60.0f);
    }
}

TEST(DcTempleOfAhnQirajPullTest, BrainwasherStageArmsShortOfTheNeighbouringPacks)
{
    ScriptedPullStage const* stage = AhnQirajStage(15544);
    ASSERT_NE(stage, nullptr);

    // The nearest spawn of formation 87598 and of formation 87606, each 3yd nearer for its wander.
    Point const kNeighbours[] = {{-8586.84f, 1985.70f, -1.5f}, {-8620.17f, 2093.82f, -1.8f}};
    for (Point const& p : kNeighbours)
        EXPECT_GT(std::hypot(stage->campX - p.x, stage->campY - p.y) - 3.0f, stage->armRadius);
    EXPECT_TRUE(ScriptedPullRegistry::InArmRange(*stage, stage->standX, stage->standY, stage->standZ));
}
