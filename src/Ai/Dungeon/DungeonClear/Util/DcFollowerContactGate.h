/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option) any later version.
 */

#ifndef DC_FOLLOWER_CONTACT_GATE_H
#define DC_FOLLOWER_CONTACT_GATE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>

#include "G3D/Vector3.h"
#include "ObjectGuid.h"

namespace DcFollowerContactGate
{
    constexpr std::uint32_t HoldMs = 6000;
    constexpr std::uint32_t RetryMs = 500;
    constexpr std::uint32_t QuietMs = 2 * HoldMs;

    enum class Decision { Hold, SkipTimeout, SkipTankYield };

    inline bool GuardsLootTarget(ObjectGuid const& target)
    {
        // Playerbots also uses "move to loot" for explicit chest requests.
        // Guard creature and vehicle corpses, not that game-object command path.
        return target.IsCreatureOrVehicle();
    }

    struct NoticeState
    {
        bool aggressive;
        bool engaged = false;
        bool evading = false;
        bool trigger = false;
        bool totem = false;
        bool critter = false;
        bool civilian = false;
        bool neutral = false;
        bool immune = false;
        bool nonAttackable = false;
    };

    constexpr bool CanNotice(NoticeState const& state)
    {
        return state.aggressive && !state.engaged && !state.evading && !state.trigger &&
            !state.totem && !state.critter && !state.civilian && !state.neutral &&
            !state.immune && !state.nonAttackable;
    }

    struct Pack
    {
        std::uint64_t tank;
        std::uint64_t target;
        std::uint32_t instance;
        bool operator==(Pack const&) const = default;

        static constexpr Pack ForApproach(std::uint64_t tank, std::uint64_t tagTarget,
                                          std::uint64_t decisionTarget, std::uint64_t directTarget,
                                          std::uint32_t instance)
        {
            return {tank, tagTarget ? tagTarget : decisionTarget ? decisionTarget : directTarget, instance};
        }
    };

    // One budget per follower and approaching pack. Only an exposed path
    // updates it; a new pack or a quiet period can start a new episode.
    struct Episode
    {
        bool RetryDeferred(Pack pack, std::uint32_t now, bool tankWaitingForLoot) const
        {
            // A tank now yielding to loot cannot advance to release the hold.
            // Re-evaluate the path before skipping it rather than waiting out the retry.
            return !tankWaitingForLoot && current && *current == pack &&
                ElapsedMs(now) < HoldMs && now - lastRisk < RetryMs;
        }

        Decision EvaluateExposure(Pack pack, std::uint32_t now, bool tankWaitingForLoot)
        {
            if (tankWaitingForLoot)
                return Decision::SkipTankYield;
            if (!current || *current != pack || now - lastRisk >= QuietMs)
            {
                current = pack;
                firstRisk = now;
            }
            lastRisk = now;
            return ElapsedMs(now) < HoldMs ? Decision::Hold : Decision::SkipTimeout;
        }

        std::uint32_t ElapsedMs(std::uint32_t now) const { return now - firstRisk; }
        void Reset() { current.reset(); }

    private:
        std::optional<Pack> current;
        std::uint32_t firstRisk = 0;
        std::uint32_t lastRisk = 0;
    };

    inline bool EntersAhead(G3D::Vector3 const& tank, std::span<G3D::Vector3 const> path,
                            G3D::Vector3 const& hostile, float reach, float zBand, float curvePadding = 0)
    {
        constexpr float jitter = 0.25f;
        if (path.size() < 2)
            return false;
        // Do not stop an exit from aggro or a move that stays behind the tank.
        float const limit = std::min({reach, (tank - hostile).length() - jitter,
                                     (path.front() - hostile).length() - jitter});
        if (limit <= 0.0f)
            return false;

        float const radius = limit + curvePadding;
        zBand += curvePadding;
        for (std::size_t i = 1; i < path.size(); ++i)
        {
            auto const delta = path[i] - path[i - 1];
            auto const offset = path[i - 1] - hostile;
            float lo = 0.0f, hi = 1.0f;
            // Restrict the closest-point test to the creature's vertical band.
            if (delta.z != 0.0f)
            {
                float const a = (-zBand - offset.z) / delta.z;
                float const b = ( zBand - offset.z) / delta.z;
                lo = std::max(lo, std::min(a, b));
                hi = std::min(hi, std::max(a, b));
                if (lo > hi)
                    continue;
            }
            else if (std::fabs(offset.z) > zBand)
                continue;

            float const lengthSquared = delta.squaredLength();
            float const t = lengthSquared > 0.0f ? std::clamp(-offset.dot(delta) / lengthSquared, lo, hi) : lo;
            if ((offset + delta * t).squaredLength() < radius * radius)
                return true;
        }
        return false;
    }
}

#endif
