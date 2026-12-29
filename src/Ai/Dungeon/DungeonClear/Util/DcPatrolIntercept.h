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
class PlayerbotAI;
class Unit;
struct Position;

namespace DcPatrolIntercept
{
    // Predict through the start of a fight, but never spend that whole horizon waiting.
    constexpr int FightLookaheadMs = 20000;
    constexpr std::uint32_t WaitLimitMs = 7000;

    // A flight-independent ground location; callers impose reach, Z and LOS.
    struct Point
    {
        float x, y, z;
        bool operator==(Point const&) const = default;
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
        int lastWrap = -1;
        while (segment < last && elapsed < lookahead)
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
            {
                if (lastWrap == elapsed)
                    break; // An all-zero-duration cycle makes no time progress.
                lastWrap = elapsed;
                segment = first;
            }
        }
        return elapsed;
    }

    // Core's CreatureGroup::MemberEngagingTarget checks the initiator's
    // direction bit, not the flags of the other members it calls for help.
    inline bool CallsFormation(bool isLeader, bool memberAssistsLeader, bool leaderAssistsMember)
    {
        return isLeader ? memberAssistsLeader : leaderAssistsMember;
    }

    // Lower bound on 3D distance to the swept segment; reject before aggro/LOS work.
    inline bool MightReach(Point from, Point to, Point at, float reach)
    {
        auto gap = [](float a, float b, float p)
        {
            auto const [lo, hi] = std::minmax(a, b);
            return p - std::clamp(p, lo, hi);
        };
        float const x = gap(from.x, to.x, at.x);
        float const y = gap(from.y, to.y, at.y);
        float const z = gap(from.z, to.z, at.z);
        return x * x + y * y + z * z <= reach * reach;
    }

    struct FightFootprint
    {
        Point target, camp;
        float spread = 0.f;

        void IncludeMember(Point at)
        {
            float const distanceSquared = DistanceSquared(target, at);
            if (distanceSquared > spread * spread)
                spread = std::sqrt(distanceSquared);
        }

        bool MightReach(Point from, Point to, float reach) const
        {
            return DcPatrolIntercept::MightReach(from, to, target, reach + spread) ||
                   DcPatrolIntercept::MightReach(from, to, camp, reach);
        }
    };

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

    // A clock started partway through the hold can only be credited for its own age.
    inline void CreditClock(std::uint32_t& since, std::uint32_t now, std::uint32_t heldFor)
    {
        since += std::min(now - since, std::min(heldFor, WaitLimitMs));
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

        std::optional<std::uint32_t> End(std::uint32_t now)
        {
            if (!since)
                return std::nullopt;
            std::uint32_t const heldFor = now - *since;
            since.reset();
            trackedPatrol = 0;
            return heldFor;
        }

        std::optional<std::uint32_t> EndForCombat(std::uint32_t now)
        {
            spent.clear();
            return End(now);
        }

        std::optional<std::uint32_t> Expire(std::uint32_t now)
        {
            return since && now - *since >= WaitLimitMs ? End(now) : std::nullopt;
        }

        bool Update(std::uint32_t now, std::uint64_t target, Point here, std::uint64_t patrol)
        {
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

    private:
        struct PullKey { std::uint64_t target; Point stand; };
        static constexpr float StandRadiusSquared = 12.0f * 12.0f;

        void Charge(std::uint64_t target)
        {
            if (spent.empty() || (spent.back().target != target &&
                std::ranges::none_of(spent, [&](PullKey const& key) { return key.target == target; })))
                spent.push_back({target, origin});
        }

        std::vector<PullKey> spent;
        std::optional<std::uint32_t> since;
        std::uint64_t trackedPatrol = 0;
        Point origin{};
    };

    bool TryHold(Player* bot, AiObjectContext* context, Unit* pending, Position const* camp = nullptr);
    bool TryHoldApproach(Player* bot, AiObjectContext* context, PlayerbotAI* botAI);
    void OnEnterCombat(Player* member);
}

#endif
