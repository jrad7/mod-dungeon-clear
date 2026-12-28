/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "Player.h"
#include "PlayerbotAI.h"
#include "Playerbots.h"
#include "Log.h"
#include "Timer.h"

#include "Ai/Dungeon/DungeonClear/Action/DcActionShared.h"
#include "Ai/Dungeon/DungeonClear/Action/DungeonClearActions.h"
#include "Ai/Dungeon/DungeonClear/DcApproachState.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "Ai/Dungeon/DungeonClear/Util/DcBossHoldDecision.h"
#include "Ai/Dungeon/DungeonClear/Util/DcMovement.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRaidMuster.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcStatusPublisher.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTickMemo.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearUtil.h"

using namespace DcActionShared;

// The tank's side of the hold before a patrolling boss (Util/DcBossHoldDecision.h).
bool DungeonClearBossHoldAction::Execute(Event event)
{
    DcBossHoldStep const step = DcTickMemoAccess::BossHoldStep(bot, context);
    std::optional<DungeonBossInfo> const next = AI_VALUE(std::optional<DungeonBossInfo>, DcKey::NextDungeonBoss);
    if (step == DcBossHoldStep::None || !next.has_value())
        return false;
    DcBossHoldPlace const* const place = DcFindBossHold(bot->GetMapId(), next->entry);
    Creature const* const boss = DcTargeting::GetLiveBoss(bot, context, next->entry);
    if (!place || !boss)
        return false;

    DcRunState& run = DcRun::Of(context);
    switch (step)
    {
        case DcBossHoldStep::Release:
            run.releasedBossGuid = boss->GetGUID();
            // Loot at the hold would keep the tank there until he has walked past.
            context->GetValue<DcApproachState&>(DcKey::ApproachState)->Get().lootYieldStartMs =
                getMSTime() - DC_LOOT_YIELD_TIMEOUT_MS;
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] boss hold: '{}' is coming, engaging", bot->GetName(),
                     next->name);
            return false;  // the usual approach takes him from here
        case DcBossHoldStep::Retract:
            run.releasedBossGuid.Clear();
            LOG_INFO("playerbots.dungeonclear", "[DC:{}] boss hold: '{}' walked past, back to the hold",
                     bot->GetName(), next->name);
            return false;
        case DcBossHoldStep::WalkToHold:
            WalkToHold(*place, next->name);
            return true;  // nothing lower may pull from here, moving or not
        case DcBossHoldStep::Arrived:
            EndWalk();
            return false;  // on with the pull
        case DcBossHoldStep::MusterAndPause:
        case DcBossHoldStep::Muster:
            EndWalk();
            // Muster here: the at-boss muster would otherwise hold the tank half way to him.
            if (DcRaidMuster::Holds(bot, botAI, context, *next))
            {
                DcMovement::StopBot(bot, DcMovement::Stop::Soft);
                return true;
            }
            run.waitedBossGuid = boss->GetGUID();
            if (step == DcBossHoldStep::MusterAndPause)
                PauseBefore(next->name, event);
            return true;
        case DcBossHoldStep::WaitForBoss:
            EndWalk();
            DcMovement::StopBot(bot, DcMovement::Stop::Soft);
            return true;
        case DcBossHoldStep::None:
            break;
    }
    return false;
}

void DungeonClearBossHoldAction::WalkToHold(DcBossHoldPlace const& place, std::string const& bossName)
{
    // A stop left by the wait before this refuses the move.
    if (!bot->isMoving())
    {
        DcMovement::StopBot(bot, DcMovement::Stop::HardPin);
        DcMovement::ClearMovementWait(bot);
    }
    DcMoveTo(bot->GetMapId(), place.holdX, place.holdY, place.holdZ, /*idle*/ false, /*react*/ false,
             /*normal_only*/ false, /*exact_waypoint*/ false, MovementPriority::MOVEMENT_COMBAT);
    switch (DcBossHoldWalkTick(DcRun::Of(context).holdWalk, bot->GetPositionX(), bot->GetPositionY(), getMSTime()))
    {
        case DcBossHoldWalkState::Moving:
            ClearStall(context);
            break;
        case DcBossHoldWalkState::Stuck:
            DcRun::Of(context).holdWalk.stalled = true;
            StallDungeonClear(botAI, "Can't get to the waiting spot before " + bossName +
                                         ". Move me there, or use 'dc skip'.");
            break;
        case DcBossHoldWalkState::Waiting:
            break;
    }
}

// The tank is at the spot, however it got there.
void DungeonClearBossHoldAction::EndWalk()
{
    ClearStall(context);
    DcRun::Of(context).holdWalk = {};
}

void DungeonClearBossHoldAction::PauseBefore(std::string const& bossName, Event const& event)
{
    DcRunState& run = DcRun::Of(context);
    run.paused = true;
    run.pauseReason = "waiting before " + bossName + " \xE2\x80\x94 say 'dc pause' when ready";
    run.pausedDoor = ObjectGuid::Empty;
    DcMovement::StopBot(bot, DcMovement::Stop::HardPin);
    LOG_INFO("playerbots.dungeonclear", "[DC:{}] boss hold: paused before '{}'", bot->GetName(), bossName);
    DcStatusPublisher::SendAddonMessage(
        botAI, "CHAT\tWaiting before " + bossName + " \xE2\x80\x94 hit Resume when your party is ready.");
    botAI->DoSpecificAction("dc status", event, true);
}
