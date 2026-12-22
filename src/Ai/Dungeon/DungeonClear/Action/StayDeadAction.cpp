/*
 * mod-dungeon-clear — StayDeadAction.cpp
 */

#include "StayDeadAction.h"

#include "Map.h"
#include "Player.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"

bool DungeonClearStayDeadAction::isUseful()
{
    if (DcCorpseRun::OwnsDeath(bot))
        return DcCorpseRun::CanRelease(bot);

    // Dungeon/raid maps only. The stay-dead override exists for the wipe-recovery
    // case — a party corpse-run or rez inside an instance — so a bot dead out in
    // the open world keeps stock auto-release (a world bot left as a corpse just
    // lies there until someone happens across it). NOTE: this can't be gated on
    // an active DC run instead — a party death auto-disables the run
    // (DungeonClearPartyDiedTrigger), so by the time bots are corpses `enabled`
    // is already false and a run gate would never hold.
    Map const* map = bot ? bot->GetMap() : nullptr;
    if (!map || !map->IsDungeon())
        return AutoReleaseSpiritAction::isUseful();

    // Read live (not cached) so `.reload config` and per-run overrides both take
    // effect without a restart. The dead-state "auto release" trigger fires on
    // the throttled "often" cadence, so the per-call lookup is negligible.
    if (DcSettings::GetBool(bot, "PreventBotRelease"))
        return false;  // never auto-release; bot stays a corpse until rezzed

    if (DcCorpseRun::WaitForAdmission(bot))
        return DcCorpseRun::CanRelease(bot);
    return AutoReleaseSpiritAction::isUseful();
}

bool DungeonClearStayDeadAction::Execute(Event event)
{
    if (DcCorpseRun::OwnsDeath(bot))
        return DcCorpseRun::CanRelease(bot) && DcCorpseRun::Release(bot);
    return AutoReleaseSpiritAction::Execute(std::move(event));
}

bool DcFindCorpseAction::isUseful()
{
    return DcCorpseRun::OwnsDeath(bot) || FindCorpseAction::isUseful();
}

bool DcFindCorpseAction::Execute(Event event)
{
    if (DcCorpseRun::OwnsDeath(bot))
        return DcCorpseRun::WalkGhost(bot);
    return FindCorpseAction::Execute(std::move(event));
}
