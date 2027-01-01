// The module's copies of the Halls of Reflection instance-data slots, held against
// the core's own enums. A wrong slot reads as "no creature" at run time, not as an
// error (issue #101).
//
// A file of its own for the reason TestTrialOfTheChampionCoreSlots.cpp is: the core
// header's global names clash with the module's under a using-directive.

#include "gtest/gtest.h"

#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Northrend/FrozenHalls/HallsOfReflection/halls_of_reflection.h"

TEST(DcHallsOfReflection, InstanceDataSlotsMatchTheCoreEnum)
{
    EXPECT_EQ(DcHallsOfReflection::DATA_FALRIC, uint32(::DATA_FALRIC));
    EXPECT_EQ(DcHallsOfReflection::DATA_MARWYN, uint32(::DATA_MARWYN));
    EXPECT_EQ(DcHallsOfReflection::DATA_LICH_KING, uint32(::DATA_LICH_KING));
    EXPECT_EQ(DcHallsOfReflection::DATA_BATTERED_HILT, uint32(::DATA_BATTERED_HILT));
    EXPECT_EQ(DcHallsOfReflection::DATA_WAVE_NUMBER, uint32(::DATA_WAVE_NUMBER));
    EXPECT_EQ(DcHallsOfReflection::DATA_SYLVANAS_PART1, uint32(::DATA_SYLVANAS_PART1));
    EXPECT_EQ(DcHallsOfReflection::DATA_SYLVANAS_PART2, uint32(::DATA_SYLVANAS_PART2));
    EXPECT_EQ(DcHallsOfReflection::PERSISTENT_DATA_INTRO, uint32(::PERSISTENT_DATA_INTRO));
    EXPECT_EQ(DcHallsOfReflection::PERSISTENT_DATA_FROSTSWORN_GENERAL, uint32(::PERSISTENT_DATA_FROSTSWORN_GENERAL));
    EXPECT_EQ(DcHallsOfReflection::PERSISTENT_DATA_LK_INTRO, uint32(::PERSISTENT_DATA_LK_INTRO));
    EXPECT_EQ(DcHallsOfReflection::PERSISTENT_DATA_BATTERED_HILT, uint32(::PERSISTENT_DATA_BATTERED_HILT));
}
