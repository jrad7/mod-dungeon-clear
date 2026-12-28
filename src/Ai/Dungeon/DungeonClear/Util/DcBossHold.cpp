/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "DcBossHold.h"

#include "AiObjectContext.h"
#include "Creature.h"
#include "ObjectAccessor.h"
#include "Player.h"

#include "Ai/Dungeon/DungeonClear/Data/DungeonBossInfo.h"
#include "Ai/Dungeon/DungeonClear/Data/ScriptedPullRegistry.h"
#include "Ai/Dungeon/DungeonClear/DcPullContext.h"
#include "Ai/Dungeon/DungeonClear/DcValueKeys.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatFlag.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRezRecovery.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DcTickMemo.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearUtil.h"
#include "TestRun/DcTestRunManager.h"

DcBossHoldStep DcBossHold::Step(Player* bot, AiObjectContext* ctx)
{
    if (!bot || !ctx || bot->isDead())
        return DcBossHoldStep::None;
    std::optional<DungeonBossInfo> const next =
        ctx->GetValue<std::optional<DungeonBossInfo>>(DcKey::NextDungeonBoss)->Get();
    if (!next.has_value() || next->kind != DungeonAnchorKind::Boss)
        return DcBossHoldStep::None;
    DcBossHoldPlace const* const place = DcFindBossHold(bot->GetMapId(), next->entry);
    if (!place)
        return DcBossHoldStep::None;
    Creature const* const boss = DcTargeting::GetLiveBoss(bot, ctx, next->entry);
    DcPullContext const& pull = ctx->GetValue<DcPullContext&>(DcKey::PullContext)->Get();
    if (!boss || !boss->IsAlive() || pull.phase != DcPullPhase::Idle || pull.scriptedStage >= 0)
        return DcBossHoldStep::None;

    DcRunState const& run = DcRun::Of(ctx);
    DcBossHoldState state;
    state.paused = run.paused;
    state.nearHold = DcBossHoldIsNear(*place, bot->GetPositionX(), bot->GetPositionY(), bot->GetPositionZ());
    if (state.paused || !state.nearHold)
        return DcBossHoldStep::None;

    // A mob a pull gave up on is left out of the pack scan, and still counts here.
    Unit const* const aborted = ObjectAccessor::GetUnit(*bot, pull.abortTarget);
    for (ScriptedPullStage const* stage : ScriptedPullRegistry::Rows(bot->GetMapId()))
    {
        if (stage->bossEntry != next->entry)
            continue;
        if (aborted && aborted->IsAlive() && ScriptedPullRegistry::IsStageTarget(*stage, aborted))
            return DcBossHoldStep::None;  // the walk-in takes it
        state.packsLeft = state.packsLeft || ScriptedPullRegistry::NearestPackMember(bot, ctx, *stage);
    }

    state.released = run.releasedBossGuid == boss->GetGUID();
    // The core's flag alone does not stop the drive, so it must not switch the hold off either.
    state.fighting = !DcCombatFlag::MayDrive(bot, ctx);
    state.bossInCombat = boss->IsInCombat();
    state.mustered = run.waitedBossGuid == boss->GetGUID();
    state.walkStalled = run.holdWalk.stalled;
    state.rezPending = DcRezRecovery::IsPending(bot);
    state.raising = state.rezPending && DcRezRecovery::IsElectedRezzer(bot);
    float const toHold = bot->GetExactDist(place->holdX, place->holdY, place->holdZ);
    state.byHold = toHold <= DC_BOSS_HOLD_BY;
    state.atHold = toHold <= DC_BOSS_HOLD_ARRIVE;
    // A test or lab run has nobody to resume it. Asked only where
    // it decides something: the lookup locks the list of runs.
    state.attended = state.atHold && !state.mustered && !DcTestRunManager::Instance().IsRunTank(bot->GetGUID());
    state.bossX = boss->GetPositionX();
    state.bossY = boss->GetPositionY();
    state.bossOrientation = boss->GetOrientation();
    return DcBossHoldDecide(*place, state);
}

std::string DcBossHold::WaitDetail(Player* bot, AiObjectContext* ctx)
{
    // Every status poll asks, so look further only while the run waits at a boss with a hold.
    ObjectGuid const waited = DcRun::Of(ctx).waitedBossGuid;
    if (!bot || !DcFindBossHold(bot->GetMapId(), waited.GetEntry()) ||
        DcTickMemoAccess::BossHoldStep(bot, ctx) != DcBossHoldStep::WaitForBoss || DcRezRecovery::IsPending(bot))
        return {};  // a resurrection has its own line
    std::optional<DungeonBossInfo> const next =
        ctx->GetValue<std::optional<DungeonBossInfo>>(DcKey::NextDungeonBoss)->Get();
    return next.has_value() ? "Waiting for " + next->name + " to come to the door." : std::string();
}

void DcBossHold::Rearm(DcRunState& run, uint32 mapId)
{
    run.releasedBossGuid.Clear();
    run.holdWalk = {};
    if (DcFindBossHold(mapId, run.waitedBossGuid.GetEntry()))
    {
        // A wipe on him: the next attempt gets its muster and its pause again.
        run.waitedBossGuid.Clear();
        run.musterBossEntry = 0;
    }
}
