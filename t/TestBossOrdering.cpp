/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <optional>
#include <unordered_set>
#include <vector>

#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "Ai/Dungeon/DungeonClear/Util/DcBossOrdering.h"

// Golden table for the boss-ordering kernel behind two shipped regressions
// (mid-list kill backtracking to boss #1; same-index siblings stranded).
// PickTarget is pure — encounter-ordered candidates + committed identity in,
// chosen candidate out — so every behavior is pinned here without game state.

namespace
{
    // Candidate factory. `order` < 0 leaves orderOverride at -1 (order by
    // encounterIndex); >= 0 sets an explicit clear-order override.
    DungeonBossInfo B(uint32 entry, uint32 encounterIndex, int32 order = -1)
    {
        DungeonBossInfo b;
        b.entry = entry;
        b.encounterIndex = encounterIndex;
        b.orderOverride = order;
        return b;
    }

    // Convenience: PickTarget with no prior commit.
    std::optional<DungeonBossInfo> Fresh(std::vector<DungeonBossInfo> const& cands)
    {
        return DcBossOrdering::PickTarget(cands, /*stickyEntry*/ 0, /*idx*/ 0,
                                          /*haveStickyIndex*/ false);
    }

    // Convenience: PickTarget holding a prior commit at (entry, orderKey).
    std::optional<DungeonBossInfo> Held(std::vector<DungeonBossInfo> const& cands,
                                        uint32 stickyEntry, uint32 stickyOrderKey)
    {
        return DcBossOrdering::PickTarget(cands, stickyEntry, stickyOrderKey,
                                          /*haveStickyIndex*/ true);
    }
}

// --- empty / fresh --------------------------------------------------------

TEST(DcBossOrderingTest, EmptyCandidatesReturnsNullopt)
{
    EXPECT_FALSE(DcBossOrdering::PickTarget({}, 0, 0, false).has_value());
    EXPECT_FALSE(DcBossOrdering::PickTarget({}, 111, 5, true).has_value());
}

TEST(DcBossOrderingTest, FreshSelectionTakesLowestIndex)
{
    // cands arrive in encounter order; the fresh pick is always the front.
    std::vector<DungeonBossInfo> cands{B(10, 0), B(20, 1), B(30, 2)};
    auto pick = Fresh(cands);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 10u);
}

// --- commit-and-hold ------------------------------------------------------

TEST(DcBossOrderingTest, CommitHeldWhileStickyStillPresent)
{
    // Sticky boss 20 is still a candidate: return it unchanged, no re-rank to
    // the lowest-index survivor.
    std::vector<DungeonBossInfo> cands{B(10, 0), B(20, 1), B(30, 2)};
    auto pick = Held(cands, /*stickyEntry*/ 20, /*orderKey*/ 1);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 20u);
}

TEST(DcBossOrderingTest, CommitHeldEvenWhenLowerIndexSurvivorExists)
{
    // A lower-index boss (10) is still uncleared, but we committed to 20 — hold
    // it. (Party started mid-list; do not backtrack.)
    std::vector<DungeonBossInfo> cands{B(10, 0), B(20, 1), B(30, 2)};
    auto pick = Held(cands, 20, 1);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 20u);
}

// --- advance-forward (the mid-list backtrack regression) ------------------

TEST(DcBossOrderingTest, AdvanceForwardAfterStickyKilledPicksNextHigher)
{
    // Committed to 20 (index 1); it was killed and dropped from cands. Advance
    // to the next index AFTER it (30/idx2), never back to 10/idx0.
    std::vector<DungeonBossInfo> cands{B(10, 0), B(30, 2)};
    auto pick = Held(cands, /*stickyEntry*/ 20, /*orderKey*/ 1);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 30u) << "must advance forward, not backtrack to boss #1";
}

TEST(DcBossOrderingTest, WrapAroundWhenNothingAheadMopsUpLowerIndex)
{
    // Committed to the last boss (30/idx2), killed. Nothing ahead of index 2, so
    // wrap to mop up a lower-index boss left behind (10/idx0).
    std::vector<DungeonBossInfo> cands{B(10, 0)};
    auto pick = Held(cands, /*stickyEntry*/ 30, /*orderKey*/ 2);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 10u);
}

// --- same-index siblings (Sunken Temple forcefields) ----------------------

TEST(DcBossOrderingTest, SameIndexSiblingFinishedBeforeAdvancing)
{
    // Two siblings share index 0 (a gate expressed as two anchors). Committed to
    // 10; it dropped. Finish the remaining index-0 sibling (11) before advancing
    // to the higher-index boss (20/idx1).
    std::vector<DungeonBossInfo> cands{B(11, 0), B(20, 1)};
    auto pick = Held(cands, /*stickyEntry*/ 10, /*orderKey*/ 0);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 11u) << "same-index sibling must be cleared before advancing";
}

TEST(DcBossOrderingTest, AdvancesPastIndexOnceSiblingsExhausted)
{
    // Same as above but the index-0 sibling is already gone: advance to idx1.
    std::vector<DungeonBossInfo> cands{B(20, 1), B(30, 2)};
    auto pick = Held(cands, /*stickyEntry*/ 10, /*orderKey*/ 0);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 20u);
}

// --- orderOverride keys ordering (Stratholme Barthilas-before-ziggurats) ---

