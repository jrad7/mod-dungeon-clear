/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCWINGCONTINUEDECISION_H
#define _PLAYERBOT_DCWINGCONTINUEDECISION_H

#include <cstddef>
#include <cstdint>
#include <vector>

// Pure decision kernel: when a run finishes its wing of an Explicit-select map,
// which wing does it go on into? Blackrock Depths is one dungeon the player
// thinks of as a single clear, but DC splits it at the Shadowforge Lock; a bare
// `dc on` would otherwise end after Bael'Gar. DcRunWing::NextWing gathers the
// facts from the game and calls this; nothing here touches a Player or a map, so
// no game headers are needed.
namespace DcWingContinue
{
    inline constexpr std::size_t kNone = static_cast<std::size_t>(-1);

    struct Inputs
    {
        // DungeonWingLayout::continueToNextWing.
        bool layoutContinues{false};
        // The wing was latched from a bare `dc on` (DcRunWing::Source::Fallback),
        // not named by `dc on <wing>`, `dc wing` or the dungeon finder.
        bool fallbackLatch{false};
        // A dungeon finder group: its run ends with the wing it started in.
        bool lfgGroup{false};
        // Index in the layout's wing order of the wing the run is in.
        std::size_t current{0};
        // The current wing's terminal boss is down (or skipped).
        bool currentTerminalDone{false};
        // Instance completed-encounter mask.
        std::uint32_t completedMask{0};
        // DungeonWing::encounterMask of every wing, in layout order.
        std::vector<std::uint32_t> wingMasks;
        // Per wing, in layout order: its terminal boss is down. A missing entry
        // reads as not down.
        std::vector<bool> wingTerminalDone;
    };

    // Index of the first later unfinished wing, or kNone when the run ends as it
    // always has. A wing is finished when its terminal boss is down, as a run in
    // it would end there, or when every boss of its mask is done. A wing with no
    // authored mask (0) can not be shown unfinished, so it never continues a run.
    inline std::size_t NextWing(Inputs const& in)
    {
        if (!in.layoutContinues || !in.fallbackLatch || in.lfgGroup || !in.currentTerminalDone)
            return kNone;
        for (std::size_t i = in.current + 1; i < in.wingMasks.size(); ++i)
        {
            std::uint32_t const mask = in.wingMasks[i];
            bool const terminalDone = i < in.wingTerminalDone.size() && in.wingTerminalDone[i];
            if (mask != 0 && (in.completedMask & mask) != mask && !terminalDone)
                return i;
        }
        return kNone;
    }

    // Whether a new bare `dc on` stays in the wing latched for this instance. The
    // run clears its skips on every `dc on`, so without this a party that skipped
    // Bael'Gar and wiped in the Upper City would be sent back to him. A finished
    // wing is let go, which leaves a skipped boss reachable after the last one.
    inline bool KeepsWing(bool layoutContinues, bool fallbackLatch, bool latchedTerminalDone)
    {
        return layoutContinues && fallbackLatch && !latchedTerminalDone;
    }
}

#endif  // _PLAYERBOT_DCWINGCONTINUEDECISION_H
