/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _PLAYERBOT_DCFASTMODEDECISION_H
#define _PLAYERBOT_DCFASTMODEDECISION_H

#include <cstddef>
#include <cstdint>
#include <string>

// `dc fast`: the per-run preset for a group that out-gears the dungeon. Engine-
// free, like DcRaidMusterDecision.h: the preset table, the rule for which keys
// to set around the player's own values and a stricter conf, and the argument
// parse. The glue (DcFastMode.cpp) owns the override store and the run state.
namespace DcFastModeDecision
{
    struct PresetKey
    {
        char const* key;  // a player-facing DcSettingsRegistry key
        double value;
        bool higherIsFaster;
    };

    // The one place the preset's numbers live. Pull mode is a context value,
    // not a setting, so it is kPullSetting below. Keep the count <= 32 (KeyMask).
    inline constexpr PresetKey kPreset[] = {
        { "PullPatrolWait",         0.0,  false },
        // Only read with Smart Rest on, which the preset leaves as configured.
        { "SmartRestHealthPct",     30.0, false },
        { "SmartRestHealerManaPct", 0.0,  false },
        { "SmartRestDpsManaPct",    0.0,  false },
        { "LootMinQuality",         2.0,  true },
    };
    inline constexpr std::size_t kPresetCount = sizeof(kPreset) / sizeof(kPreset[0]);

    // `dungeon clear pull setting` 0 = Off: the tank walks straight into the pack.
    inline constexpr std::uint32_t kPullSetting = 0u;

    // Bit i = kPreset[i].
    using KeyMask = std::uint32_t;

    inline constexpr KeyMask AllKeys()
    {
        return kPresetCount >= 32 ? ~KeyMask{0} : ((KeyMask{1} << kPresetCount) - 1u);
    }

    inline constexpr bool IsFaster(PresetKey const& entry, double current)
    {
        return entry.higherIsFaster ? entry.value > current : entry.value < current;
    }

    // `store` needs HasOverride(char const*) -> bool, Effective(char const*) ->
    // double and Set(char const*, double). A key the player already overrode is
    // left alone, and so is one the server's conf already has as fast as the
    // preset or faster. Returns the keys this call set, for Release.
    template <class Store>
    KeyMask Apply(Store& store)
    {
        KeyMask set = 0;
        for (std::size_t i = 0; i < kPresetCount; ++i)
        {
            if (store.HasOverride(kPreset[i].key) ||
                !IsFaster(kPreset[i], store.Effective(kPreset[i].key)))
                continue;
            store.Set(kPreset[i].key, kPreset[i].value);
            set |= KeyMask{1} << i;
        }
        return set;
    }

    // `store` needs Holds(char const*, double) -> bool (an override with that
    // value) and Reset(char const*). Resets the keys Apply set that still hold
    // the preset value; a key the player changed since keeps the player's value.
    template <class Store>
    void Release(Store& store, KeyMask set)
    {
        for (std::size_t i = 0; i < kPresetCount; ++i)
            if ((set & (KeyMask{1} << i)) && store.Holds(kPreset[i].key, kPreset[i].value))
                store.Reset(kPreset[i].key);
    }

    enum class Request : std::uint8_t { Toggle, On, Off, Invalid };

    // `dc fast [on|off]`: bare toggles.
    inline Request ParseRequest(std::string const& param)
    {
        if (param.empty())
            return Request::Toggle;
        if (param == "on")
            return Request::On;
        if (param == "off")
            return Request::Off;
        return Request::Invalid;
    }

    // Whether fast mode should be on after the request, given whether it is now.
    inline bool WantOn(Request request, bool currentlyOn)
    {
        switch (request)
        {
            case Request::On:
                return true;
            case Request::Off:
                return false;
            default:
                return !currentlyOn;
        }
    }
}

#endif  // _PLAYERBOT_DCFASTMODEDECISION_H
