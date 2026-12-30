/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonRosterBuilders.h"

namespace
{
    constexpr uint32 MapId = 90;
    constexpr uint32 EmiEventId = 1;
    constexpr uint32 EmiEntry = 7998;
    constexpr uint32 GrubbisEntry = 7361;
    constexpr int32 GrubbisBit = 2; // DungeonEncounter 379; Viscous Fallout is bit 1.
    constexpr char EscortName[] = "Escort Blastmaster Emi Shortfuse";

    // Emi's static spawn (creature.guid 30136).
    constexpr float EmiX = -514.935f;
    constexpr float EmiY = -138.544f;
    constexpr float EmiZ = -152.399f;
}

void RegisterGnomereganEvents(std::vector<DungeonEvent>& out)
{
    // Gossip menu 1080 option 0 starts SmartAI path 7998. Emi stops to plant
    // charges while ambushers from groups 1–3 attack her; waypoint 14 summons
    // Grubbis and Chomper (group 4). Let SmartAI time the blasts and waves.
    out.push_back(
        EventBuilder(MapId, EmiEventId, EscortName)
            .Anchored(GrubbisBit)
            .Persistent() // Stay with Emi after combat; don't return to her spawn.
            .MoveTo(EmiX, EmiY, EmiZ, /*radius*/ 5.0f)
            .EscortCreature(EmiEntry, /*startGossipOption*/ 0, GrubbisEntry, GrubbisBit,
                            /*standoff*/ 5.0f, /*threatRadius*/ 18.0f, /*threatZBand*/ 20.0f)
            .Build());
}

void RegisterGnomereganRoster(std::vector<BossRosterPatch>& out)
{
    using namespace DcRoster;

    BossRosterPatch patch;
    patch.mapId = MapId;
    // Clear the upper tunnels before descending to Viscous Fallout. Keep Emi
    // at Grubbis's encounter key: a scoped run drops objectives outside its
    // encounter range. Viscous still sorts before Electrocutioner by stable tie.
    patch.reorder = {{7079, GrubbisBit + 1}};
    // The escort step completes on Grubbis's kill bit, like the Naralex escort.
    // At the same ordering key the escort comes first. Grubbis has no static
    // spawn, so add his summon-group position with his real kill bit.
    patch.add = {
        MakeObjective(OBJ(EmiEventId), GrubbisBit, MapId, EscortName,
                      EmiX, EmiY, EmiZ, /*arriveRadius*/ 18.0f,
                      /*gateEntry*/ 0, /*hook*/ 0, EmiEventId),
        MakeBossWithBit(GrubbisEntry, MapId, "Grubbis", -495.24f, -90.808f, -149.493f, GrubbisBit),
    };
    out.push_back(std::move(patch));
}
