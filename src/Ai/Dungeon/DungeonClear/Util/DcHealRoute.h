/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef DC_HEAL_ROUTE_H
#define DC_HEAL_ROUTE_H

#include <algorithm>
#include <cmath>
#include <optional>
#include <span>
#include <vector>

#include "G3D/Vector3.h"

namespace DcHealRoute
{
    // If even the close-on-target route is blocked, we may only need to
    // round the corner, not walk the whole way. The route to each shorter
    // destination can differ from the original path, even at the first bend.
    template <typename CanStand, typename CanReach>
    std::optional<G3D::Vector3> EarlierStop(std::vector<G3D::Vector3> const& path,
                                           G3D::Vector3 const& target, float range,
                                           CanStand canStand, CanReach canReach)
    {
        for (std::size_t i = 1; i + 1 < path.size(); ++i)
        {
            auto const& point = path[i];
            if ((point - target).squaredLength() <= range * range &&
                (point - path.front()).squaredLength() >= 1.0f && canStand(point) && canReach(point))
                return point;
        }
        return std::nullopt;
    }

    // A Catmull-Rom leg can bow away from the chord we check. Its deviation
    // is bounded by the largest change of adjacent steps times max(t(1-t)/2).
    // Include the two virtual controls for the first and last tangents.
    inline float CurvePadding(std::span<G3D::Vector3 const> controls)
    {
        float largestSq = 0.0f;
        for (std::size_t i = 1; i + 1 < controls.size(); ++i)
        {
            auto const incoming = controls[i] - controls[i - 1];
            auto const outgoing = controls[i + 1] - controls[i];
            largestSq = std::max(largestSq, (outgoing - incoming).squaredLength());
        }
        return 0.125f * std::sqrt(largestSq);
    }

    // Clip the leg to the part strictly inside a sphere (or a circle for sight).
    // A pair of safe vertices can still graze a pack between them.
    inline bool Clip(G3D::Vector3 const& offset, G3D::Vector3 const& delta, float radius, float& lo, float& hi)
    {
        float const lengthSq = delta.squaredLength();
        float const outside = offset.squaredLength() - radius * radius;
        if (lengthSq == 0.0f)
            return outside < 0.0f;
        float const dot = offset.dot(delta);
        float const discriminant = dot * dot - lengthSq * outside;
        if (discriminant <= 0.0f)
            return false;
        float const root = std::sqrt(discriminant);
        lo = std::max(lo, (-dot - root) / lengthSq);
        hi = std::min(hi, (-dot + root) / lengthSq);
        return lo < hi;
    }

    // Creature::CanStartAttack uses centre distance and a separate vertical
    // limit. Sight is horizontal. Test their overlap, not the endpoint or the
    // straight chord to it. Only spend LOS rays on the exposed part of a leg.
    template <typename Visible, typename Path = std::vector<G3D::Vector3>>
    bool EntersAggro(Path const& path, G3D::Vector3 const& mob,
                     float radius, float zLimit, float sight, Visible visible)
    {
        if (radius <= 0.0f || sight <= 0.0f)
            return false;
        auto inside = [&](G3D::Vector3 const& v)
        {
            return std::abs(v.z) <= zLimit && v.squaredLength() < radius * radius &&
                   v.x * v.x + v.y * v.y < sight * sight;
        };
        bool leaving = !path.empty() && inside(path.front() - mob) && visible(path.front());
        for (std::size_t i = 1; i < path.size(); ++i)
        {
            auto const& a = path[i - 1];
            auto const delta = path[i] - a;
            auto const offset = a - mob;
            float lo = 0.0f, hi = 1.0f;
            if (!Clip(offset, delta, radius, lo, hi) ||
                (sight < radius && !Clip({offset.x, offset.y, 0}, {delta.x, delta.y, 0}, sight, lo, hi)))
            {
                leaving = false;
                continue;
            }
            if (delta.z != 0.0f)
            {
                float const t1 = (-zLimit - offset.z) / delta.z;
                float const t2 = ( zLimit - offset.z) / delta.z;
                lo = std::max(lo, std::min(t1, t2));
                hi = std::min(hi, std::max(t1, t2));
            }
            else if (std::abs(offset.z) > zLimit)
            {
                leaving = false;
                continue;
            }
            // Don't trap a healer already exposed and walking out. Rounding
            // a wall into sight for the first time is NOT an escape.
            leaving = leaving && offset.dot(delta) >= 0.0f;
            if (lo < hi)
            {
                int const steps = std::max(1, int(std::ceil(delta.length() * (hi - lo))));
                // Cover both clipped edges as well as the interior. A doorway
                // can expose just the last fraction of a yard before we leave
                // the radius. Stay inside the open interval, in walking order.
                float const step = (hi - lo) / steps;
                auto exposed = [&](float t)
                {
                    if (!visible(a + delta * t))
                    {
                        leaving = false;
                        return false;
                    }
                    return !leaving;
                };
                if (!inside(offset) && exposed(lo + step * 0.01f))
                    return true;
                for (int j = 0; j < steps; ++j)
                    if (exposed(lo + step * (j + 0.5f)))
                        return true;
                if (!inside(path[i] - mob) && exposed(hi - step * 0.01f))
                    return true;
            }
            // The last point may be the only one at the inclusive Z limit.
            if (!inside(path[i] - mob) || !visible(path[i]))
                leaving = false;
            else if (!leaving)
                return true;
        }
        return false;
    }
}

#endif
