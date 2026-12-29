/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

// The module's copies of the Trial of the Champion instance-data slots, held against
// the core's own enum. A wrong slot reads as "no creature" at run time, not as an error.
//
// A file of its own: the core header's global NPC_* names clash with the module's
// under `using namespace DcTrialOfTheChampion`.

#include "gtest/gtest.h"

#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Northrend/CrusadersColiseum/TrialOfTheChampion/trial_of_the_champion.h"

TEST(DcTrialOfTheChampion, InstanceDataSlotsMatchTheCoreEnum)
{
    EXPECT_EQ(DcTrialOfTheChampion::DATA_INSTANCE_PROGRESS, uint32(::DATA_INSTANCE_PROGRESS));
    EXPECT_EQ(DcTrialOfTheChampion::DATA_ANNOUNCER, uint32(::DATA_ANNOUNCER));
    EXPECT_EQ(DcTrialOfTheChampion::DATA_TEAMID_IN_INSTANCE, uint32(::DATA_TEAMID_IN_INSTANCE));
    // The core files Eadric and Paletress both under DATA_PALETRESS.
    EXPECT_EQ(DcTrialOfTheChampion::DATA_ARGENT_CHAMPION, uint32(::DATA_PALETRESS));
}
