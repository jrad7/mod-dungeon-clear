/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#ifndef _DC_BOSS_HOLD_H
#define _DC_BOSS_HOLD_H

#include <string>

#include "Ai/Dungeon/DungeonClear/Util/DcBossHoldDecision.h"
#include "Define.h"

class AiObjectContext;
class Player;
struct DcRunState;

// The game side of the hold before a patrolling boss (DcBossHoldDecision.h).
namespace DcBossHold
{
    // What the hold before the next boss asks of the tank now. Uncached: the per-tick path reads
    // DcTickMemoAccess::BossHoldStep.
    DcBossHoldStep Step(Player* bot, AiObjectContext* ctx);

    // The `dc status` line while the tank waits for the boss, else empty.
    std::string WaitDetail(Player* bot, AiObjectContext* ctx);

    // A wipe ends the attempt: the next one musters, pauses and waits again.
    void Rearm(DcRunState& run, uint32 mapId);
}

#endif
