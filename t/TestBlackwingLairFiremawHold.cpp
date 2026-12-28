/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <cstdint>

#include "Ai/Dungeon/DungeonClear/DcRunState.h"
#include "Ai/Dungeon/DungeonClear/Util/DcBossHold.h"
#include "Ai/Dungeon/DungeonClear/Util/DcBossHoldDecision.h"
#include "BlackwingLairFiremawPath.h"

// The hold before Firemaw (Blackwing Lair, 469): wait behind the wall by the door, engage him there.

using namespace FiremawTest;

namespace
{
    // At the hold with the rows clear, a player watching and Firemaw walking off in the east hall.
    DcBossHoldState ClearedAtHold()
    {
        DcBossHoldState s;
        s.attended = s.nearHold = s.byHold = s.atHold = true;
        s.bossX = -7466.0f;
        s.bossY = -987.0f;
        s.bossOrientation = 0.6f;
        return s;
    }

    DcBossHoldState WithBossAt(DcBossHoldState s, DcPatrolBoss const& boss)
    {
        s.bossX = boss.x;
        s.bossY = boss.y;
        s.bossOrientation = boss.orientation;
        return s;
    }
}

TEST(DungeonClearBwlFiremawHoldTest, TheHoldIsBehindTheWallAndMeetsHimAtHisTurnPoint)
{
    DcBossHoldPlace const* const hold = DcFindBossHold(BWL, FIREMAW);
    ASSERT_NE(hold, nullptr);
    for (ScriptedPullStage const* s : FiremawRows())
        EXPECT_LT(Dist({hold->holdX, hold->holdY}, Camp(*s)), 0.1f);
    EXPECT_LT(Dist({hold->meetX, hold->meetY}, PATH[0]), 0.1f);
}

TEST(DungeonClearBwlFiremawHoldTest, TheRunPausesOnceTheRowsAreClearAndGoesOnWhenHeComes)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    DcBossHoldState s = ClearedAtHold();
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::MusterAndPause);
    s.atHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WalkToHold);
    // A pack is left: by the wall the pull goes on, out in the room (after a death) the tank goes back first.
    s.packsLeft = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::None);
    s.byHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WalkToHold);
    s = ClearedAtHold();
    s.mustered = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WaitForBoss);
}

// A test run has no player to resume it, and fails when it stays paused.
TEST(DungeonClearBwlFiremawHoldTest, ARunNobodyWatchesMustersAndWaitsWithoutPausing)
{
    DcBossHoldState s = ClearedAtHold();
    s.attended = false;
    EXPECT_EQ(DcBossHoldDecide(*DcFindBossHold(BWL, FIREMAW), s), DcBossHoldStep::Muster);
}

TEST(DungeonClearBwlFiremawHoldTest, ItLetsHimGoOnlyFromTheHoldAndTakesHimBackIfHeWalksPast)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    DcPatrolBoss const near = FiremawAt(LapYards() / FIREMAW_WALK - 25.0f / FIREMAW_WALK);
    DcBossHoldState s = WithBossAt(ClearedAtHold(), near);
    s.mustered = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::Release);
    s.atHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WalkToHold);
    // Released, then he walks off past the range: the hold takes the tank back.
    s = ClearedAtHold();
    s.mustered = s.released = true;
    s.atHold = s.byHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::Retract);
    s.bossInCombat = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::None);
}

TEST(DungeonClearBwlFiremawHoldTest, TheMusterThePauseAndThePullWaitForTheDead)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    DcBossHoldState s = ClearedAtHold();
    s.rezPending = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WaitForBoss);
    s.attended = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WaitForBoss);
    // Out in the room the tank still walks to the wall: the dead are raised from there.
    s.atHold = s.byHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WalkToHold);

    s = WithBossAt(ClearedAtHold(), FiremawAt((LapYards() - 25.0f) / FIREMAW_WALK));
    s.mustered = s.rezPending = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WaitForBoss);
}

TEST(DungeonClearBwlFiremawHoldTest, ATankThatHasToRaiseSomeoneIsLeftToIt)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    DcBossHoldState s = ClearedAtHold();
    s.raising = s.rezPending = true;
    s.atHold = s.byHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::None);
    s.packsLeft = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::None);
}

TEST(DungeonClearBwlFiremawHoldTest, ATankThatStandsOnTheWayIsStuck)
{
    DcBossHoldWalk walk;
    std::uint32_t const start = 1000;
    for (std::uint32_t ms = 0; ms < DC_BOSS_HOLD_STUCK_MS; ms += 500)
        EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.0f, -1040.0f, start + ms), DcBossHoldWalkState::Waiting) << ms;
    // Jitter on the spot is not progress.
    EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.5f, -1040.0f, start + DC_BOSS_HOLD_STUCK_MS), DcBossHoldWalkState::Stuck);
    EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.0f, -1040.0f, start + DC_BOSS_HOLD_STUCK_MS + 500),
              DcBossHoldWalkState::Stuck);
    EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.0f, -1044.0f, start + DC_BOSS_HOLD_STUCK_MS + 1000),
              DcBossHoldWalkState::Moving);
}

