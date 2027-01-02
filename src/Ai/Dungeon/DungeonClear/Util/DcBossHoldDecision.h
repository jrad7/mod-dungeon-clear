/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _DC_BOSS_HOLD_DECISION_H
#define _DC_BOSS_HOLD_DECISION_H

#include <cmath>
#include <cstdint>

// The hold before a patrolling boss. Once the pull rows that lead to him are cleared, the tank goes
// to the hold point, musters the raid and, if a player is watching, pauses the run. It then stays
// there until he walks up to the meet point, so it does not chase him into the packs along his path.
// While rows are left, the tank goes there before a new pull: after a death it stands on his path.
// The dead come first: no muster, pause or pull while somebody is waiting to be raised.
struct DcBossHoldPlace
{
    std::uint32_t mapId, bossEntry;
    float holdX, holdY, holdZ;
    float meetX, meetY, meetRange;
};

// Blackwing Lair, Firemaw: hold behind the wall by the door, meet him at his turn point.
inline constexpr DcBossHoldPlace DC_BOSS_HOLDS[] = {
    {469, 11983, -7570.0f, -1063.0f, 449.16f, -7534.64f, -1036.18f, 30.0f},
};

inline constexpr float DC_BOSS_HOLD_ARRIVE = 3.0f;
// With packs left this close will do, so that a tank a few yards off its camp still pulls.
inline constexpr float DC_BOSS_HOLD_BY = 10.0f;
// Only the room itself: from further off a pack can read as dead because no path reaches it.
inline constexpr float DC_BOSS_HOLD_REACH = 100.0f;
inline constexpr float DC_BOSS_HOLD_ZBAND = 15.0f;
// Closer to the meet point than this he turns and leaves before the tank is there.
inline constexpr float DC_BOSS_HOLD_MEET_MIN = 15.0f;
// Walking this long without getting this far is stuck; a re-issued move can be refused for 5 s.
inline constexpr std::uint32_t DC_BOSS_HOLD_STUCK_MS = 10000;
inline constexpr float DC_BOSS_HOLD_STUCK_STEP = 2.0f;
// Not walked for this long (a fight, a stop): the next walk is measured afresh.
inline constexpr std::uint32_t DC_BOSS_HOLD_WALK_GAP_MS = 3000;

inline DcBossHoldPlace const* DcFindBossHold(std::uint32_t mapId, std::uint32_t bossEntry)
{
    for (DcBossHoldPlace const& h : DC_BOSS_HOLDS)
        if (h.mapId == mapId && h.bossEntry == bossEntry)
            return &h;
    return nullptr;
}

enum class DcBossHoldStep
{
    None,            // the run goes on as usual
    WalkToHold,      // go to the hold point
    Arrived,         // there with packs left: take back a stall from the walk
    MusterAndPause,  // there: muster, then pause the run for the player
    Muster,          // there with no player to resume: muster and go on
    WaitForBoss,     // stand until he comes
    Release,         // he is coming: engage him
    Retract          // he walked away again: back to the hold
};

struct DcBossHoldState
{
    bool packsLeft = false, fighting = false, bossInCombat = false, paused = false;
    bool attended = false;  // a player can answer a pause
    bool mustered = false, released = false;
    bool rezPending = false;  // somebody is dead and will be raised
    bool raising = false;     // this bot is the one to raise them
    bool nearHold = false, byHold = false, atHold = false;
    bool walkStalled = false;  // the walk has said it is stuck and not taken it back
    float bossX = 0.0f, bossY = 0.0f, bossOrientation = 0.0f;
};

inline bool DcBossHoldIsNear(DcBossHoldPlace const& h, float x, float y, float z)
{
    return std::fabs(z - h.holdZ) <= DC_BOSS_HOLD_ZBAND && std::hypot(x - h.holdX, y - h.holdY) <= DC_BOSS_HOLD_REACH;
}

inline bool DcBossWalksAway(DcBossHoldPlace const& h, float x, float y, float orientation)
{
    return std::cos(orientation) * (x - h.meetX) + std::sin(orientation) * (y - h.meetY) >= 0.0f;
}

// Walking towards the meet point, with enough of the way left for the tank to reach him.
inline bool DcBossIsComing(DcBossHoldPlace const& h, float x, float y, float orientation)
{
    float const left = std::hypot(x - h.meetX, y - h.meetY);
    return left >= DC_BOSS_HOLD_MEET_MIN && left <= h.meetRange && !DcBossWalksAway(h, x, y, orientation);
}

inline DcBossHoldStep DcBossHoldDecide(DcBossHoldPlace const& h, DcBossHoldState const& s)
{
    if (!s.nearHold || s.paused || s.fighting || s.bossInCombat || s.raising)
        return DcBossHoldStep::None;
    if (s.packsLeft)
    {
        if (!s.byHold)
            return DcBossHoldStep::WalkToHold;
        return s.walkStalled ? DcBossHoldStep::Arrived : DcBossHoldStep::None;
    }
    if (s.released)
        return std::hypot(s.bossX - h.meetX, s.bossY - h.meetY) > h.meetRange &&
                       DcBossWalksAway(h, s.bossX, s.bossY, s.bossOrientation)
                   ? DcBossHoldStep::Retract
                   : DcBossHoldStep::None;
    if (!s.atHold)
        return DcBossHoldStep::WalkToHold;
    if (s.rezPending)
        return DcBossHoldStep::WaitForBoss;  // a pause would hold their recovery too
    if (!s.mustered)
        return s.attended ? DcBossHoldStep::MusterAndPause : DcBossHoldStep::Muster;
    return DcBossIsComing(h, s.bossX, s.bossY, s.bossOrientation) ? DcBossHoldStep::Release
                                                                   : DcBossHoldStep::WaitForBoss;
}

// Where the walk to the hold last got anywhere.
struct DcBossHoldWalk
{
    bool started = false;
    float x = 0.0f, y = 0.0f;
    std::uint32_t sinceMs = 0, seenMs = 0;
    bool stalled = false;
};

enum class DcBossHoldWalkState
{
    Moving,   // got further since the last mark
    Waiting,  // too early to tell
    Stuck     // standing: say so
};

// Judged by the ground covered: a move the core accepts can still end short on a partial path.
inline DcBossHoldWalkState DcBossHoldWalkTick(DcBossHoldWalk& walk, float x, float y, std::uint32_t nowMs)
{
    bool const resumed = walk.started && nowMs - walk.seenMs <= DC_BOSS_HOLD_WALK_GAP_MS;
    bool const moved = resumed && std::hypot(x - walk.x, y - walk.y) >= DC_BOSS_HOLD_STUCK_STEP;
    walk.seenMs = nowMs;
    if (!resumed || moved)
    {
        walk = {true, x, y, nowMs, nowMs, walk.stalled && !moved};
        return moved ? DcBossHoldWalkState::Moving : DcBossHoldWalkState::Waiting;
    }
    return nowMs - walk.sinceMs >= DC_BOSS_HOLD_STUCK_MS ? DcBossHoldWalkState::Stuck : DcBossHoldWalkState::Waiting;
}

#endif
