/*
 * mod-dungeon-clear — StayDeadAction.cpp
 */

#include "StayDeadAction.h"

#include "Map.h"
#include "Player.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCorpseRunDecision.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLeaderSignal.h"

namespace
{
    using DcCorpseRunDecision::AutoRelease;

    AutoRelease ReleaseMode(Player* bot)
    {
        if (DcCorpseRun::OwnsDeath(bot))
            return DcCorpseRunDecision::DecideAutoRelease(true, DcCorpseRun::CanRelease(bot), false, false);

        // Dungeon/raid maps only. The stay-dead override exists for the wipe-recovery
        // case — a party corpse-run or rez inside an instance — so a bot dead out in
        // the open world keeps stock auto-release (a world bot left as a corpse just
        // lies there until someone happens across it). NOTE: this can't be gated on
        // an active DC run instead — a party death auto-disables the run
        // (DungeonClearPartyDiedTrigger), so by the time bots are corpses `enabled`
        // is already false and a run gate would never hold.
        Map const* map = bot ? bot->FindMap() : nullptr;
        if (!map || !map->IsDungeon())
            return AutoRelease::Stock;

        // Read live (not cached) so `.reload config` and per-run overrides both take
        // effect without a restart. The dead-state "auto release" trigger fires on
        // the throttled "often" cadence, so the per-call lookup is negligible.
        Player* owner = DcLeaderSignal::FindRunOwner(bot);
        bool const protect = owner ? DcSettings::GetBool(owner->GetGUID(), "PreventBotRelease") :
                                     DcSettings::GetBool(bot, "PreventBotRelease");
        // With stock release enabled, keep the bodies only while the ordinary
        // NoRezzer grace decides if a managed runner can be elected.
        bool const awaiting = !protect && DcCorpseRun::WaitForAdmission(bot);
        return DcCorpseRunDecision::DecideAutoRelease(false, awaiting && DcCorpseRun::CanRelease(bot), protect, awaiting);
    }
}

bool DungeonClearStayDeadAction::isUseful()
{
    auto const release = ReleaseMode(bot);
    return release == AutoRelease::Managed || (release == AutoRelease::Stock && AutoReleaseSpiritAction::isUseful());
}

bool DungeonClearStayDeadAction::Execute(Event event)
{
    switch (ReleaseMode(bot))
    {
        case AutoRelease::Managed: return DcCorpseRun::Release(bot);
        case AutoRelease::Stock: return AutoReleaseSpiritAction::Execute(std::move(event));
        case AutoRelease::Hold: return false;
    }
    return false;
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
