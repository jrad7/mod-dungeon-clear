/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <cmath>
#include <set>
#include <vector>

#include "Ai/Dungeon/DungeonClear/DcPullContext.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/Data/ScriptedPullRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPatrolGate.h"
#include "Ai/Dungeon/DungeonClear/Util/DcStrandedDecision.h"

// The plans on Blackwing Lair (469) in front of Ebonroc. What is pinned here is what the
// rows are only correct because of: the chain cannot skip a live pack, the Wyrmguards
// are tagged at range far from his path, and their row waits for him.

namespace
{
    using namespace DcBlackwingLair;

    float constexpr EBONROC_X = -7358.2f, EBONROC_Y = -994.3f, EBONROC_Z = 477.35f;
    // A Wyrmguard of the pack.
    float constexpr GUARD_X = -7394.6f, GUARD_Y = -956.3f, GUARD_Z = 465.1f;
    // The three homes (mod-playerbots' slots 0-2) and Krixix's spawn.
    float constexpr HOMES[3][3] = {{-7400.41f, -961.01f, 465.14f}, {-7394.61f, -956.29f, 465.15f},
                                   {-7389.70f, -951.74f, 465.15f}};
    float constexpr KRIXIX_AT[3] = {-7398.43f, -966.97f, 465.15f};
    // A walking level 60 bot is engaged 24.7yd out at most (measured); the tag is taken 2yd outside it,
    // and the opener reaches 30yd less 2.
    float constexpr BOT_AGGRO_PLUS_2 = 26.7f, OPENER_RANGE = 28.0f;
    // A walking level 60 unit is engaged by Ebonroc 23yd from him (measured).
    float constexpr EBONROC_AGGRO = 23.0f;
    // Where Ebonroc's waypoint path turns back, at the foot of the stairs.
    float constexpr EBONROC_NEAR_X = -7414.41f, EBONROC_NEAR_Y = -963.3f, EBONROC_NEAR_Z = 466.5f;
    uint32 constexpr KRIXIX = 14401;
    uint32 constexpr WYRMGUARD = 12460;

    float Dist(float ax, float ay, float az, float bx, float by, float bz)
    {
        return std::sqrt((ax - bx) * (ax - bx) + (ay - by) * (ay - by) + (az - bz) * (az - bz));
    }

    std::vector<ScriptedPullStage const*> RowsFor(uint32 bossEntry)
    {
        std::vector<ScriptedPullStage const*> out;
        for (ScriptedPullStage const* s : ScriptedPullRegistry::Rows(MAP_ID))
            if (s->bossEntry == bossEntry)
                out.push_back(s);
        return out;
    }
}

TEST(DungeonClearBwlDrakeHallTest, OrdersAreUniqueOnTheMap)
{
    std::set<uint32> orders;
    for (ScriptedPullStage const* s : ScriptedPullRegistry::Rows(MAP_ID))
        EXPECT_TRUE(orders.insert(s->order).second) << s->name;
    EXPECT_EQ(orders.size(), 6u);
}

TEST(DungeonClearBwlDrakeHallTest, TheRingRoomChainCannotSkipAPack)
{
    auto const rows = RowsFor(NPC_EBONROC);
    ASSERT_EQ(rows.size(), 6u);
    // SelectOrder only sees rows in arm range, so a row with its own anchor would let
    // a later stage arm past it. The east hall comes before the ramp and is exempt.
    for (size_t i = 2; i < rows.size(); ++i)
    {
        EXPECT_FLOAT_EQ(rows[i]->armX, rows[1]->armX) << rows[i]->name;
        EXPECT_FLOAT_EQ(rows[i]->armY, rows[1]->armY) << rows[i]->name;
        EXPECT_FLOAT_EQ(rows[i]->armRadius, rows[1]->armRadius) << rows[i]->name;
    }
    EXPECT_EQ(rows.back()->order, 5u) << "the Wyrmguards are the last pull before Ebonroc";
}

