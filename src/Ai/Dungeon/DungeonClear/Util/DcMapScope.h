/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCMAPSCOPE_H
#define _PLAYERBOT_DCMAPSCOPE_H

#include <cstdint>

namespace DcMapScope
{
    inline constexpr std::uint64_t InstanceKey(std::uint32_t map, std::uint32_t instance)
    {
        return (static_cast<std::uint64_t>(map) << 32) | instance;
    }

    // Check the Map object before reading player state. Copies of a dungeon
    // share a map ID but may be simultaneously updated by separate workers.
    template <class Map, class Player>
    bool Contains(Map const* map, Player const* player)
    {
        return map && player && player->FindMap() == map &&
               player->IsInWorld() && !player->IsBeingTeleported();
    }
}

#endif
