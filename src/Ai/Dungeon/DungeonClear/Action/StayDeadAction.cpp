/*
 * mod-dungeon-clear — StayDeadAction.cpp
 */

#include "StayDeadAction.h"

#include "Map.h"
#include "Player.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCorpseRunDecision.h"

namespace
{
    using DcCorpseRunDecision::AutoRelease;

    AutoRelease ReleaseMode(Player* bot)
    {
        if (DcCorpseRun::OwnsDeath(bot))
            return DcCorpseRunDecision::DecideAutoRelease(true, DcCorpseRun::CanRelease(bot), false, false);

        Map const* map = bot ? bot->FindMap() : nullptr;
        if (!map || !map->IsDungeon())
            return AutoRelease::Stock;
        // With stock release enabled, keep the bodies only while the ordinary
        // NoRezzer grace decides if a managed runner can be elected.
        bool const protect = DcSettings::GetBool(bot, "PreventBotRelease");
        bool const awaiting = !protect && map->IsNonRaidDungeon() && DcCorpseRun::WaitForAdmission(bot);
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