TEST(DungeonClearBwlDrakeHallTest, TheWyrmguardsAreTaggedAtRangeFarFromEbonroc)
{
    auto const rows = RowsFor(NPC_EBONROC);
    ASSERT_FALSE(rows.empty());
    ScriptedPullStage const& s = *rows.back();
    EXPECT_FALSE(s.bodyPull);
    for (auto const& h : HOMES)
        EXPECT_GE(Dist(s.standX, s.standY, s.standZ, h[0], h[1], h[2]), BOT_AGGRO_PLUS_2)
            << "outside a walking tank's aggro";
    EXPECT_GE(Dist(s.standX, s.standY, s.standZ, KRIXIX_AT[0], KRIXIX_AT[1], KRIXIX_AT[2]), BOT_AGGRO_PLUS_2);
    EXPECT_LE(Dist(s.standX, s.standY, s.standZ, HOMES[0][0], HOMES[0][1], HOMES[0][2]), OPENER_RANGE)
        << "inside a 30yd opener from the nearest home";
    EXPECT_GT(Dist(s.campX, s.campY, s.campZ, s.packX, s.packY, s.packZ), 55.0f);
    EXPECT_GT(Dist(s.campX, s.campY, s.campZ, EBONROC_X, EBONROC_Y, EBONROC_Z), 100.0f);
}

TEST(DungeonClearBwlDrakeHallTest, TheWyrmguardRowWaitsForEbonroc)
{
    auto const rows = RowsFor(NPC_EBONROC);
    ASSERT_EQ(rows.size(), 6u);

    // Only the Wyrmguards: the other packs are far from his path and keep their behaviour.
    for (size_t i = 0; i + 1 < rows.size(); ++i)
        EXPECT_EQ(rows[i]->gateBossEntry, 0u) << rows[i]->name;
    for (ScriptedPullStage const* s : rows)
        EXPECT_FALSE(s->bodyPull) << s->name << ": no row here falls back to a body pull";

    ScriptedPullStage const& s = *rows.back();
    EXPECT_EQ(s.gateBossEntry, NPC_EBONROC);
    EXPECT_EQ(s.gate.legFrom, 7u) << "the foot of his path";
    EXPECT_EQ(s.gate.legTo, 13u) << "the top, where he wanders";
    // The gate guards this pack: its reference is at the pack's own side of the room, and the tag
    // spot lies inside Ebonroc's aggro of it, so the tag is only taken with the gate open.
    EXPECT_LT(Dist(s.gate.refX, s.gate.refY, s.gate.refZ, s.packX, s.packY, s.packZ), 25.0f);
    EXPECT_LT(Dist(s.standX, s.standY, s.standZ, s.gate.refX, s.gate.refY, s.gate.refZ), EBONROC_AGGRO);
    EXPECT_GT(s.gate.clearance, 0.0f);

    // Krixix's attack calls the pack, so he is part of it.
    EXPECT_TRUE(ScriptedPullRegistry::IsPackEntry(s, WYRMGUARD));
    EXPECT_TRUE(ScriptedPullRegistry::IsPackEntry(s, KRIXIX));
    EXPECT_TRUE(ScriptedPullRegistry::InPack(s, GUARD_X, GUARD_Y, GUARD_Z));
}

namespace
{
    // Waypoints 8 and 10 of Ebonroc's path, 14yd and 30yd from the foot.
    float constexpr LOW_X = -7418.1f, LOW_Y = -976.6f, HIGH_X = -7392.4f, HIGH_Y = -983.4f;

    // The Wyrmguard row's answer with Ebonroc out of combat at (x, y), facing away from the foot.
    bool WyrmguardsWait(uint32 waypoint, float x, float y, bool moving = true)
    {
        DcPatrolGate const& gate = RowsFor(NPC_EBONROC).back()->gate;
        float const away = std::atan2(y - gate.refY, x - gate.refX);
        return DcPatrolGateHolds(gate, {true, false, moving, x, y, away, waypoint});
    }
}

TEST(DungeonClearBwlDrakeHallTest, TheWyrmguardRowWaitsWhileEbonrocWandersAtTheTop)
{
    EXPECT_TRUE(WyrmguardsWait(0, EBONROC_X, EBONROC_Y)) << "off his path";
    EXPECT_TRUE(WyrmguardsWait(13, EBONROC_X, EBONROC_Y)) << "walking back onto it";
}

TEST(DungeonClearBwlDrakeHallTest, TheWyrmguardRowIsPulledWhileEbonrocClimbsAwayFromTheFoot)
{
    for (uint32 waypoint = 7; waypoint < 13; ++waypoint)
        EXPECT_FALSE(WyrmguardsWait(waypoint, HIGH_X, HIGH_Y)) << waypoint;
}

