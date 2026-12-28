/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _DC_TEST_BLACKWING_LAIR_FIREMAW_PATH_H
#define _DC_TEST_BLACKWING_LAIR_FIREMAW_PATH_H

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "Ai/Dungeon/DungeonClear/Data/ScriptedPullRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPatrolGate.h"

// Firemaw's patrol and the rows in his room, shared by the tests of the pulls and of the hold.
namespace FiremawTest
{
    uint32 constexpr BWL = 469;
    uint32 constexpr FIREMAW = 11983;
    float constexpr FIREMAW_WALK = 5.0f;

    struct Xy
    {
        float x, y;
    };

    inline float Dist(Xy a, Xy b) { return std::hypot(a.x - b.x, a.y - b.y); }

    // waypoint_data 845720, one lap.
    std::array<Xy, 11> constexpr PATH = {{{-7534.64f, -1036.18f}, {-7494.43f, -1007.40f}, {-7466.28f, -987.26f},
                                          {-7506.56f, -923.10f}, {-7459.02f, -889.93f}, {-7442.65f, -911.73f},
                                          {-7459.02f, -889.93f}, {-7506.56f, -923.10f}, {-7466.28f, -987.26f},
                                          {-7494.43f, -1007.40f}, {-7534.64f, -1036.18f}}};

    inline float LapYards()
    {
        float yards = 0.0f;
        for (size_t i = 0; i + 1 < PATH.size(); ++i)
            yards += Dist(PATH[i], PATH[i + 1]);
        return yards;
    }

    inline DcPatrolBoss FiremawAt(float seconds)
    {
        float left = std::fmod(seconds * FIREMAW_WALK, LapYards());
        size_t i = 0;
        for (; i + 2 < PATH.size() && left > Dist(PATH[i], PATH[i + 1]); ++i)
            left -= Dist(PATH[i], PATH[i + 1]);
        float const f = std::min(left / Dist(PATH[i], PATH[i + 1]), 1.0f);
        float const dx = PATH[i + 1].x - PATH[i].x, dy = PATH[i + 1].y - PATH[i].y;
        return {true, false, true, PATH[i].x + f * dx, PATH[i].y + f * dy, std::atan2(dy, dx)};
    }

    inline std::vector<ScriptedPullStage const*> FiremawRows()
    {
        std::vector<ScriptedPullStage const*> out;
        for (ScriptedPullStage const* s : ScriptedPullRegistry::Rows(BWL))
            if (s->bossEntry == FIREMAW)
                out.push_back(s);
        return out;
    }

    inline Xy Camp(ScriptedPullStage const& s) { return {s.campX, s.campY}; }
}

#endif
