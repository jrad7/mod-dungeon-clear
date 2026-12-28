/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _DC_PATROL_GATE_H
#define _DC_PATROL_GATE_H

#include <algorithm>
#include <cmath>
#include <cstdint>

// The wait for a patrolling boss, apart from the world reads that feed it, so it can
// be unit tested. ScriptedPullRegistry::GateHolds builds the inputs.
//
// A scripted stage's pack stands where a boss's waypoint path turns back. Pulling it while he can still
// walk into it joins the fights, so the stage waits until he is walking away.

// The reference point is where his path comes nearest the pack; `clearance` is how far
// from it he has to be before the pack is safe to pull.
struct DcPatrolGate
{
    float refX, refY, refZ, clearance;
    // Standing still or walking towards the reference point holds the gate even beyond
    // the clearance: he turns round and comes back.
    bool walkAway;
    // Only waypoints [legFrom, legTo) of his path open the gate, and only walking; legTo 0 = no leg.
    std::uint32_t legFrom = 0, legTo = 0;
};

struct DcPatrolBoss
{
    bool alive, inCombat, moving;
    float x, y, orientation;
    // The last one he reached on his path, 0 while he is off it.
    std::uint32_t waypoint = 0;
};

// True while the boss can reach the pack: the stage neither tags nor approaches nor engages it.
inline bool DcPatrolGateHolds(DcPatrolGate const& g, DcPatrolBoss const& b)
{
    if (!b.alive)
        return false;
    if (b.inCombat)
        return true;
    float const dx = b.x - g.refX, dy = b.y - g.refY;
    if (std::hypot(dx, dy) < g.clearance)
        return true;
    if (g.legTo && (!b.moving || b.waypoint < g.legFrom || b.waypoint >= g.legTo))
        return true;
    return g.walkAway && (!b.moving || std::cos(b.orientation) * dx + std::sin(b.orientation) * dy <= 0.0f);
}

// `elapsedMs` with the time the gate held taken out, for every timer that ends in a tag
// or a walk-in: waiting for the boss must not run them down.
inline std::uint32_t DcPatrolGateElapsed(std::uint32_t elapsedMs, std::uint32_t heldMs)
{
    return heldMs >= elapsedMs ? 0u : elapsedMs - heldMs;
}

// What the tank does on the tag leg of a gated stage. It walks to the hold point (the stand
// spot when the row names none) and waits there, so it is in position when the gate opens.
// Distances are to the hold point.
enum class DcGateLeg
{
    WalkToHold,  // the gate holds and the tank is not at the hold point yet
    WaitAtHold,  // at the hold point: cast nothing, move nowhere
    BackToHold,  // nearer the pack than the hold point, untagged: go back to it
    Proceed       // gate open or pack tagged: the leg runs as for any stage
};

inline DcGateLeg DcPatrolGateLeg(bool gateHolds, float distToHold, bool nearerThanHold, bool tagged,
                                 float arriveRadius)
{
    if (!gateHolds || tagged)
        return DcGateLeg::Proceed;
    if (distToHold <= arriveRadius)
        return DcGateLeg::WaitAtHold;
    return nearerThanHold ? DcGateLeg::BackToHold : DcGateLeg::WalkToHold;
}

// The stranded-recovery clock counts time with no progress. While a gated stage keeps the driver
// at its hold point on purpose, the followers at the camp are not stranded, so that time is not
// counted: the no-progress stamp moves forward by the time since the last look. A first look
// (0) shifts nothing, and a gap in the looks is capped so it cannot hide a real strand.
inline std::uint32_t DcPatrolGateStrandShift(std::uint32_t lastLookMs, std::uint32_t nowMs, std::uint32_t capMs)
{
    if (!lastLookMs || nowMs <= lastLookMs)
        return 0u;
    return std::min(nowMs - lastLookMs, capMs);
}

// The stamp after the shift, never later than now.
inline std::uint32_t DcPatrolGateStrandStamp(std::uint32_t stampMs, std::uint32_t shiftMs, std::uint32_t nowMs)
{
    return std::min(stampMs + shiftMs, nowMs);
}

// Whether stranded-recovery treats the driver's absence from the camp as a gated wait: a latched
// gated stage in Forming or on the tag leg, the gate holding at this very look, and the pull's
// target not yet tagged. Forming records no hold, so it never counts.
inline bool DcPatrolGateStrandWait(bool gatedLegLatched, bool holdingNow, bool targetTagged)
{
    return gatedLegLatched && holdingNow && !targetTagged;
}

// Whether a holding gate binds the tank. Only a fight that has begun on the pack frees it;
// a combat flag from a stray or the tail of the last pack does not, or that tank could tag
// while the boss can still reach the pack.
inline bool DcPatrolGateBinds(bool gateHolds, bool packEngaged)
{
    return gateHolds && !packEngaged;
}

#endif
