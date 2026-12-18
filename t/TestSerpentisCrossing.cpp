/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option) any later version.
 */

#include "gtest/gtest.h"

#include <algorithm>

#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPartyWideChain.h"

TEST(DungeonEventSerpentisCrossingTest, HandoffRequiresTheSettledLandingShelf)
{
    std::vector<DungeonEvent> events;
    RegisterWailingCavernsEvents(events);
    auto const drop = std::find_if(events.begin(), events.end(),
                                  [](DungeonEvent const& event) { return event.id == 1; });
    ASSERT_NE(drop, events.end());
    EventStep const* landing = drop->VerifiedPartyJump();
    ASSERT_NE(landing, nullptr);

    // A gen-722 laggard on the takeoff ledge, only ~10yd from the landing.
    EXPECT_FALSE(landing->IsVerifiedPartyLanding(-293.686f, 1.108f, -58.723f, false));
    // Directly above the pad is on the wrong floor, even within its radius.
    EXPECT_FALSE(landing->IsVerifiedPartyLanding(-285.458f, 4.021f, -61.8f, false));
    EXPECT_FALSE(landing->IsVerifiedPartyLanding(-285.458f, 4.021f, -63.919f, true));
    EXPECT_FALSE(landing->IsVerifiedPartyLanding(-285.458f, 4.021f, -67.0f, false));
    EXPECT_TRUE(landing->IsVerifiedPartyLanding(-285.8f, 5.5f, -63.9f, false));
}

TEST(DungeonEventSerpentisCrossingTest, TankLandingReleasesFollowersWithoutAPredecessor)
{
    std::vector<DungeonEvent> events;
    RegisterWailingCavernsEvents(events);
    DungeonEvent const& drop = events.front();
    DcChainState tank;
    tank.ev = &drop;
    tank.instanceId = 42;
    tank.startedMs = 1000;

    EXPECT_FALSE(DcChainRelease::MayStartVerifiedJump(tank, drop, 42));
    tank.arrivedMs = 1500;
    EXPECT_FALSE(DcChainRelease::MayStartVerifiedJump(tank, drop, 41));
    EXPECT_TRUE(DcChainRelease::MayStartVerifiedJump(tank, drop, 42));
}
