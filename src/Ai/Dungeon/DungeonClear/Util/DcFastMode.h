/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCFASTMODE_H
#define _PLAYERBOT_DCFASTMODE_H

#include "Define.h"

#include <optional>

class Player;
struct DcRunState;

// Glue for `dc fast` around the preset in DcFastModeDecision.h: the per-run
// override store (keyed by the run's leader tank) and the record on DcRunState
// of what fast set. The pull setting is a context value and is applied by the
// chat action.
namespace DcFastMode
{
    bool IsOn(DcRunState const& run);

    // Sets the preset keys that make the run faster and that the player has not
    // overridden by hand, and records them with the pull setting to restore.
    // `leader` is the run owner.
    void Engage(Player* leader, DcRunState& run, uint32 previousPullSetting);

    // Resets the keys Engage set that still hold the preset value and clears the
    // record; no-op when fast is off.
    // Returns the pull setting to restore. Call before DcRunState::Reset(),
    // which would wipe the record and strand the overrides in the store.
    std::optional<uint32> Release(DcRunState& run);
}

#endif  // _PLAYERBOT_DCFASTMODE_H