TEST(DungeonClearBwlDrakeHallTest, TheWyrmguardRowWaitsWhileEbonrocWalksDownToTheFoot)
{
    for (uint32 waypoint = 1; waypoint < 7; ++waypoint)
        EXPECT_TRUE(WyrmguardsWait(waypoint, HIGH_X, HIGH_Y)) << waypoint;
}

TEST(DungeonClearBwlDrakeHallTest, TheWyrmguardRowWaitsUntilEbonrocIsClearOfTheFootAndMoving)
{
    EXPECT_TRUE(WyrmguardsWait(7, LOW_X, LOW_Y)) << "climbing, inside the clearance";
    EXPECT_TRUE(WyrmguardsWait(9, HIGH_X, HIGH_Y, /*moving*/ false)) << "stopped on the climb";
}

namespace
{
    // Reference point at the origin, 20yd clearance, walk-away required.
    DcPatrolGate const GATE{0.0f, 0.0f, 0.0f, 20.0f, true};
    float constexpr PI_F = 3.14159265f;
    // Facing +x is away from the reference point for a boss east of it.
    float constexpr AWAY = 0.0f;
    float constexpr TOWARDS = PI_F;
}

TEST(DcPatrolGateTest, ADeadBossOpensTheGate)
{
    EXPECT_FALSE(DcPatrolGateHolds(GATE, {false, true, true, 30.0f, 0.0f, AWAY}));
}

TEST(DcPatrolGateTest, ABossInCombatHoldsTheGate)
{
    EXPECT_TRUE(DcPatrolGateHolds(GATE, {true, true, true, 30.0f, 0.0f, AWAY}));
}

TEST(DcPatrolGateTest, ABossNearTheReferenceHoldsEvenWalkingAway)
{
    EXPECT_TRUE(DcPatrolGateHolds(GATE, {true, false, true, 10.0f, 0.0f, AWAY}));
}

TEST(DcPatrolGateTest, ABossBeyondTheClearanceAndWalkingAwayOpensTheGate)
{
    EXPECT_FALSE(DcPatrolGateHolds(GATE, {true, false, true, 30.0f, 0.0f, AWAY}));
}

TEST(DcPatrolGateTest, ABossBeyondTheClearanceWalkingTowardsHoldsTheGate)
{
    EXPECT_TRUE(DcPatrolGateHolds(GATE, {true, false, true, 30.0f, 0.0f, TOWARDS}));
}

TEST(DcPatrolGateTest, ABossBeyondTheClearanceStandingStillHoldsTheGate)
{
    EXPECT_TRUE(DcPatrolGateHolds(GATE, {true, false, false, 30.0f, 0.0f, AWAY}));
}

TEST(DcPatrolGateTest, WithoutWalkAwayAStandingBossBeyondTheClearanceOpensTheGate)
{
    DcPatrolGate const noWalk{0.0f, 0.0f, 0.0f, 20.0f, false};
    EXPECT_FALSE(DcPatrolGateHolds(noWalk, {true, false, false, 30.0f, 0.0f, TOWARDS}));
}

TEST(DcPatrolGateTest, AGateWithoutALegIgnoresTheWaypoint)
{
    EXPECT_FALSE(DcPatrolGateHolds(GATE, {true, false, true, 30.0f, 0.0f, AWAY, 13u}));
}

TEST(DcPatrolGateTest, TheClearanceIsMeasuredInTheGroundPlaneFromTheReference)
{
    DcPatrolGate const off{100.0f, -50.0f, 7.0f, 20.0f, true};
    EXPECT_TRUE(DcPatrolGateHolds(off, {true, false, true, 110.0f, -50.0f, AWAY}));
    EXPECT_FALSE(DcPatrolGateHolds(off, {true, false, true, 130.0f, -50.0f, AWAY}));
}

TEST(DcPatrolGateElapsedTest, TheHeldTimeComesOutOfTheElapsedTime)
{
    EXPECT_EQ(DcPatrolGateElapsed(10000u, 7000u), 3000u);
}

TEST(DcPatrolGateElapsedTest, NothingHeldLeavesTheElapsedTimeUnchanged)
{
    EXPECT_EQ(DcPatrolGateElapsed(10000u, 0u), 10000u);
}

TEST(DcPatrolGateElapsedTest, HeldLongerThanElapsedIsZeroNotAWrap)
{
    EXPECT_EQ(DcPatrolGateElapsed(5000u, 9000u), 0u);
}

