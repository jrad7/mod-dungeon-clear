/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <algorithm>
#include <cmath>
#include <vector>

#include "BlackwingLairFiremawPath.h"

// The plan for the three packs in Firemaw's room (Blackwing Lair, 469). He patrols through it, so
// the rows are only right if the gate, the walk to the tag spot and the run home fit his path.

using namespace FiremawTest;

namespace
{
    // Aggro reach of a level 60 elite on a level 60 tank, and the longest opener.
    float constexpr PACK_AGGRO = 22.0f, OPENER_RANGE = 30.0f;
    // Firemaw engages a walking level 60 unit within 23yd.
    float constexpr FIREMAW_AGGRO = 23.0f;
    float constexpr TANK_RUN = 7.0f;

    // The packs' spawns, by row: the outermost ones on each side.
    std::vector<std::vector<Xy>> const SPAWNS = {
        {{-7551.4f, -1040.7f}, {-7546.6f, -1013.3f}, {-7552.2f, -1017.3f}, {-7547.5f, -1025.9f}},
        {{-7524.0f, -1060.0f}, {-7523.3f, -1060.8f}, {-7506.4f, -1043.0f}, {-7491.5f, -1037.4f}},
        {{-7535.7f, -987.5f}, {-7527.9f, -979.7f}, {-7543.8f, -979.3f}, {-7515.7f, -960.1f}}};

    Xy Stand(ScriptedPullStage const& s) { return {s.standX, s.standY}; }
    Xy Hold(ScriptedPullStage const& s) { return {s.waitX, s.waitY}; }

    // The member the registry picks: nearest the tag spot, or furthest from the row's anchor.
    Xy Target(ScriptedPullStage const& s, std::vector<Xy> const& pack)
    {
        Xy const from = s.HasAvoidAnchor() ? Xy{s.avoidX, s.avoidY} : Stand(s);
        float const sign = s.HasAvoidAnchor() ? -1.0f : 1.0f;
        return *std::min_element(pack.begin(), pack.end(), [&](Xy const& a, Xy const& b)
                                 { return sign * Dist(from, a) < sign * Dist(from, b); });
    }
}

TEST(DungeonClearBwlFiremawTest, EachRowHoldsItsOwnPackOnly)
{
    auto const rows = FiremawRows();
    ASSERT_EQ(rows.size(), SPAWNS.size());
    for (size_t row = 0; row < rows.size(); ++row)
        for (size_t pack = 0; pack < SPAWNS.size(); ++pack)
            for (Xy const& p : SPAWNS[pack])
                EXPECT_EQ(ScriptedPullRegistry::InPack(*rows[row], p.x, p.y, 449.4f), row == pack)
                    << rows[row]->name << " at " << p.x << "," << p.y;
}

TEST(DungeonClearBwlFiremawTest, TheTagIsRangedAndOutsideEveryPackStillAlive)
{
    auto const rows = FiremawRows();
    ASSERT_EQ(rows.size(), SPAWNS.size());
    for (size_t row = 0; row < rows.size(); ++row)
    {
        EXPECT_FALSE(rows[row]->bodyPull);
        Xy const target = Target(*rows[row], SPAWNS[row]);
        EXPECT_LT(Dist(Stand(*rows[row]), target) + DC_SCRIPTED_PULL_POINT_ARRIVE, OPENER_RANGE) << rows[row]->name;
        // The wall by the door hides the nearer technicians; a tag on one of them never fires.
        if (row == 0)
            EXPECT_LT(Dist(target, {-7552.2f, -1017.3f}), 0.1f);
        for (size_t alive = row; alive < SPAWNS.size(); ++alive)
            for (Xy const& p : SPAWNS[alive])
            {
                EXPECT_GT(Dist(Stand(*rows[row]), p), PACK_AGGRO) << rows[row]->name;
                EXPECT_GT(Dist(Hold(*rows[row]), p), PACK_AGGRO) << rows[row]->name;
            }
    }
}

TEST(DungeonClearBwlFiremawTest, TheHoldPointAndTheCampAreOutOfFiremawsReachOnHisWholePath)
{
    for (ScriptedPullStage const* s : FiremawRows())
        for (float t = 0.0f; t < LapYards() / FIREMAW_WALK; t += 0.2f)
        {
            DcPatrolBoss const boss = FiremawAt(t);
            EXPECT_GT(Dist(Hold(*s), {boss.x, boss.y}), FIREMAW_AGGRO + 10.0f) << s->name;
            EXPECT_GT(Dist(Camp(*s), {boss.x, boss.y}), FIREMAW_AGGRO + DC_SCRIPTED_PULL_LEASH) << s->name;
        }
}

// From every moment of his lap the gate allows a tag, the tank gets home before he can reach it.
TEST(DungeonClearBwlFiremawTest, TheTankIsHomeBeforeFiremawIsBack)
{
    float constexpr STEP = 0.2f, CAST = 2.0f;
    for (ScriptedPullStage const* s : FiremawRows())
    {
        ASSERT_EQ(s->gateBossEntry, FIREMAW);
        float const walk = Dist(Hold(*s), Stand(*s)) / TANK_RUN;
        float const home = Dist(Stand(*s), Camp(*s)) / TANK_RUN;
        float open = 0.0f;
        int tags = 0;
        for (float t = 0.0f; t < 2.0f * LapYards() / FIREMAW_WALK; t += STEP)
        {
            open = DcPatrolGateHolds(s->gate, FiremawAt(t)) ? 0.0f : open + STEP;
            if (open <= walk)
                continue;
            ++tags;
            for (float after = 0.0f; after < CAST + home; after += STEP)
            {
                float const f = std::clamp((after - CAST) / home, 0.0f, 1.0f);
                Xy const tank = {s->standX + f * (s->campX - s->standX), s->standY + f * (s->campY - s->standY)};
                DcPatrolBoss const boss = FiremawAt(t + after);
                ASSERT_GT(Dist(tank, {boss.x, boss.y}), FIREMAW_AGGRO + 15.0f)
                    << s->name << ": tag at " << t << "s, " << after << "s after it";
            }
        }
        EXPECT_GT(tags, 0) << s->name << ": the gate never lets the tank reach the tag spot";
    }
}
