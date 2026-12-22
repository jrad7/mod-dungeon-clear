/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DC_ZUL_FARRAK_POOL_PULL_H
#define _PLAYERBOT_DC_ZUL_FARRAK_POOL_PULL_H

#include <optional>

#include "Define.h"
#include "G3D/Vector3.h"

namespace DcZulFarrakPoolPull
{
    inline constexpr uint32 MapId = 209;
    inline constexpr uint32 BossEntry = 7795;
    inline constexpr int32 StageOrder = 0;
    inline constexpr float CheckpointX = 1758.5f;
    inline constexpr float CampX = 1736.41f;
    inline constexpr float CampY = 1147.26f;
    inline constexpr float CampZ = 8.99f;

    inline constexpr uint32 WaitMs = 7000;
    inline constexpr uint32 ParkMs = 10000;
    inline constexpr uint32 TagMs = 13000;
    inline constexpr uint32 OpeningMs = 27000;

    // Both clocks are bounded: a late tick must not start the next leg just
    // because the patrol cleared or the last follower arrived after its deadline.
    inline constexpr bool OpeningTimedOut(uint32 now, uint32 openingSince, uint32 legSince, uint32 legBudget)
    {
        return now - openingSince >= OpeningMs || now - legSince >= legBudget;
    }

    inline bool IsApproach(uint32 mapId, uint32 bossEntry)
    {
        return mapId == MapId && bossEntry == BossEntry;
    }

    // This box is the dry approach lane, not the pond or the opposite bank.
    inline bool InCheckpoint(float x, float y, float z)
    {
        return x >= 1717.0f && x <= CheckpointX + 1.5f &&
               y >= 1134.0f && y <= 1166.0f && z >= 7.0f && z <= 17.0f;
    }

    // The route can cross the whole checkpoint in one movement window. Stop
    // only the westbound approach, not a return leg or a segment on another floor.
    inline std::optional<G3D::Vector3> CheckpointCrossing(G3D::Vector3 const& from, G3D::Vector3 const& to)
    {
        if (from.x <= CheckpointX || to.x > CheckpointX)
            return std::nullopt;
        float const along = (CheckpointX - from.x) / (to.x - from.x);
        G3D::Vector3 point = from + (to - from) * along;
        point.x = CheckpointX;
        return InCheckpoint(point.x, point.y, point.z) ? std::optional{point} : std::nullopt;
    }
}

#endif