// The pull's own bookkeeping: the phase clock stops while the gate holds.
TEST(DcPatrolGateElapsedTest, APhaseWaitingOnTheGateDoesNotRunItsWatchdogDown)
{
    DcPullContext pull;
    pull.Transition(DcPullPhase::Advancing, 1000u);

    pull.NoteGateHold(false, 2000u);
    pull.NoteGateHold(true, 4000u);
    pull.NoteGateHold(true, 9000u);
    EXPECT_EQ(pull.PhaseElapsedMs(11000u), 3000u) << "10s in the phase, 7s of them held";

    pull.NoteGateHold(false, 11000u);
    EXPECT_EQ(pull.PhaseElapsedMs(14000u), 6000u) << "the wait stays out once the gate opens";
}

TEST(DcPatrolGateElapsedTest, APhaseWithoutAGateKeepsItsPlainClock)
{
    DcPullContext pull;
    pull.Transition(DcPullPhase::Forming, 1000u);
    EXPECT_EQ(pull.PhaseElapsedMs(8000u), 7000u);
}

TEST(DcPatrolGateElapsedTest, ANewPhaseStartsWithNoHeldTime)
{
    DcPullContext pull;
    pull.Transition(DcPullPhase::Forming, 1000u);
    pull.NoteGateHold(true, 2000u);
    pull.NoteGateHold(false, 6000u);
    pull.Transition(DcPullPhase::Advancing, 7000u);
    EXPECT_EQ(pull.PhaseElapsedMs(9000u), 2000u);
}

// What the creep clock of the walk-in measures: only the wait after the tank stands on the spot.
TEST(DcPatrolGateElapsedTest, TheCreepClockSkipsTheWaitBeforeTheStandSpot)
{
    DcPullContext pull;
    pull.Transition(DcPullPhase::Advancing, 1000u);
    pull.NoteGateHold(true, 2000u);
    pull.NoteGateHold(false, 6000u);
    pull.NoteAtStand(7000u);
    EXPECT_EQ(pull.scriptedAtStandMs, 7000u);
    EXPECT_EQ(pull.GateHeldSinceStandMs(7500u), 0u) << "the 4s before the spot are not the walk-in's";

    pull.NoteGateHold(true, 8000u);
    pull.NoteGateHold(false, 10000u);
    EXPECT_EQ(pull.GateHeldSinceStandMs(11000u), 2000u);
    EXPECT_EQ(pull.GateHeldMs(11000u), 6000u) << "the phase clock still carries both waits";
}

TEST(DcPatrolGateElapsedTest, ANewPhaseForgetsTheStandSpotWait)
{
    DcPullContext pull;
    pull.Transition(DcPullPhase::Advancing, 1000u);
    pull.NoteGateHold(true, 2000u);
    pull.NoteAtStand(3000u);
    pull.Transition(DcPullPhase::Returning, 4000u);
    EXPECT_EQ(pull.GateHeldSinceStandMs(5000u), 0u);
}

// A pack with no stage latched (after an abandon, `dc skip`) still finds its gated row.
TEST(DungeonClearBwlDrakeHallTest, AWyrmguardPackIsGatedWithoutALatchedStage)
{
    ScriptedPullStage const* const wyrm = ScriptedPullRegistry::GatedStageAt(MAP_ID, WYRMGUARD, GUARD_X, GUARD_Y, GUARD_Z);
    ASSERT_NE(wyrm, nullptr);
    EXPECT_EQ(wyrm->order, 5u);
    EXPECT_EQ(ScriptedPullRegistry::GatedStageAt(MAP_ID, KRIXIX, -7397.0f, -952.0f, 465.1f), wyrm)
        << "Krixix comes with the pack";

    EXPECT_EQ(ScriptedPullRegistry::GatedStageAt(MAP_ID, WYRMGUARD, -7455.0f, -992.0f, 449.9f), nullptr)
        << "the east hall's Wyrmguard is another pack, far from his path";
    EXPECT_EQ(ScriptedPullRegistry::GatedStageAt(MAP_ID, 12461, GUARD_X, GUARD_Y, GUARD_Z), nullptr)
        << "an entry the row does not list";
    EXPECT_EQ(ScriptedPullRegistry::GatedStageAt(MAP_ID + 1, WYRMGUARD, GUARD_X, GUARD_Y, GUARD_Z), nullptr);
}

TEST(DcPatrolGateTest, OnlyAFightOnThePackFreesTheTank)
{
    EXPECT_TRUE(DcPatrolGateBinds(true, false)) << "a stray's combat flag is not a fight on the pack";
    EXPECT_FALSE(DcPatrolGateBinds(true, true));
    EXPECT_FALSE(DcPatrolGateBinds(false, false));
    EXPECT_FALSE(DcPatrolGateBinds(false, true));
}

