/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef DC_PATROL_INTERCEPT_H
#define DC_PATROL_INTERCEPT_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

class AiObjectContext;
class Player;
class Unit;
struct Position;

namespace DcPatrolIntercept
{
    constexpr int FightLookaheadMs = 20000;
    constexpr std::uint32_t WaitLimitMs = 7000;

    // A flight-independent ground location; callers impose reach, Z and LOS.
    struct Point
    {
        float x, y, z;
    };

    inline float DistanceSquared(Point a, Point b)
    {
        float const x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
        return x * x + y * y + z * z;
    }

    // Intersect the timed segment with a sphere clipped to the core's aggro Z
    // band. Return an interval: LOS may first open after geometric entry.
    struct Interval { float first, last; };
    inline std::optional<Interval> ReachInterval(Point from, Point to, Point center, float radius, float zReach)
    {
        float const x = from.x - center.x, y = from.y - center.y, z = from.z - center.z;
        float const dx = to.x - from.x, dy = to.y - from.y, dz = to.z - from.z;
        float lo = 0.0f, hi = 1.0f;
        if (dz != 0.0f)
        {
            float z0 = (-zReach - z) / dz, z1 = (zReach - z) / dz;
            if (z0 > z1)
                std::swap(z0, z1);
            lo = std::max(lo, z0);
            hi = std::min(hi, z1);
        }
        else if (std::abs(z) > zReach)
            return std::nullopt;
        float const a = dx * dx + dy * dy + dz * dz;
        float const c = x * x + y * y + z * z - radius * radius;
        if (a > 0.0f)
        {
            float const b = x * dx + y * dy + z * dz;
            float const discriminant = b * b - a * c;
            if (discriminant < 0.0f)
                return std::nullopt;
            float const root = std::sqrt(discriminant);
            lo = std::max(lo, (-b - root) / a);
            hi = std::min(hi, (-b + root) / a);
        }
        else if (c > 0.0f)
            return std::nullopt;
        return lo <= hi ? std::optional<Interval>{{lo, hi}} : std::nullopt;
    }

    // Start with the live spline cursor, not the last passed waypoint. Keep
    // linear segments whole and subdivide curves. The real durations survive
    // cyclic wrap and clipping to the fight horizon.
    template<class Duration, class Sample, class Consume>
    int WalkSpline(Point from, int first, int last, int segment, int offset, bool cyclic,
                   int lookahead, int stepMs, Duration duration, Sample sample, Consume consume)
    {
        int elapsed = 0;
        for (int remaining = 32; remaining > 0 && segment < last && elapsed < lookahead; --remaining)
        {
            int const end = duration(segment);
            int const until = std::min(end, offset + lookahead - elapsed);
            while (offset < until)
            {
                int const step = std::min(until - offset, stepMs);
                offset += step;
                Point const to = sample(segment, static_cast<float>(offset) / end);
                if (!consume(from, to, elapsed, step))
                    return elapsed + step;
                elapsed += step;
                from = to;
            }
            offset = 0;
            if (++segment == last && cyclic)
                segment = first;
        }
        return elapsed;
    }

    enum class ProbeScope { SafetyOnly, InterceptAndSafety };

    inline ProbeScope Scope(bool moving, bool waypoint, bool partOfPack, bool trackedPatrol)
    {
        if (waypoint && !partOfPack && (moving || trackedPatrol))
            return ProbeScope::InterceptAndSafety;
        return ProbeScope::SafetyOnly;
    }

    struct Stand
    {
        Point at;
        float reach;
        float zReach;
    };

    inline bool ThreatensStand(Point from, Point to, Stand stand, int startMs, int durationMs, int remainingMs)
    {
        if (startMs > remainingMs || stand.reach <= 0.f)
            return false;
        auto const interval = ReachInterval(from, to, stand.at, stand.reach, stand.zReach);
        return interval && startMs + std::ceil(interval->first * durationMs) <= remainingMs;
    }

    // One lease per target or stand until actual combat. Keep prior keys across
    // releases: alternating targets or revisiting a stand cannot buy more time.
    struct State
    {
        [[nodiscard]] bool Holding() const { return since.has_value(); }
        [[nodiscard]] bool StartedAt(std::uint32_t started) const { return since == started; }
        [[nodiscard]] std::uint64_t TrackedPatrol() const { return trackedPatrol; }
        [[nodiscard]] bool SpentAt(std::uint64_t target, Point here) const
        {
            return std::ranges::any_of(spent, [&](PullKey const& key)
            {
                return key.target == target || DistanceSquared(here, key.stand) < StandRadiusSquared;
            });
        }

        void EndForCombat()
        {
            Release();
            spent.clear();
        }

        std::optional<std::uint32_t> Expire(std::uint32_t now)
        {
            if (!since || now - *since < WaitLimitMs)
                return std::nullopt;
            std::uint32_t const heldFor = now - *since;
            Release();
            return heldFor;
        }

        // A zero patrol means the path cleared or standing here is unsafe.
        bool Update(std::uint32_t now, std::uint64_t target, Point here, std::uint64_t patrol)
        {
            if (!patrol)
            {
                Release();
                return false;
            }
            if (!Holding())
            {
                if (SpentAt(target, here))
                    return false;
                origin = here;
                since = now;
            }
            Charge(target);
            trackedPatrol = patrol;
            return true;
        }

        [[nodiscard]] std::uint32_t Remaining(std::uint32_t now) const
        {
            return since ? WaitLimitMs - std::min(WaitLimitMs, now - *since) : WaitLimitMs;
        }

        [[nodiscard]] std::uint32_t HeldFor(std::uint32_t now) const { return since ? now - *since : 0; }

    private:
        struct PullKey { std::uint64_t target; Point stand; };
        static constexpr float StandRadiusSquared = 12.0f * 12.0f;

        void Charge(std::uint64_t target)
        {
            if (spent.empty() || (spent.back().target != target &&
                std::ranges::none_of(spent, [&](PullKey const& key) { return key.target == target; })))
                spent.push_back({target, origin});
        }

        void Release()
        {
            since.reset();
            trackedPatrol = 0;
        }

        std::vector<PullKey> spent;
        std::optional<std::uint32_t> since;
        std::uint64_t trackedPatrol = 0;
        Point origin{};
    };

    bool TryHold(Player* bot, AiObjectContext* context, Unit* pending, Position const* camp = nullptr);
    void OnEnterCombat(Player* member);
}

#endif
