/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _DC_ZULFARRAKTEMPLE_H
#define _DC_ZULFARRAKTEMPLE_H

#include "Define.h"

class Player;
class Unit;
struct EventStep;
struct DungeonBossInfo;
struct DungeonEventProgress;

namespace DcZulFarrakTemple
{
    constexpr uint32 Weegli = 7607;
    constexpr uint32 Nekrum = 7796;
    constexpr uint32 Sezziz = 7275;
    constexpr uint32 EndDoor = 2; // DATA_END_DOOR
    constexpr uint32 EscapeFaction = 188;

    EventStep const* ResolveStep(DungeonEventProgress const& progress, uint32 instanceId, DungeonBossInfo const* next);
    // The run owner's Temple step, while the owner shares the member's map and party.
    EventStep const* PartyStep(Player* member);
    void ReleaseWeegli(Player* bot);
    void OnDamage(Unit* attacker, Unit* victim, uint32& damage);

    // Unit::DealDamage only credits player damage up to the remaining HP.
    // Once NPCs have taken more than their share we cannot repair the kill.
    // At zero outstanding damage the core can still require a direct player hit.
    inline uint32 LimitNpcDamage(uint32 health, uint32 damage, uint32 outstanding)
    {
        uint32 const reserve = outstanding ? outstanding : 1u;
        if (health < reserve || damage <= health - reserve)
            return damage;
        return health - reserve;
    }
}

#endif
