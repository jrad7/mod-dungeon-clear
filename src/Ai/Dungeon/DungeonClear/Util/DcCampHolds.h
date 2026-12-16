/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _DC_CAMP_HOLDS_H
#define _DC_CAMP_HOLDS_H

#include "ObjectGuid.h"
#include <map>
#include <string_view>
#include <vector>

// A hold belongs to the follower, not to one of its strategy engines. Only a
// Passive hold owns a strategy to undo. A healer keeps its player orders intact.
class DcCampHolds
{
public:
    enum class Kind { None, Passive, Healer };

    Kind Get(ObjectGuid guid) const
    {
        auto const it = holds.find(guid);
        return it == holds.end() ? Kind::None : it->second;
    }

    void Add(ObjectGuid guid, Kind kind) { holds.emplace(guid, kind); }

    Kind Release(ObjectGuid guid)
    {
        auto const it = holds.find(guid);
        if (it == holds.end())
            return Kind::None;
        Kind const kind = it->second;
        holds.erase(it);
        return kind;
    }

    std::vector<ObjectGuid> Snapshot() const
    {
        std::vector<ObjectGuid> result;
        result.reserve(holds.size());
        for (auto const& entry : holds)
            result.push_back(entry.first);
        return result;
    }

    // Both engines use the resolved action name. In particular neither the
    // stay/guard return ("move to position") nor chat commands are chases.
    // Resolve the hold lazily: unrelated actions and non-healers need no lock
    // or leader lookup. Only healers take a Healer hold.
    template <typename IsHealer, typename Lookup, typename Incoming>
    static bool Blocks(std::string_view action, IsHealer isHealer, Lookup lookup, Incoming incoming)
    {
        // Emergency heal reach can outrank the first camp tick. Wait-for-attack
        // exempts its own repositioning but can veto that tick altogether.
        bool const canPreempt = action == "reach party member to heal" ||
                                action == "wait for attack keep safe distance";
        if (!canPreempt && action != "reach melee" && action != "reach spell" &&
            action != "reach party member to resurrect" && action != "reach pull" &&
            action != "follow" && action != "combat formation move" && action != "set behind" &&
            action != "feral charge - bear" && action != "feral charge - cat")
            return false;
        if (!isHealer())
            return false;

        Kind const kind = lookup();
        return kind == Kind::Healer || (kind == Kind::None && canPreempt && incoming());
    }

private:
    std::map<ObjectGuid, Kind> holds;
};

#endif