TEST(DungeonClearBwlFiremawHoldTest, AWalkingTankIsNeverStuck)
{
    DcBossHoldWalk walk;
    std::uint32_t ms = 1000;
    EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.0f, -900.0f, ms), DcBossHoldWalkState::Waiting);
    for (int i = 1; i <= 40; ++i)
        EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.0f, -900.0f - 3.5f * i, ms += 500), DcBossHoldWalkState::Moving) << i;
}

// The bot ticks every 100ms or so, and covers well under a step between two ticks.
TEST(DungeonClearBwlFiremawHoldTest, ProgressAddsUpOverShortTicks)
{
    DcBossHoldWalk walk;
    int moved = 0;
    for (std::uint32_t i = 0; i * 100 <= 2 * DC_BOSS_HOLD_STUCK_MS; ++i)
    {
        DcBossHoldWalkState const state = DcBossHoldWalkTick(walk, -7560.0f, -900.0f - 0.7f * i, 1000 + i * 100);
        ASSERT_NE(state, DcBossHoldWalkState::Stuck) << i;
        moved += state == DcBossHoldWalkState::Moving;
    }
    EXPECT_GT(moved, 0);
}

// Otherwise the stall stays up while the tank pulls, and arms the fallback that engages the nearest mob.
TEST(DungeonClearBwlFiremawHoldTest, ATankMovedToTheCampTakesItsStallBack)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    DcBossHoldState s = ClearedAtHold();
    s.packsLeft = true;
    s.walkStalled = true;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::Arrived);
    s.byHold = false;
    EXPECT_EQ(DcBossHoldDecide(hold, s), DcBossHoldStep::WalkToHold);
}

TEST(DungeonClearBwlFiremawHoldTest, AFreshMeasureKeepsTheStallThatIsUp)
{
    DcBossHoldWalk walk;
    DcBossHoldWalkTick(walk, -7560.0f, -1040.0f, 1000);
    walk.stalled = true;
    DcBossHoldWalkTick(walk, -7560.0f, -1040.0f, 1000 + DC_BOSS_HOLD_WALK_GAP_MS + 1);
    EXPECT_TRUE(walk.stalled);
    DcBossHoldWalkTick(walk, -7560.0f, -1044.0f, 1000 + DC_BOSS_HOLD_WALK_GAP_MS + 500);
    EXPECT_FALSE(walk.stalled);
}

TEST(DungeonClearBwlFiremawHoldTest, AnInterruptedWalkIsMeasuredAfresh)
{
    DcBossHoldWalk walk;
    DcBossHoldWalkTick(walk, -7560.0f, -1040.0f, 1000);
    std::uint32_t const later = 1000 + DC_BOSS_HOLD_STUCK_MS + DC_BOSS_HOLD_WALK_GAP_MS;
    EXPECT_EQ(DcBossHoldWalkTick(walk, -7560.0f, -1040.0f, later), DcBossHoldWalkState::Waiting);
}

TEST(DungeonClearBwlFiremawHoldTest, AWipeOnHimArmsTheHoldAgain)
{
    DcRunState run;
    run.waitedBossGuid = ObjectGuid::Create<HighGuid::Unit>(FIREMAW, 1u);
    run.releasedBossGuid = run.waitedBossGuid;
    run.musterBossEntry = FIREMAW;
    run.holdWalk.started = true;
    DcBossHold::Rearm(run, BWL);
    EXPECT_TRUE(run.waitedBossGuid.IsEmpty());
    EXPECT_TRUE(run.releasedBossGuid.IsEmpty());
    EXPECT_EQ(run.musterBossEntry, 0u);
    EXPECT_FALSE(run.holdWalk.started);
}

TEST(DungeonClearBwlFiremawHoldTest, AWipeElsewhereKeepsTheWaitAtAnotherBoss)
{
    DcRunState run;
    run.waitedBossGuid = ObjectGuid::Create<HighGuid::Unit>(12017u /* Broodlord */, 1u);
    run.musterBossEntry = 12017;
    DcBossHold::Rearm(run, BWL);
    EXPECT_FALSE(run.waitedBossGuid.IsEmpty());
    EXPECT_EQ(run.musterBossEntry, 12017u);
}

TEST(DungeonClearBwlFiremawHoldTest, TheHoldOnlyRunsInHisRoom)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    EXPECT_TRUE(DcBossHoldIsNear(hold, -7570.0f, -1063.0f, 449.2f));
    EXPECT_TRUE(DcBossHoldIsNear(hold, -7510.0f, -996.0f, 449.2f));  // the furthest tag spot
    EXPECT_FALSE(DcBossHoldIsNear(hold, -7673.0f, -1108.0f, 449.2f));  // the far end of Broodlord's room
    EXPECT_FALSE(DcBossHoldIsNear(hold, -7570.0f, -1063.0f, 408.0f));
}

TEST(DungeonClearBwlFiremawHoldTest, EveryLapHeComesOnceWithinTheMeetRange)
{
    DcBossHoldPlace const& hold = *DcFindBossHold(BWL, FIREMAW);
    float open = 0.0f;
    int windows = 0;
    for (float t = 0.0f; t < LapYards() / FIREMAW_WALK; t += 0.2f)
    {
        DcPatrolBoss const boss = FiremawAt(t);
        if (DcBossIsComing(hold, boss.x, boss.y, boss.orientation))
        {
            if (open == 0.0f)
                ++windows;
            open += 0.2f;
        }
    }
    EXPECT_EQ(windows, 1);
    EXPECT_GT(open, 2.5f);
}
