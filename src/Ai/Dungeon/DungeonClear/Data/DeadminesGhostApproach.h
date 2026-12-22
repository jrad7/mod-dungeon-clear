/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef DC_DEADMINES_GHOST_APPROACH_H
#define DC_DEADMINES_GHOST_APPROACH_H

#include <array>
#include <cstdint>

#include "Position.h"

namespace DcDeadminesGhostApproach
{
    constexpr bool Applies(std::uint32_t trigger, std::uint32_t sourceMap, std::uint32_t instanceMap)
    {
        return trigger == 78 && sourceMap == 0 && instanceMap == 36;
    }

    // From the Westfall graveyard, around Moonbrook and down the mine tunnel.
    // The surface above trigger 78 has no navmesh link into the trigger. The
    // last waypoint is inside the trigger; each leg is still checked at runtime.
    inline std::array<Position, 6> const Waypoints{{
        {-10858.67f, 1429.33f, 44.47f},
        {-11059.73f, 1530.13f, 43.40f},
        {-11105.60f, 1489.87f, 44.73f},
        {-11142.93f, 1545.60f, 20.73f},
        {-11227.20f, 1629.87f, 34.30f},
        {-11208.53f, 1681.33f, 23.90f},
    }};
}

#endif