TEST(DcBossOrderingTest, AdvanceUsesOrderKeyNotRawEncounterIndex)
{
    // Barthilas carries DBC bit 10 but an orderOverride of 8 so it clears BEFORE
    // the ziggurats. We just left orderKey 7. `cands` is in ORDER-KEY order, and
    // the advance must key on BossOrderKey (8 -> Barthilas), not the raw
    // encounterIndex (which would rank the ziggurat's 9 below Barthilas's 10).
    std::vector<DungeonBossInfo> cands{
        B(/*entry*/ 100, /*encIdx*/ 10, /*order*/ 8),   // Barthilas: order key 8
        B(/*entry*/ 200, /*encIdx*/ 9,  /*order*/ 9)};  // ziggurat:  order key 9
    auto pick = Held(cands, /*stickyEntry*/ 50, /*orderKey*/ 7);
    ASSERT_TRUE(pick.has_value());
    EXPECT_EQ(pick->entry, 100u) << "advance must key on BossOrderKey, not encounterIndex";
}

// --- progress floor: a fresh pick starts past what the party has done ------

namespace
{
    DungeonBossInfo O(uint32 entry, uint32 orderKey)
    {
        DungeonBossInfo o = B(entry, orderKey);
        o.kind = DungeonAnchorKind::Objective;
        o.passedWithBoss = true;
        return o;
    }

    std::optional<uint32> Floor(std::vector<DungeonBossInfo> const& bosses, std::unordered_set<uint32> const& done)
    {
        return DcBossOrdering::ProgressFloor(bosses,
            [&done](DungeonBossInfo const& info) { return done.count(info.entry) != 0; });
    }

    std::optional<DungeonBossInfo> FreshPast(std::vector<DungeonBossInfo> const& cands, uint32 floor)
    {
        return DcBossOrdering::PickTarget(cands, 0, 0, false, floor);
    }
}

TEST(DcBossOrderingTest, FloorIsTheFurthestBossWithNothingStandingBefore)
{
    std::vector<DungeonBossInfo> bosses{B(10, 0), O(1, 1), B(20, 1), B(30, 2)};
    EXPECT_EQ(Floor(bosses, {}), std::nullopt);
    EXPECT_EQ(Floor(bosses, {10}), std::optional<uint32>(0));
    EXPECT_EQ(Floor(bosses, {10, 20}), std::optional<uint32>(1));
}

TEST(DcBossOrderingTest, ALaterBossKilledOutOfOrderSetsNoFloor)
{
    std::vector<DungeonBossInfo> bosses{B(10, 0), B(20, 1), B(30, 2)};
    EXPECT_EQ(Floor(bosses, {30}), std::nullopt);
    EXPECT_EQ(Floor(bosses, {10, 30}), std::optional<uint32>(0));
}

TEST(DcBossOrderingTest, AStandingBossSharingAKeyHoldsTheFloorBelowIt)
{
    std::vector<DungeonBossInfo> bosses{B(10, 0), B(20, 1), B(21, 1)};
    EXPECT_EQ(Floor(bosses, {10, 20}), std::optional<uint32>(0));
}

TEST(DcBossOrderingTest, ABossSkippedByDesignDoesNotHoldTheFloor)
{
    std::vector<DungeonBossInfo> bosses{B(10, 0), B(20, 1)};
    bosses[0].skipByDesign = true;
    EXPECT_EQ(Floor(bosses, {20}), std::optional<uint32>(1));
}

TEST(DcBossOrderingTest, FreshPickSkipsObjectivesBehindTheFloor)
{
    std::vector<DungeonBossInfo> cands{O(1, 0), O(2, 0), O(3, 1)};
    EXPECT_EQ(FreshPast(cands, 0)->entry, 3u);
}

TEST(DcBossOrderingTest, AnObjectiveThatDidNotOptInIsNeverPassed)
{
    std::vector<DungeonBossInfo> cands{O(1, 0), O(2, 1)};
    cands[0].passedWithBoss = false;
    EXPECT_EQ(FreshPast(cands, 1)->entry, 1u);
}

TEST(DcBossOrderingTest, TheFloorNeverSkipsABoss)
{
    std::vector<DungeonBossInfo> cands{O(1, 0), B(20, 0), O(3, 1)};
    EXPECT_EQ(FreshPast(cands, 0)->entry, 20u);
}

TEST(DcBossOrderingTest, AnObjectiveOnTheWayOnIsStillFirst)
{
    // It opens the way to the next boss, so it sorts after the one that is dead.
    std::vector<DungeonBossInfo> cands{O(1, 1), B(20, 2)};
    EXPECT_EQ(FreshPast(cands, 0)->entry, 1u);
}

TEST(DcBossOrderingTest, AnObjectiveIsNotPassedWhileItsDoorIsShut)
{
    constexpr uint32 DOOR = 500;
    std::vector<DungeonBossInfo> cands{O(1, 0), O(2, 0), O(3, 1)};
    cands[0].passedDoorEntry = DOOR;

    DcBossOrdering::HoldAtShutDoors(cands, [](uint32) { return false; });
    EXPECT_EQ(FreshPast(cands, 0)->entry, 3u);

    DcBossOrdering::HoldAtShutDoors(cands, [](uint32 entry) { return entry == DOOR; });
    EXPECT_EQ(FreshPast(cands, 0)->entry, 1u);
}

TEST(DcBossOrderingTest, OnlyPassedObjectivesLeftAreStillWalked)
{
    std::vector<DungeonBossInfo> cands{O(1, 0), O(2, 1)};
    EXPECT_EQ(FreshPast(cands, 1)->entry, 1u);
}

TEST(DcBossOrderingTest, ACommitIgnoresTheFloor)
{
    std::vector<DungeonBossInfo> cands{O(1, 0), O(2, 1)};
    EXPECT_EQ(DcBossOrdering::PickTarget(cands, 1, 0, true, 1u)->entry, 1u);
}
