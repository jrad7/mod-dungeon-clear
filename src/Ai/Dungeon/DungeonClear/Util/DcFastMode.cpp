/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcFastMode.h"

#include "Ai/Dungeon/DungeonClear/DcRunState.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettingsRegistry.h"
#include "Ai/Dungeon/DungeonClear/Util/DcFastModeDecision.h"
#include "ObjectGuid.h"
#include "Player.h"
#include <string>

namespace
{
    // Adapts the per-run override store to the decision header's Store shape.
    struct RunOverrides
    {
        ObjectGuid owner;

        bool HasOverride(char const* key) const { return DcSettings::HasOverride(owner, key); }
        bool Holds(char const* key, double value) const
        {
            DcSettingDef const* def = FindDcSetting(key);
            return def && DcSettings::HasOverride(owner, key) &&
                   DcSettings::GetEffectiveRaw(owner, *def) == value;
        }
        double Effective(char const* key) const
        {
            DcSettingDef const* def = FindDcSetting(key);
            return def ? DcSettings::GetEffectiveRaw(owner, *def) : 0.0;
        }
        void Set(char const* key, double value) { DcSettings::SetOverride(owner, key, value, nullptr); }
        void Reset(char const* key) { DcSettings::ResetOverride(owner, key); }
    };
}

bool DcFastMode::IsOn(DcRunState const& run)
{
    return run.fastMode;
}

void DcFastMode::Engage(Player* leader, DcRunState& run, uint32 previousPullSetting)
{
    RunOverrides store{leader->GetGUID()};
    run.fastOwner = store.owner;
    run.fastKeys = DcFastModeDecision::Apply(store);
    run.fastPrevPull = previousPullSetting;
    run.fastMode = true;
}

std::optional<uint32> DcFastMode::Release(DcRunState& run)
{
    if (!run.fastMode)
        return std::nullopt;
    RunOverrides store{run.fastOwner};
    DcFastModeDecision::Release(store, run.fastKeys);
    uint32 const previous = run.fastPrevPull;
    run.fastMode = false;
    run.fastKeys = 0;
    run.fastPrevPull = 0;
    run.fastOwner = ObjectGuid::Empty;
    return previous;
}
