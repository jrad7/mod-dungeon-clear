/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "gtest/gtest.h"

#include "Ai/Dungeon/DungeonClear/Settings/DcSettingsRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcFastModeDecision.h"

#include <map>
#include <string>

// `dc fast`: the preset is set around hand overrides and a stricter conf, and
// `dc fast off` resets what fast set and the player has not changed since.

using namespace DcFastModeDecision;

namespace
{
    // Stands in for DcSettings: per-run overrides on top of the server's conf,
    // which falls back to the registry default.
    struct FakeStore
    {
        std::map<std::string, double> overrides;
        std::map<std::string, double> conf;

        bool HasOverride(char const* key) const { return overrides.count(key) != 0; }
        bool Holds(char const* key, double value) const
        {
            auto const it = overrides.find(key);
            return it != overrides.end() && it->second == value;
        }
        double Effective(char const* key) const
        {
            if (auto const it = overrides.find(key); it != overrides.end())
                return it->second;
            if (auto const it = conf.find(key); it != conf.end())
                return it->second;
            return FindDcSetting(key)->defVal;
        }
        void Set(char const* key, double value) { overrides[key] = value; }
        void Reset(char const* key) { overrides.erase(key); }
    };
}

TEST(DcFastModeTest, SetsEveryPresetKeyOnTheDefaultConf)
{
    FakeStore store;

    KeyMask const set = Apply(store);

    EXPECT_EQ(set, AllKeys());
    ASSERT_EQ(store.overrides.size(), kPresetCount);
    for (PresetKey const& entry : kPreset)
        EXPECT_EQ(store.overrides.at(entry.key), entry.value) << entry.key;
}

TEST(DcFastModeTest, LeavesAKeyTheCommanderPinnedByHand)
{
    FakeStore store;
    store.Set("SmartRestHealthPct", 80.0);

    KeyMask const set = Apply(store);

    EXPECT_EQ(store.overrides.at("SmartRestHealthPct"), 80.0);
    EXPECT_EQ(store.overrides.size(), kPresetCount);
    EXPECT_EQ(set & (KeyMask{1} << 1), 0u);  // kPreset[1] is SmartRestHealthPct
    EXPECT_EQ(set, AllKeys() & ~(KeyMask{1} << 1));
}

TEST(DcFastModeTest, SetsNothingWhenEveryKeyIsPinned)
{
    FakeStore store;
    for (PresetKey const& entry : kPreset)
        store.Set(entry.key, 99.0);

    KeyMask const set = Apply(store);

    EXPECT_EQ(set, 0u);
    for (PresetKey const& entry : kPreset)
        EXPECT_EQ(store.overrides.at(entry.key), 99.0) << entry.key;
}

TEST(DcFastModeTest, KeepsAConfThatIsAlreadyFaster)
{
    FakeStore store;
    store.conf = { { "LootMinQuality", 3.0 }, { "SmartRestHealthPct", 25.0 } };

    KeyMask const set = Apply(store);

    EXPECT_FALSE(store.HasOverride("LootMinQuality"));
    EXPECT_FALSE(store.HasOverride("SmartRestHealthPct"));
    EXPECT_EQ(store.overrides.size(), kPresetCount - 2);

    Release(store, set);

    EXPECT_TRUE(store.overrides.empty());
    EXPECT_EQ(store.Effective("LootMinQuality"), 3.0);
    EXPECT_EQ(store.Effective("SmartRestHealthPct"), 25.0);
}

TEST(DcFastModeTest, SetsOnlyTheKeysThatGetFaster)
{
    for (PresetKey const& entry : kPreset)
    {
        double const slower = entry.higherIsFaster ? -1.0 : 1.0;
        for (double const offset : { slower, 0.0, -slower })
        {
            FakeStore store;
            store.conf[entry.key] = entry.value + offset;

            Apply(store);

            EXPECT_EQ(store.HasOverride(entry.key), offset == slower)
                << entry.key << " conf " << store.conf[entry.key];
        }
    }
}

TEST(DcFastModeTest, OnlyLootQualityIsFasterWhenHigher)
{
    for (PresetKey const& entry : kPreset)
        EXPECT_EQ(entry.higherIsFaster, std::string(entry.key) == "LootMinQuality") << entry.key;
}

TEST(DcFastModeTest, ReleaseResetsExactlyTheKeysFastSet)
{
    FakeStore store;
    store.Set("LootMinQuality", 4.0);
    store.Set("RestHealthPct", 70.0);  // unrelated override
    KeyMask const set = Apply(store);

    Release(store, set);

    EXPECT_EQ(store.overrides.size(), 2u);
    EXPECT_EQ(store.overrides.at("LootMinQuality"), 4.0);
    EXPECT_EQ(store.overrides.at("RestHealthPct"), 70.0);
}

TEST(DcFastModeTest, ReleaseKeepsAValueThePlayerChangedWhileFastWasOn)
{
    FakeStore store;
    KeyMask const set = Apply(store);
    store.Set("LootMinQuality", 4.0);

    Release(store, set);

    EXPECT_EQ(store.overrides.size(), 1u);
    EXPECT_EQ(store.overrides.at("LootMinQuality"), 4.0);
}

TEST(DcFastModeTest, ReleaseWithNothingSetTouchesNothing)
{
    FakeStore store;
    store.Set("PullPatrolWait", 1.0);

    Release(store, 0);

    EXPECT_EQ(store.overrides.size(), 1u);
}

TEST(DcFastModeTest, ApplyThenReleaseLeavesAnEmptyStore)
{
    FakeStore store;

    Release(store, Apply(store));

    EXPECT_TRUE(store.overrides.empty());
}

TEST(DcFastModeTest, PresetKeysAreDistinctAndFitTheMask)
{
    ASSERT_LE(kPresetCount, 32u);
    for (std::size_t i = 0; i < kPresetCount; ++i)
        for (std::size_t j = i + 1; j < kPresetCount; ++j)
            EXPECT_STRNE(kPreset[i].key, kPreset[j].key);
}

TEST(DcFastModeTest, PresetKeysArePlayerFacingSettingsInRange)
{
    for (PresetKey const& entry : kPreset)
    {
        DcSettingDef const* def = FindDcSetting(entry.key);
        ASSERT_NE(def, nullptr) << entry.key;
        EXPECT_TRUE(def->playerFacing) << entry.key;
        EXPECT_GE(entry.value, def->minVal) << entry.key;
        EXPECT_LE(entry.value, def->maxVal) << entry.key;
    }
}

TEST(DcFastModeTest, BareCommandToggles)
{
    EXPECT_EQ(ParseRequest(""), Request::Toggle);
    EXPECT_TRUE(WantOn(Request::Toggle, false));
    EXPECT_FALSE(WantOn(Request::Toggle, true));
}

TEST(DcFastModeTest, ExplicitRequestsIgnoreTheCurrentState)
{
    EXPECT_EQ(ParseRequest("on"), Request::On);
    EXPECT_EQ(ParseRequest("off"), Request::Off);
    EXPECT_TRUE(WantOn(Request::On, true));
    EXPECT_TRUE(WantOn(Request::On, false));
    EXPECT_FALSE(WantOn(Request::Off, true));
    EXPECT_FALSE(WantOn(Request::Off, false));
}

TEST(DcFastModeTest, UnknownArgumentIsInvalid)
{
    EXPECT_EQ(ParseRequest("fast"), Request::Invalid);
    EXPECT_EQ(ParseRequest("ON"), Request::Invalid);
}
