/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option) any later version.
 */

#ifndef DUNGEON_CLEAR_ZUL_FARRAK_RAMP_H
#define DUNGEON_CLEAR_ZUL_FARRAK_RAMP_H

#include <cmath>

class Action;
class Player;
class PlayerbotAI;

namespace DcZulFarrakRamp
{
    inline constexpr unsigned MapId = 209;
    inline constexpr unsigned EventId = 1;
    // DATA_PYRAMID / PYRAMID_PRE_WAVE_3 in zulfarrak.h. Both bosses are
    // spawned before Bly's crew is sent downstairs at PYRAMID_WAVE_3.
    inline constexpr unsigned PyramidDataId = 0;
    inline constexpr unsigned ReleasePhase = 6;
    inline constexpr float BoundaryY = 1240.0f;

    constexpr bool IsHoldingPhase(unsigned phase)
    {
        return phase > 0 && phase < ReleasePhase;
    }

    // A bot displaced below the line can still head back uphill.
    constexpr bool IsDownhillChase(float startY, float destinationY)
    {
        return destinationY < BoundaryY && destinationY < startY;
    }

    struct Point { float x, y, z; };

    // Straight-line estimate of ReachCombatTo: stock stops by the action's
    // range plus both combat reaches, and halves longer approaches. The
    // actual spline can differ due to the navmesh or a moving target.
    inline Point ReachStepEnd(Point start, Point target, float standoff)
    {
        float const dx = target.x - start.x;
        float const dy = target.y - start.y;
        float const dz = target.z - start.z;
        float const distance = std::sqrt(dx * dx + dy * dy + dz * dz);
        float const remaining = distance - standoff;
        if (remaining <= 0.0f)
            return start;
        float const fraction = (remaining >= 6.0f ? remaining / 2.0f : remaining) / distance;
        return {start.x + dx * fraction, start.y + dy * fraction, start.z + dz * fraction};
    }

    bool VetoChase(Player* bot, PlayerbotAI* botAI, Action* action);
    void BrakeDownhillMovement(Player* bot);
}

#endif