// The tag leg of a gated stage: the driver is on its hold point when the gate opens.
TEST(DcPatrolGateLegTest, ADrivingTankWalksToTheHoldPointWhileTheGateHolds)
{
    EXPECT_EQ(DcPatrolGateLeg(true, 62.0f, false, false, 5.0f), DcGateLeg::WalkToHold);
    EXPECT_EQ(DcPatrolGateLeg(true, 20.0f, false, false, 5.0f), DcGateLeg::WalkToHold);
}

TEST(DcPatrolGateLegTest, ATankOnTheHoldPointWaitsThere)
{
    EXPECT_EQ(DcPatrolGateLeg(true, 0.0f, false, false, 5.0f), DcGateLeg::WaitAtHold);
    EXPECT_EQ(DcPatrolGateLeg(true, 5.0f, false, false, 5.0f), DcGateLeg::WaitAtHold);
    EXPECT_EQ(DcPatrolGateLeg(true, 3.0f, true, false, 5.0f), DcGateLeg::WaitAtHold)
        << "within the arrival radius, nearer or not, it stays put";
}

TEST(DcPatrolGateLegTest, ATankNearerThePackThanTheHoldPointGoesBackToIt)
{
    EXPECT_EQ(DcPatrolGateLeg(true, 10.0f, true, false, 5.0f), DcGateLeg::BackToHold);
    EXPECT_EQ(DcPatrolGateLeg(true, 7.3f, true, false, 5.0f), DcGateLeg::BackToHold)
        << "on its way to the tag spot, 7yd on, the gate closes";
}

TEST(DcPatrolGateLegTest, AnOpenGateOrATaggedPackLetsTheLegRun)
{
    EXPECT_EQ(DcPatrolGateLeg(false, 62.0f, false, false, 5.0f), DcGateLeg::Proceed);
    EXPECT_EQ(DcPatrolGateLeg(false, 0.0f, false, false, 5.0f), DcGateLeg::Proceed);
    EXPECT_EQ(DcPatrolGateLeg(false, 10.0f, true, false, 5.0f), DcGateLeg::Proceed);
    EXPECT_EQ(DcPatrolGateLeg(true, 10.0f, true, true, 5.0f), DcGateLeg::Proceed)
        << "tagged: the pack is already coming";
    EXPECT_EQ(DcPatrolGateLeg(true, 0.0f, false, true, 5.0f), DcGateLeg::Proceed);
}

TEST(DungeonClearBwlDrakeHallTest, TheHoldPointIsOutsideEbonrocsAggroAndFartherFromThePackThanTheTagSpot)
{
    auto const rows = RowsFor(NPC_EBONROC);
    ASSERT_FALSE(rows.empty());
    ScriptedPullStage const& s = *rows.back();
    ASSERT_TRUE(s.HasWaitPoint());
    float const foot = Dist(s.waitX, s.waitY, s.waitZ, s.gate.refX, s.gate.refY, s.gate.refZ);
    // The tank may stop the arrival radius short of the point, and must still not be engaged by him
    // at the foot (a walking level 60 unit is engaged 23yd out): a radius that eats the margin
    // fails here.
    float const arrive = ScriptedPullArriveRadius(s, 5.0f);
    EXPECT_FLOAT_EQ(arrive, DC_SCRIPTED_PULL_POINT_ARRIVE) << "a row with a hold point is not walked to by a camp's 5yd";
    EXPECT_GE(foot - arrive, EBONROC_AGGRO + 2.0f)
        << "the driver waits while he is at the foot and is not engaged by him";
    EXPECT_GE(foot, s.gate.clearance);
    // ...and the tag spot, reached with the same radius, is still inside the opener.
    EXPECT_LE(Dist(s.standX, s.standY, s.standZ, HOMES[0][0], HOMES[0][1], HOMES[0][2]) +
                  arrive, OPENER_RANGE + 2.0f);
    for (auto const& h : HOMES)
        EXPECT_GT(Dist(s.waitX, s.waitY, s.waitZ, h[0], h[1], h[2]),
                  Dist(s.standX, s.standY, s.standZ, h[0], h[1], h[2]))
            << "farther from every home than the tag spot";
    float hx, hy, hz;
    s.HoldPoint(hx, hy, hz);
    EXPECT_FLOAT_EQ(hx, s.waitX);
}

