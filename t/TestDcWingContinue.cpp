/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include <cstdint>

#include "Ai/Dungeon/DungeonClear/Util/DcWingContinueDecision.h"

// The wing-continue rule: a finished wing of a continuing layout hands a bare
// `dc on` run to the next unfinished wing. Pure — no world, no bots. The masks
// are Blackrock Depths': Detention Block bits 0-8, Upper City bits 9-18.

namespace
{
    constexpr std::uint32_t DB_MASK = 0x001FFu;
    constexpr std::uint32_t UC_MASK = 0x7FE00u;

    // Detention Block finished, Upper City untouched: the case the rule exists for.
    DcWingContinue::Inputs DbDone()
    {
        DcWingContinue::Inputs in;
        in.layoutContinues = true;
        in.fallbackLatch = true;
        in.current = 0;
        in.currentTerminalDone = true;
        in.completedMask = DB_MASK;
        in.wingMasks = {DB_MASK, UC_MASK};
        return in;
    }
}

TEST(DcWingContinueTest, FinishedWingContinuesIntoTheNextUnfinishedWing)
{
    EXPECT_EQ(DcWingContinue::NextWing(DbDone()), 1u);
}

TEST(DcWingContinueTest, ContinuesWhenTheLaterWingIsPartlyDone)
{
    DcWingContinue::Inputs in = DbDone();
    in.completedMask |= (1u << 9) | (1u << 10);   // Angerforge, Argelmach
    EXPECT_EQ(DcWingContinue::NextWing(in), 1u);
}

TEST(DcWingContinueTest, NamedOrQueuedWingNeverContinues)
{
    // `dc on brd-db`, `dc wing` and the queue fill's AutoClear latch a
    // non-Fallback source; the run ends with that wing.
    DcWingContinue::Inputs in = DbDone();
    in.fallbackLatch = false;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, DungeonFinderGroupNeverContinues)
{
    // A bare `dc on` in a dungeon finder group latches a Fallback too, but its
    // run ends with the wing it started in.
    DcWingContinue::Inputs in = DbDone();
    in.lfgGroup = true;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, LayoutWithoutTheFlagNeverContinues)
{
    // Blackrock Spire: LBRS done, UBRS untouched, the run still ends.
    DcWingContinue::Inputs in = DbDone();
    in.layoutContinues = false;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, LastWingDoneEndsTheRun)
{
    DcWingContinue::Inputs in = DbDone();
    in.current = 1;
    in.completedMask = DB_MASK | UC_MASK;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, LastWingNeverLoopsBackToAnUnfinishedEarlierWing)
{
    DcWingContinue::Inputs in = DbDone();
    in.current = 1;
    in.completedMask = UC_MASK;   // Upper City done, Detention Block not
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, UnfinishedTerminalBossKeepsTheWingRunning)
{
    DcWingContinue::Inputs in = DbDone();
    in.currentTerminalDone = false;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, FinishedLaterWingEndsTheRun)
{
    DcWingContinue::Inputs in = DbDone();
    in.completedMask = DB_MASK | UC_MASK;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, LaterWingWithItsTerminalBossDownIsFinished)
{
    // Emperor Thaurissan dead, other Upper City bosses alive: a run into the
    // Upper City would end at once, so the Detention Block run ends here.
    DcWingContinue::Inputs in = DbDone();
    in.wingTerminalDone = {true, true};
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, MissingTerminalStateReadsAsNotDone)
{
    DcWingContinue::Inputs in = DbDone();
    in.wingTerminalDone = {true};
    EXPECT_EQ(DcWingContinue::NextWing(in), 1u);
}

TEST(DcWingContinueTest, WingWithoutAuthoredMaskNeverContinues)
{
    DcWingContinue::Inputs in = DbDone();
    in.wingMasks = {DB_MASK, 0u};
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}

TEST(DcWingContinueTest, SkipsAFinishedWingForTheFirstUnfinishedOne)
{
    DcWingContinue::Inputs in = DbDone();
    in.wingMasks = {0x00Fu, 0x0F0u, 0xF00u};
    in.current = 0;
    in.completedMask = 0x0FFu;   // wings 0 and 1 done
    EXPECT_EQ(DcWingContinue::NextWing(in), 2u);
}

TEST(DcWingContinueTest, NewDcOnStaysInTheWingTheRunWentOnInto)
{
    // Bael'Gar skipped, then a wipe in the Upper City with the Emperor alive.
    EXPECT_TRUE(DcWingContinue::KeepsWing(/*layoutContinues*/ true, /*fallbackLatch*/ true,
                                          /*latchedTerminalDone*/ false));
}

TEST(DcWingContinueTest, NewDcOnLeavesAFinishedWing)
{
    // Emperor dead, Bael'Gar skipped and alive: the next run may go back to him.
    EXPECT_FALSE(DcWingContinue::KeepsWing(true, true, /*latchedTerminalDone*/ true));
}

TEST(DcWingContinueTest, NewDcOnRereadsTheWingWithoutTheFlagOrAFallbackLatch)
{
    EXPECT_FALSE(DcWingContinue::KeepsWing(/*layoutContinues*/ false, true, false));
    EXPECT_FALSE(DcWingContinue::KeepsWing(true, /*fallbackLatch*/ false, false));
}

TEST(DcWingContinueTest, CurrentIndexPastTheLayoutEndsTheRun)
{
    DcWingContinue::Inputs in = DbDone();
    in.current = 5;
    EXPECT_EQ(DcWingContinue::NextWing(in), DcWingContinue::kNone);
}