TEST(DungeonClearBwlDrakeHallTest, OnlyTheWyrmguardRowHasAHoldPoint)
{
    auto const rows = RowsFor(NPC_EBONROC);
    ASSERT_EQ(rows.size(), 6u);
    for (size_t i = 0; i + 1 < rows.size(); ++i)
    {
        EXPECT_FALSE(rows[i]->HasWaitPoint()) << rows[i]->name;
        float hx, hy, hz;
        rows[i]->HoldPoint(hx, hy, hz);
        EXPECT_FLOAT_EQ(hx, rows[i]->standX) << "a row without one waits on its stand spot";
        EXPECT_FLOAT_EQ(hy, rows[i]->standY);
    }
    EXPECT_TRUE(rows.back()->HasWaitPoint());
    for (ScriptedPullStage const* s : ScriptedPullRegistry::Rows(585))
        EXPECT_FALSE(s->HasWaitPoint()) << s->name;
}

// The stranded-recovery clock while a gated stage keeps the driver at its hold point.
namespace
{
    // One second of the clock per step, as Evaluate runs it: `active` is a gated wait.
    std::uint32_t RunStrandClock(std::uint32_t stamp, std::uint32_t startMs, int seconds, int activeSeconds)
    {
        std::uint32_t look = 0;
        for (int k = 0; k <= seconds; ++k)
        {
            std::uint32_t const now = startMs + 1000u * static_cast<std::uint32_t>(k);
            if (!DcPatrolGateStrandWait(true, k <= activeSeconds, false))
            {
                look = 0;
                continue;
            }
            stamp = DcPatrolGateStrandStamp(stamp, DcPatrolGateStrandShift(look, now, 5000u), now);
            look = now;
        }
        return stamp;
    }

    DcStrandedDecision::Result Decide(std::uint32_t stamp, std::uint32_t now)
    {
        DcStrandedDecision::Inputs in;
        in.nowMs = now;
        in.lastProgressMs = stamp;
        in.noProgressTimeoutMs = 60000u;
        in.maxSpread = 40.0f;
        DcStrandedDecision::Member tank, follower;
        tank.isTank = true;
        follower.isBot = follower.isAlive = follower.onMap = true;
        follower.distToTank = 53.0f;
        return DcStrandedDecision::Decide(in, {tank, follower});
    }
}

TEST(DcPatrolGateStrandTest, FiftySecondsOfAGatedWaitDoNotCountTowardTheTimeout)
{
    std::uint32_t const stamp = RunStrandClock(1000u, 1000u, 60, 50);
    EXPECT_EQ(61000u - stamp, 10000u) << "60s out of range, 50s of them at the stand spot: 10s counted";
    EXPECT_FALSE(Decide(stamp, 61000u).recover);
}

TEST(DcPatrolGateStrandTest, WithoutAGatedWaitTheSameSixtySecondsStrandTheFollower)
{
    std::uint32_t const stamp = RunStrandClock(1000u, 1000u, 60, -1);
    EXPECT_EQ(stamp, 1000u);
    EXPECT_TRUE(Decide(stamp, 61000u).recover);
}

TEST(DcPatrolGateStrandTest, AGapInTheLooksIsCappedAndAFirstLookShiftsNothing)
{
    EXPECT_EQ(DcPatrolGateStrandShift(0u, 9000u, 5000u), 0u);
    EXPECT_EQ(DcPatrolGateStrandShift(1000u, 31000u, 5000u), 5000u);
    EXPECT_EQ(DcPatrolGateStrandShift(1000u, 1400u, 5000u), 400u);
    EXPECT_EQ(DcPatrolGateStrandStamp(9000u, 5000u, 10000u), 10000u) << "never later than now";
}

TEST(DcPatrolGateStrandTest, AWaitCountsOnlyWhileTheGateHoldsAtThisLookAndTheTargetIsUntagged)
{
    EXPECT_TRUE(DcPatrolGateStrandWait(true, true, false));
    EXPECT_FALSE(DcPatrolGateStrandWait(true, false, false)) << "Forming records no hold: it never counts";
    EXPECT_FALSE(DcPatrolGateStrandWait(true, true, true)) << "tagged: the fight clock takes over";
    EXPECT_FALSE(DcPatrolGateStrandWait(false, true, false)) << "a row without a gate, or one not latched";
}
