/*
 * mod-dungeon-clear — DungeonClearModule.cpp
 *
 * MASTER SWITCH: everything below is gated on `DungeonClear.Enable` (conf,
 * default 1), latched once on the first world tick — see DcModuleEnable.h. With
 * it off the module is compiled in but completely inert: the registrar returns
 * before appending a single context, so NO strategy, action, trigger or value
 * ever reaches a bot's engine, and every hook in this file returns immediately.
 *
 * Drop-in glue against STOCK mod-playerbots. Two scripts:
 *
 *  1. WorldScript — on the first world-update tick (guaranteed after
 *     playerbots' OnBeforeWorldInitialized -> PlayerbotAIConfig::Initialize ->
 *     AiObjectContext::BuildAllSharedContexts has built every shared context),
 *     append the four DungeonClear contexts into the engine's shared
 *     registries. Doing it on the first tick (not in our own
 *     OnBeforeWorldInitialized) sidesteps any module hook-ordering race.
 *
 *     CRITICAL: playerbots does NOT use one global registry. Each bot is built
 *     by AiFactory from a PER-CLASS context (WarriorAiObjectContext, …), and
 *     each of those declares its OWN shared static lists. The base
 *     AiObjectContext lists are only the fallback for class 0 (no real bot).
 *     So we must append into all ten class registries — appending into the
 *     base alone reaches no bot (that was the "dc on: unknown action" bug).
 *     The per-class lists are PUBLIC statics, so we touch them directly; only
 *     the base lists are private, reached via AiObjectContextAccess.h.
 *
 *  2. PlayerScript — on login, apply the single "dungeon clear" strategy to a
 *     bot's non-combat engine. It bundles the party-chat keyword listener
 *     (`dc on`, …), the driving advance/engage/stall ladder, and the
 *     follow-tank trigger. Resident on ALL bots but inert unless that bot's own
 *     "dungeon clear enabled" flag is set — every driving trigger and the
 *     multiplier gate on the flag, and follow-tank no-ops on the tank itself.
 *     Keeping it on every bot (mirroring the AiFactory add stock playerbots
 *     used to carry) is what lets non-tank party bots redirect their follow
 *     target to the tank while a tank has DC enabled, and revert to the player
 *     when it's off — driven purely by the tank's flag (see
 *     DungeonClearPartyTankValue / DungeonClearFollowTankTrigger).
 *
 *     This login hook is a zero-config convenience for bots present at login.
 *     The reliable universal path — and the ONLY one that reaches a self-bot
 *     created mid-session via `.playerbots bot self`, OR survives a
 *     ResetStrategies() (master/group change, talent change, instance entry) —
 *     is having the strategy in the playerbots default strategy set. The
 *     registrar above now injects "+dungeon clear" into that set in code (the
 *     four sPlayerbotAIConfig strategy strings), so no manual
 *     `Playerbots.NonCombatStrategies = "+dungeon clear"` conf line is needed.
 *     The `.dc` slash command (DungeonClearCommand.cpp) needs neither, since it
 *     dispatches the action directly.
 */

#include "ScriptMgr.h"
#include "AllCreatureScript.h"
#include "Cell.h"
#include "CellImpl.h"
#include "Creature.h"
#include "CreatureAI.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Group.h"
#include "Item.h"
#include "ItemTemplate.h"
#include "LootMgr.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "Player.h"
#include "PlayerScript.h"
#include "UnitScript.h"

#include "Playerbots.h"
#include "PlayerbotAI.h"

#include "AiObjectContextAccess.h"
#include "DcModuleEnable.h"
#include "DcStrategyGate.h"

// Per-class context registries — each owns its own shared static lists.
#include "DKAiObjectContext.h"
#include "DruidAiObjectContext.h"
#include "HunterAiObjectContext.h"
#include "MageAiObjectContext.h"
#include "PaladinAiObjectContext.h"
#include "PriestAiObjectContext.h"
#include "RogueAiObjectContext.h"
#include "ShamanAiObjectContext.h"
#include "WarlockAiObjectContext.h"
#include "WarriorAiObjectContext.h"

#include "BgQueueFill/DcBgQueueFillManager.h"
#include "DungeonQueueFill/DcDungeonQueueFillManager.h"
#include "Util/DcProvisionBudget.h"
#include "Util/DcSpectator.h"
#include "Ai/Dungeon/DungeonClear/Settings/DcSettings.h"
#include "Ai/Dungeon/DungeonClear/DungeonClearActionContext.h"
#include "Ai/Dungeon/DungeonClear/DungeonClearStrategyContext.h"
#include "Ai/Dungeon/DungeonClear/DungeonClearTriggerContext.h"
#include "Ai/Dungeon/DungeonClear/DungeonClearValueContext.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/BlackrockDepthsLyceum.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/ZulFarrakRamp.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/ZulFarrakTemple.h"
#include "Ai/Dungeon/DungeonClear/Util/DcCombatPurge.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPathWorker.h"
#include "Ai/Dungeon/DungeonClear/Util/DcStratTrapAlley.h"
#include "Ai/Dungeon/DungeonClear/Util/DcFirstContact.h"
#include "Ai/Dungeon/DungeonClear/Util/DcPullBrake.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonClearUtil.h"
#include "TestRun/DcTestDriver.h"
#include "TestRun/DcTestDungeonRegistry.h"
#include "TestRun/DcTestPlanManager.h"
#include "Lab/DcLabManager.h"
#include "TestRun/DcTestRunManager.h"

namespace
{
    // Completed-but-uncollected async path results older than this are swept
    // from DcPathWorker's mailbox. Far longer than a normal poll cadence (the
    // owning bot drains its result on its very next AI tick), so this only ever
    // catches results orphaned by a logout / dc-off mid-build.
    constexpr uint32 DC_ASYNC_PATH_RESULT_TTL_MS = 30 * 1000;

    // How often the dungeon-gate correctness sweep re-asserts the
    // strategy-install invariant across all bots (see DcStrategyGate). Well under
    // any human-perceptible activation delay — a tank still has to walk in and
    // `dc on` — and the per-bot cost is two HasStrategy reads, so this is cheap
    // even on a large realm. This is the net that restores the triggers after a
    // ResetStrategies() fired mid-dungeon (group/talent/LFG/reset), which is why
    // it MUST keep running and not depend on any entry event.
    constexpr uint32 DC_STRATEGY_GATE_SWEEP_MS = 3 * 1000;
}

namespace
{
    // Append a fresh set of DungeonClear contexts into one class's public
    // shared static lists. Each context carries its own creator map, merged
    // into that list's `creators` on Add(); every per-bot NamedObjectContextList
    // holds those by reference, so existing and future bots of this class see
    // the new actions/strategies/triggers/values immediately.
    template <class Ctx>
    void RegisterClassContexts()
    {
        Ctx::sharedStrategyContexts.Add(new DungeonClearStrategyContext());
        Ctx::sharedActionContexts.Add(new DungeonClearActionContext());
        Ctx::sharedTriggerContexts.Add(new DungeonClearTriggerContext());
        Ctx::sharedValueContexts.Add(new DungeonClearValueContext());
    }
}

// Spectator AI-mover window, opening half. Playerbots drives every bot's AI
// (including a self-bot's) from its PlayerScript::OnPlayerAfterUpdate, and many
// bot actions are injected into core packet handlers (HandleUseItemOpcode,
// HandleGameObjectUseOpcode, …) that silently drop when the session's m_mover
// isn't the player — exactly the state spectate creates (the mover is the
// camera dummy). Net effect: a spectating warlock self-bot could not soulstone
// itself, use a healthstone, potion, or eat/drink. Fix: bracket playerbots'
// hook with a scoped swap of m_mover back to the player.
//
// ORDERING CONTRACT (what makes the bracket work): hooks run in script
// registration order (ScriptRegistry::EnabledHooks appends in AddScript
// order), and the generated module loader registers mod-dungeon-clear before
// mod-playerbots (alphabetical) — so this Begin script, registered in
// AddSC_dungeon_clear_module(), fires BEFORE playerbots' UpdateAI. The End
// script is registered on the first world tick from
// DungeonClearRegistrarWorldScript, which lands it after every load-time
// script, closing the window AFTER playerbots. All three hooks run
// back-to-back on the player's map thread; client movement packets for the
// dummy are processed in the session phases, never inside the window.
class DungeonClearSpectatorMoverBeginScript : public PlayerScript
{
public:
    DungeonClearSpectatorMoverBeginScript()
        : PlayerScript("DungeonClearSpectatorMoverBeginScript", {
            PLAYERHOOK_ON_AFTER_UPDATE
        }) {}

    void OnPlayerAfterUpdate(Player* player, uint32 /*p_time*/) override
    {
        if (!DcModule::IsEnabled())
            return;
        DcSpectator::BeginBotAiMoverWindow(player);
    }
};

// Closing half of the mover window — see DungeonClearSpectatorMoverBeginScript
// for the full story. NOT registered in AddSC_dungeon_clear_module(): it must
// be instantiated on the first world tick so it sorts after playerbots' hook.
//
// This is also where the spectator camera's own slow tick runs (pending-arrival
// start + follow-target re-resolution). It must sit AFTER the window closes,
// never between Begin and End: the tick can Stop a live camera, and tearing a
// possession down inside the bracket would leave the mover swap half-applied.
class DungeonClearSpectatorMoverEndScript : public PlayerScript
{
public:
    DungeonClearSpectatorMoverEndScript()
        : PlayerScript("DungeonClearSpectatorMoverEndScript", {
            PLAYERHOOK_ON_AFTER_UPDATE
        }) {}

    void OnPlayerAfterUpdate(Player* player, uint32 p_time) override
    {
        // Registered only while the module is enabled (the registrar returns
        // before instantiating this script otherwise), so no gate is needed —
        // and the window must never be left half-open by one.
        DcSpectator::EndBotAiMoverWindow(player);
        DcSpectator::Tick(player, p_time);
    }
};

class DungeonClearRegistrarWorldScript : public WorldScript
{
public:
    DungeonClearRegistrarWorldScript()
        : WorldScript("DungeonClearRegistrarWorldScript") {}

    void OnUpdate(uint32 /*diff*/) override
    {
        if (_registered)
            return;
        _registered = true;

        // Master switch, resolved and latched here — the first world tick is
        // the earliest point at which the module config is certainly loaded,
        // and it is still before any bot exists. Everything below (and every
        // hook in this file) is downstream of the latched answer, so a disabled
        // module registers nothing at all rather than registering and then
        // refusing to act. See DcModuleEnable.h.
        DcModule::LatchFromConf();
        if (!DcModule::IsEnabled())
            return;

        // All ten class registries — these are what real bots actually use.
        RegisterClassContexts<WarriorAiObjectContext>();
        RegisterClassContexts<PaladinAiObjectContext>();
        RegisterClassContexts<DruidAiObjectContext>();
        RegisterClassContexts<DKAiObjectContext>();
        RegisterClassContexts<HunterAiObjectContext>();
        RegisterClassContexts<MageAiObjectContext>();
        RegisterClassContexts<PriestAiObjectContext>();
        RegisterClassContexts<RogueAiObjectContext>();
        RegisterClassContexts<ShamanAiObjectContext>();
        RegisterClassContexts<WarlockAiObjectContext>();

        // Base registry — only the class-0 fallback uses it, kept for parity.
        dc_access::SharedStrategyContexts()->Add(new DungeonClearStrategyContext());
        dc_access::SharedActionContexts()->Add(new DungeonClearActionContext());
        dc_access::SharedTriggerContexts()->Add(new DungeonClearTriggerContext());
        dc_access::SharedValueContexts()->Add(new DungeonClearValueContext());

        // NOTE: the DC strategies are deliberately NOT injected into the
        // playerbots default strategy set anymore. They used to be appended to
        // the four sPlayerbotAIConfig strategy strings so they survived a
        // ResetStrategies() and rode along on every bot — but that made every bot
        // in the realm pay the DC trigger ladder (36 non-combat + 8 combat
        // triggers, checkInterval=1) every AI tick, dungeon-bound or not. The
        // install is now gated on Map::IsDungeon() via DcStrategyGate (see the
        // login / map-changed / world-sweep drivers below), which both removes the
        // overworld idle cost AND keeps the invariant ("any bot in a dungeon has
        // the triggers active") through every ResetStrategies path via the sweep.

        // Closing half of the spectator AI-mover window. Registered HERE (first
        // world tick, not AddSC) so its hook sorts after playerbots' UpdateAI
        // hook — see DungeonClearSpectatorMoverEndScript. Safe to register now:
        // map threads only run inside sMapMgr->Update, never concurrently with
        // this world-thread hook.
        new DungeonClearSpectatorMoverEndScript();

        // The dashboard's test-plan start form needs the dungeon catalogue +
        // caps; publish them once the config is final (first world tick).
        DcTestDungeonRegistry::WriteSidecar();

        LOG_INFO("module", "mod-dungeon-clear: registered DungeonClear contexts "
                           "(strategy/action/trigger/value) into all class "
                           "registries of mod-playerbots.");
    }

    // Stop + join the async pathfinding worker before maps unload (this fires
    // during the world shutdown sequence, ahead of OnAfterUnloadAllMaps). After
    // join, the worker's queue and mailbox are cleared, releasing every navmesh
    // shared_ptr it held — so no worker thread can touch a map being torn down.
    // Idempotent and safe even if the worker was never started.
    void OnShutdown() override
    {
        DcPathWorker::Instance().Stop();
    }

    // DcSettings caches each tunable's conf-resolved value per thread so the
    // per-tick reads during a run don't re-walk the config map (and don't re-log
    // sConfigMgr's "Missing property" warning every call). Drop those caches when
    // an admin reloads the config so an edited conf value takes effect live. The
    // `reload` flag is true only for `.reload config`; the initial load needs no
    // invalidation (nothing cached yet), but bumping then is harmless.
    void OnAfterConfigLoad(bool /*reload*/) override
    {
        DcSettings::InvalidateConfCache();
        // The one tunable a reload CANNOT apply: say so rather than leaving an
        // admin to wonder why the module is still running (or still absent).
        DcModule::WarnIfConfDiffersFromLatch();
    }

private:
    bool _registered = false;
};

// Dungeon-gate drivers. The DC strategies ("dungeon clear" non-combat +
// "dungeon clear combat" combat) are installed on a bot iff it is on a
// dungeon/raid map — see DcStrategyGate for the why (removing the realm-wide
// idle cost) and the invariant guarantee. This script provides the two
// responsive drivers; the world-tick sweep (DungeonClearReaperScript) is the
// correctness net behind them.
//   * OnPlayerLogin    — a bot that logs in already inside an instance gets the
//                        strategies immediately.
//   * OnPlayerMapChanged — install on dungeon entry, strip on exit, within a
//                        frame of the map change.
// Reconcile() is idempotent and no-ops on real players and on already-compliant
// bots, and runs the dc-off teardown when it strips (so `enabled` can't survive
// to auto-resume on the next entry, and no follower keeps a stale MoveFollow).
class DungeonClearLoginPlayerScript : public PlayerScript
{
public:
    DungeonClearLoginPlayerScript()
        : PlayerScript("DungeonClearLoginPlayerScript", {
            PLAYERHOOK_ON_LOGIN,
            PLAYERHOOK_ON_MAP_CHANGED
        }) {}

    // Both drivers go through DcStrategyGate::Reconcile, which is itself gated
    // on the master switch — a disabled module installs nothing on any bot.
    void OnPlayerLogin(Player* player) override
    {
        DcStrategyGate::Reconcile(player);
        DcStrategyGate::ApplyEntryDefaults(player);
    }

    void OnPlayerMapChanged(Player* player) override
    {
        DcStrategyGate::Reconcile(player);
        DcStrategyGate::ApplyEntryDefaults(player);
    }
};

// `.dc test` loot log: every rare-or-better item a test party member receives,
// and how — a won need/greed roll, or a direct pickup. The manager routes it to
// the monitoring run whose party holds the looter; a no-op for anyone else.
class DungeonClearTestRunLootScript : public PlayerScript
{
public:
    DungeonClearTestRunLootScript()
        : PlayerScript("DungeonClearTestRunLootScript", {
            PLAYERHOOK_ON_LOOT_ITEM,
            PLAYERHOOK_ON_GROUP_ROLL_REWARD_ITEM
        }) {}

    void OnPlayerLootItem(Player* player, Item* item, uint32 count, ObjectGuid lootguid) override
    {
        Report(player, item, count, "", lootguid);
    }

    void OnPlayerGroupRollRewardItem(Player* player, Item* item, uint32 count, RollVote voteType,
                                     Roll* roll) override
    {
        Loot* loot = roll ? roll->getLoot() : nullptr;
        Report(player, item, count, voteType == NEED ? "need" : "greed",
               loot ? loot->sourceWorldObjectGUID : ObjectGuid::Empty);
    }

private:
    static void Report(Player* player, Item* item, uint32 count, char const* roll, ObjectGuid source)
    {
        if (!player || !item)
            return;
        ItemTemplate const* proto = item->GetTemplate();
        if (!proto || proto->Quality < ITEM_QUALITY_RARE)
            return;

        DcTestRunRecord::LootEntry entry;
        entry.name = player->GetName();
        entry.itemId = proto->ItemId;
        entry.item = proto->Name1;
        entry.quality = proto->Quality;
        entry.count = count;
        entry.roll = roll;
        if (!source.IsEmpty())
        {
            entry.sourceEntry = source.GetEntry();
            if (WorldObject* obj = ObjectAccessor::GetWorldObject(*player, source))
                entry.source = obj->GetName();
        }
        DcTestRunManager::Instance().OnLoot(player, entry);
    }
};

// The pull walk-in's brake, wired to the combat flag itself.
//
// This is the one thing in the pull FSM that CANNOT be an AI action, because the
// whole defect is that an AI action arrives too late: the bot is still on the
// non-combat engine when its pack notices it, so a flip has to happen before the
// drag-back can run, and the MotionMaster walks the tank further into the formation
// for the whole of that gap. OnPlayerEnterCombat fires from
// CombatManager::UpdateOwnerCombatState in the same statement that raises
// UNIT_FLAG_IN_COMBAT — earlier than any tick, by construction. See DcPullBrake.h.
class DungeonClearPullBrakeScript : public PlayerScript
{
public:
    DungeonClearPullBrakeScript()
        : PlayerScript("DungeonClearPullBrakeScript", {
            PLAYERHOOK_ON_PLAYER_ENTER_COMBAT
        }) {}

    void OnPlayerEnterCombat(Player* player, Unit* enemy) override
    {
        if (!DcModule::IsEnabled())
            return;

        DcPullBrake::OnEnterCombat(player);
        // Same 0->1 edge: a new fight restarts the threat-lead clock.
        DcLeaderSignal::NoteLeaderEnterCombat(player);
        // Same hook, second reader: `enemy` was discarded here for as long as this
        // script has existed, and it is the only record anywhere of what STARTED a
        // fight. See DcFirstContact.h for what that cost.
        DcFirstContact::OnEnterCombat(player, enemy);
    }
};

// A creature engaging a run member mid-fight. The player-side hook above only
// fires on a player's 0->1 transition, so an add joining a running fight is
// otherwise unrecorded. See DcFirstContact::OnCreatureEngage.
class DungeonClearLateJoinerScript : public UnitScript
{
public:
    DungeonClearLateJoinerScript()
        : UnitScript("DungeonClearLateJoinerScript", true, {
            UNITHOOK_ON_UNIT_ENTER_COMBAT
        }) {}

    void OnUnitEnterCombat(Unit* unit, Unit* victim) override
    {
        if (!DcModule::IsEnabled())
            return;
        if (Creature* creature = unit ? unit->ToCreature() : nullptr)
            DcFirstContact::OnCreatureEngage(creature, victim);
    }
};

// Spectator-camera teardown safety net. A leaked possession leaves the human
// controlling nothing (their mover is a despawning/orphaned dummy), and only we
// can clean it up — so every exit path below calls DcSpectator::Stop, which is
// idempotent and free to over-call. Note `dc off`/pause deliberately do NOT end
// spectate: the feature is independent of the DC run (useful for watching any
// bot activity, or nothing at all) — don't "fix" that by adding teardown there.
class DungeonClearSpectatorPlayerScript : public PlayerScript
{
public:
    DungeonClearSpectatorPlayerScript()
        : PlayerScript("DungeonClearSpectatorPlayerScript", {
            PLAYERHOOK_ON_BEFORE_TELEPORT,
            PLAYERHOOK_ON_PLAYER_JUST_DIED,
            PLAYERHOOK_ON_BEFORE_LOGOUT
        }) {}

    // Covers hearth, instance exit, summons, `.tele`, AND near-teleports —
    // a near-teleport during spectate would hang un-acked in playerbots
    // (its ack path does bot->m_mover->ToPlayer(), null while the mover is
    // the camera dummy). Never vetoes the teleport.
    bool OnPlayerBeforeTeleport(Player* player, uint32 /*mapid*/, float /*x*/,
                                float /*y*/, float /*z*/, float /*orientation*/,
                                uint32 /*options*/, Unit* /*target*/) override
    {
        if (!DcModule::IsEnabled())
            return true;
        DcSpectator::Stop(player);
        return true;
    }

    // Body death while the camera is away: release control back so the normal
    // ghost/release flow works. Core may also break the charm itself — Stop is
    // idempotent either way.
    void OnPlayerJustDied(Player* player) override
    {
        if (!DcModule::IsEnabled())
            return;
        DcSpectator::Stop(player);
    }

    // Despawn the dummy before the session goes away; never let the
    // TempSummon outlive its possessor.
    //
    // The second call is the crash guard for the OTHER side of a follow
    // camera: this hook fires for every logging-out player, bots included
    // (PlayerbotHolder::LogoutPlayerBot -> WorldSession::LogoutPlayer, whose
    // very first act is this hook), and a watched bot that is deleted without
    // clearing its viewers leaves their m_seer dangling. See
    // DcSpectator::NotifyWatchedLoggingOut.
    void OnPlayerBeforeLogout(Player* player) override
    {
        if (!DcModule::IsEnabled())
            return;
        DcSpectator::Stop(player);
        DcSpectator::NotifyWatchedLoggingOut(player);
    }
};

// Spectator-camera death guard. THE crash fix for "body dies while spectating":
// spectate possesses the camera dummy via a direct SetCharmedBy(player,
// CHARM_TYPE_POSSESS) — an *aura-less* possession. When the player body (the
// charmer) dies, Unit::setDeathState(JustDied) -> Unit::RemoveAllControlled ->
// Player::StopCastingCharm runs FIRST, deep inside Unit::Kill and long before
// Player::KillPlayer fires OnPlayerJustDied. StopCastingCharm only knows how to
// undo possession by removing the possess AURA (Player.cpp RemoveAurasByType
// SPELL_AURA_MOD_POSSESS); with no such aura, GetCharmGUID() stays set and the
// function hits its ABORT() — a hard server crash. The existing OnPlayerJustDied
// -> Stop net cannot prevent it; it runs too late.
//
// Fix: catch the lethal blow at the OnDamage chokepoint (Unit::DealDamage, fired
// with the final post-absorb damage and the victim's health NOT yet reduced —
// well before the `health <= damage` Kill at Unit.cpp). If a spectating player's
// body is about to die, tear the possession down cleanly here. DcSpectator::Stop
// runs the proper RemoveCharmedBy, so by the time setDeathState reaches
// StopCastingCharm there is no charm left to choke on, and the body dies into the
// normal ghost/release flow. Stop is idempotent; the OnPlayerJustDied/teardown
// nets stay as backstops for the rare non-DealDamage instakill paths.
class DungeonClearSpectatorDeathGuardScript : public UnitScript
{
public:
    DungeonClearSpectatorDeathGuardScript()
        : UnitScript("DungeonClearSpectatorDeathGuardScript", true, {
            UNITHOOK_ON_DAMAGE
        }) {}

    void OnDamage(Unit* /*attacker*/, Unit* victim, uint32& damage) override
    {
        if (!DcModule::IsEnabled())
            return;
        if (!victim || !victim->IsPlayer())
            return;
        // Only a lethal blow matters — a survivable hit must not eject the human
        // from spectate. health is still the pre-damage value at this point.
        if (damage < victim->GetHealth())
            return;

        Player* player = victim->ToPlayer();
        if (DcSpectator::IsActive(player))
            DcSpectator::Stop(player);
    }
};

// Threat lead: stamp the DC leader's first hit of each fight, which the damage
// hold for DPS followers measures from (DcLeaderSignal::NoteLeaderHit). Cheap for
// every other hit in the world: a player check, an AI lookup, one flag test.
class DungeonClearLeaderFirstHitScript : public UnitScript
{
public:
    DungeonClearLeaderFirstHitScript()
        : UnitScript("DungeonClearLeaderFirstHitScript", true, {
            UNITHOOK_ON_DAMAGE
        }) {}

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        if (!damage || !attacker || !victim || victim->IsPlayer() || !DcModule::IsEnabled())
            return;
        if (Player* player = attacker->ToPlayer())
            DcLeaderSignal::NoteLeaderHit(player);
    }
};

// Drives the orphaned-follow reaper once per world tick. A non-tank DC follower
// installs a persistent MoveFollow generator to chase the tank; its own
// follow-tank action tears that down when the DC tank goes away — but only while
// the follower's PlayerbotAI is still ticking. A self-bot that leaves bot mode
// (`.playerbots bot self` off) has its PlayerbotAI deleted outright, so the
// teardown never runs and the now-human player stays glued to the tank. The
// reaper detects that orphaned generator and clears it, returning movement
// control to the player. The world tick fires regardless of whether the
// affected player still has an AI (it is a global tick, not a per-bot one),
// which is exactly what we need since the player we must fix no longer has a
// bot AI. (This was PlayerbotScript::OnPlayerbotUpdate until mod-playerbots
// #2765 retired that hook; it ran just before session/map updates, this runs
// just after them, which is the same place in the cyclic order.)
class DungeonClearReaperScript : public WorldScript
{
public:
    DungeonClearReaperScript()
        : WorldScript("DungeonClearReaperScript", {
            WORLDHOOK_ON_UPDATE,
        }) {}

    void OnUpdate(uint32 diff) override
    {
        // Re-arm the realm-wide one-PlayerbotFactory-roll-per-tick ration
        // shared by every provisioning subsystem (the `.dc test` harness and
        // the RDF queue fill). Unconditional, and first: a Reset() skipped
        // because the module happened to be off would leave the flag stuck
        // false and stall the next provisioner that runs.
        DcProvisionBudget::Reset();

        // RDF instant queue fill: one state machine per player who just used
        // the dungeon finder. Ticked BEFORE the module gate on purpose — a
        // fill in flight owns logged-in bots sitting in a queue, and the
        // manager's own first act when the module (or the feature) is off is
        // to release them. Gating it would strand exactly the state that most
        // needs unwinding.
        //
        // It therefore also gets first claim on the tick's provisioning
        // ration, ahead of the `.dc test` harness. That is the right way
        // round: a live player is waiting on the fill, and nobody is waiting
        // on a background test plan. Cheap no-op (an empty vector test)
        // whenever nobody is queueing.
        DcDungeonQueueFillManager::Instance().Tick(diff);

        // Battleground instant queue fill: same shape, same reasons for
        // running ahead of the module gate — it too releases what it holds
        // when switched off, and it too gets a live player's claim on the
        // provisioning ration ahead of the test harness.
        DcBgQueueFillManager::Instance().Tick(diff);

        // The Lyceum's room hold (BRD pets passive, torches looted in combat).
        // Ahead of the gate for the queue fills' reason: what it holds — pets it
        // put passive — it must hand back when the module goes off.
        DcLyceum::Tick(diff, DcModule::IsEnabled());

        if (!DcModule::IsEnabled())
            return;

        DcFollowerLifecycle::ReapOrphanedFollows();
        // Authoritative advanced-pull passive teardown: release any follower DC
        // put passive once its leader is no longer mid-pull (released / dc off /
        // paused / death / gone), and trip the camp-safety valve for a held,
        // passive follower taking damage. Runs on the global tick so it fires even
        // for a follower whose own engines are passive-locked in combat.
        DcFollowerLifecycle::ReapStrandedPassives();
        // Drop async path results that were never collected (the bot logged out
        // or toggled dc off before polling). Bounds the mailbox; cheap no-op
        // when empty.
        DcPathWorker::Instance().Sweep(DC_ASYNC_PATH_RESULT_TTL_MS);
        // Event-driven status: recompute each clearing tank's status and emit a
        // STATUS/BOSS packet only on change (replaces the addon's old poll).
        // Internally throttled; a cheap no-op when no tank is clearing. Runs on
        // the global tick (not a per-bot one) so it keeps firing through boss
        // fights, when the bot's non-combat strategy engine is dormant.
        DcStatusPublisher::TickStatusPushes(diff);

        // Unreachable-holder combat purge: break a run out of a fight that can
        // never end — a registered mob stranded off the navmesh holding the party
        // flagged with nothing killable. Global tick, not a trigger, for the same
        // reason as the ZF stray-summon despawner below: the deadlock parks the
        // bots on the COMBAT engine, where the clear's non-combat triggers never
        // get one. Internally throttled and gated on the map having a row, so it
        // is a handful of integer compares on every other map.
        DcCombatPurge::Tick(diff);

        // `.dc test` harness state machine (spawn -> gear -> group -> teleport
        // -> dc on -> watchdogs -> record). Cheap no-op while no test run is
        // active; global tick for the same reason as the status pusher.
        // Headless-driver login poll first (a console start may be waiting on
        // it), then the plan scheduler (a launch it makes this tick enters the
        // run manager's tick loop immediately below).
        DcTestDriver::Tick();
        DcTestPlanManager::Instance().Tick(diff);
        DcTestRunManager::Instance().Tick(diff);
        // Pull Lab scheduler: launches warm lab parties through the run
        // manager above (they tick there); this only fills free capacity.
        DcLabManager::Instance().Tick(diff);

        // Dungeon-gate correctness net: re-assert "DC strategies installed iff in
        // a dungeon" across all bots on a throttled cadence. The login and
        // map-changed hooks apply/strip responsively on entry/exit; this sweep
        // covers the cases those hooks can't see — a ResetStrategies() that wiped
        // the strategy WHILE the bot is inside an instance (group/talent/LFG/
        // master change, `.playerbots reset`), and self-bots created in-place via
        // `.playerbots bot self`. Without it, the requirement "any bot in a
        // dungeon has the triggers active" would not hold across resets.
        _gateSweepAccumMs += diff;
        if (_gateSweepAccumMs >= DC_STRATEGY_GATE_SWEEP_MS)
        {
            _gateSweepAccumMs = 0;
            DcStrategyGate::ReconcileAllBots();
        }
    }

private:
    uint32 _gateSweepAccumMs = 0;
};

// Combat movement can outlive the decision that issued it. Stop a chase
// before Unit::Update advances the spline, even between AI ticks.
class DungeonClearZfMovementScript : public PlayerScript
{
public:
    DungeonClearZfMovementScript()
        : PlayerScript("DungeonClearZfMovementScript", {PLAYERHOOK_ON_BEFORE_UPDATE}) {}

    void OnPlayerBeforeUpdate(Player* player, uint32 /*diff*/) override
    {
        if (player->GetMapId() != DcZulFarrakRamp::MapId || !player->IsInWorld() || !DcModule::IsEnabled())
            return;
        DcZulFarrakRamp::BrakeDownhillMovement(player);
        DcZulFarrakTemple::ReleaseWeegli(player);
    }
};

class DungeonClearZfTempleScript : public UnitScript
{
public:
    DungeonClearZfTempleScript()
        : UnitScript("DungeonClearZfTempleScript", true, {UNITHOOK_ON_DAMAGE}) {}

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        using namespace DcZulFarrakTemple;
        if (!damage || !attacker || !victim || !victim->EntryEquals(Weegli, Nekrum, Sezziz) ||
            !victim->IsInWorld() || victim->GetMapId() != DcZulFarrakRamp::MapId || !DcModule::IsEnabled())
            return;
        DcZulFarrakTemple::OnDamage(attacker, victim, damage);
    }
};

// WORKAROUND for an upstream Zul'Farrak core-script typo (fixed on branch
// fix/zf-sezziz-summon-coords): Shadowpriest Sezz'ziz's summon table lists
// several add coords as x=895 instead of 1895, so during his fight he summons
// Sandfury Acolytes/Zealots ~1000yd OUTSIDE the temple. There they are
// unreachable and never die, holding the whole party in combat indefinitely —
// which freezes the DungeonClear temple event, whose end gossips (open the door,
// then fight Bly) run on the NON-combat engine and so never get a tick. We can't
// fix that in SQL (the coords are hardcoded in C++), so until the core fix is
// deployed this hook despawns the stray adds the instant they spawn, letting
// combat end and the event finish.
//
// Surgical: only Sandfury Acolyte/Zealot SUMMONS on the Zul'Farrak map that
// appear far WEST of the temple (x < 1500; the temple sits at x~1873-1902, so no
// legitimate creature is there). The pyramid-wave summons of the same entries
// spawn at the correct x (>1873) and are untouched. Despawn is deferred a beat so
// it can't dangle the pointer the summon caller uses right after SummonCreature
// (Sezz'ziz calls AttackStart on the fresh add); 1000yd away, the few-hundred-ms
// of phantom threat before despawn is harmless.
class DungeonClearZfStraySummonScript : public AllCreatureScript
{
public:
    DungeonClearZfStraySummonScript() : AllCreatureScript("DungeonClearZfStraySummonScript") {}

    void OnCreatureAddWorld(Creature* creature) override
    {
        if (!DcModule::IsEnabled())
            return;
        if (!creature || creature->GetMapId() != 209 /*Zul'Farrak*/)
            return;
        uint32 const entry = creature->GetEntry();
        if (entry != 8876 /*Sandfury Acolyte*/ && entry != 8877 /*Sandfury Zealot*/)
            return;
        if (!creature->IsSummon() || creature->GetPositionX() >= 1500.0f)
            return;  // a real wave spawn / static trash at the temple — leave it

        LOG_INFO("playerbots.dungeonclear",
                 "[DC] despawning stray Sezz'ziz summon {} (entry {}) at x={:.1f} "
                 "(ZF coord-typo workaround)",
                 creature->GetGUID().ToString(), entry, creature->GetPositionX());
        creature->DespawnOrUnsummon(Milliseconds(200));
    }
};

// WORKAROUND for Stratholme's (map 329) gate-trap critters falling out of the
// world. instance_stratholme's DoSpawnPlaguedCritters summons 30 Plagued Rats /
// Insects / Maggots at random points within 8yd of the triggering player, at the
// player's z+1, with no ground check. They are summoned already attacking, so
// when one drops through the floor the tank chases it and the party follows.
// Both gate traps have such a gap:
// - Scarlet side, the alley at (3612,-3335): some land inside wall geometry and
//   drop ~66yd onto a floor under Festival Lane, and the run ends trapped ~70yd
//   under Hearthsinger Forresten ("Stuck near" / "route dead-ends" — five of
//   five such failures in sk-20261003-174711 started with a critter 66-68yd
//   below its summon point).
// - Undead side, the trap at portcullis 175354 (around 3917,-3556): in
//   tr-20261011-100956-1 a rat dropped there, and by the time it was 20yd down
//   the tank had already followed it through the floor (z 132 -> 45).
//
// Surgical: only these three critter entries on map 329, and only once one sits
// more than STRAT_CRITTER_FALL_YD (6yd) below its home (= summon point), low
// enough that it should be gone before the tank follows it down. There is
// nothing to fight down there, and despawning a critter that merely walked
// down a slope costs nothing: the trap gates reopen on a timer, not on critter
// kills.
//
// The fall test alone lost the race on the Scarlet side (sk-20261022-002111:
// 7 Forresten stalls). A critter summoned over the alley's south-edge hole does
// NOT fall at once: it sits at its summon z for 10-25s, attackable, and the tank
// charged it or reach-meleed onto it and dropped through first; the critter was
// despawned only after the tank had landed. So a critter seen anywhere in that
// hole strip goes the moment it is seen (DcStratTrapAlley::InHoleStrip), and
// the event "Climb out of the trap-alley pit" rescues a party that falls anyway.
class DungeonClearStratFallenCritterScript : public AllCreatureScript
{
public:
    DungeonClearStratFallenCritterScript() : AllCreatureScript("DungeonClearStratFallenCritterScript") {}

    void OnAllCreatureUpdate(Creature* creature, uint32 /*diff*/) override
    {
        if (!creature || creature->GetMapId() != 329 /*Stratholme*/)
            return;
        uint32 const entry = creature->GetEntry();
        if (entry != 10441 /*Plagued Rat*/ && entry != 10461 /*Plagued Insect*/ &&
            entry != 10536 /*Plagued Maggot*/)
            return;
        if (!creature->IsSummon() || !creature->IsAlive() || !DcModule::IsEnabled())
            return;
        constexpr float STRAT_CRITTER_FALL_YD = 6.0f;
        float const homeZ = creature->GetHomePosition().GetPositionZ();
        bool const overHole = DcStratTrapAlley::InHoleStrip(creature->GetPositionX(), creature->GetPositionY(),
                                                            creature->GetPositionZ());
        if (!overHole && creature->GetPositionZ() >= homeZ - STRAT_CRITTER_FALL_YD)
            return;

        LOG_INFO("playerbots.dungeonclear",
                 "[DC] despawning {} Stratholme critter {} (entry {}) at "
                 "({:.1f},{:.1f},{:.1f}), {:.1f}yd below its summon point",
                 overHole ? "trap-alley hole" : "fallen", creature->GetGUID().ToString(), entry,
                 creature->GetPositionX(), creature->GetPositionY(), creature->GetPositionZ(),
                 homeZ - creature->GetPositionZ());
        creature->DespawnOrUnsummon();
    }
};

// WORKAROUND for Blackrock Depths' (map 230) Ironhand Guardians holding the party
// in combat for the rest of the run. Stock AC's statue (8982) carries
// CREATURE_FLAG_EXTRA_CANNOT_ENTER_COMBAT (0x2000): CombatManager::CanBeginCombat
// refuses any combat involving it, so its Gout of Flame burns without flagging
// anyone. mod-individual-progression replaces all six with 108982 (SmartAI,
// casting out of combat forever — IP PR #890) whose flags_extra is 2 (CIVILIAN)
// and has lost the 0x2000. So every statue that burns a member enters combat with
// it, and an unattackable, rooted creature in an instance never leaves: the bot
// stays combat-flagged long after the hall (live: refs held from 130-240yd), the
// rest gates never let a healer drink, and the DC driver goes blind (combat with
// no attackers). As a side effect the IP statue stops firing once it is in
// combat, because its only cast is an out-of-combat event.
//
// Put the stock flag back on the live creature and end whatever combat it already
// holds. Both entries, in case a data set restores the stock one without the
// flag. Per-update rather than on add-to-world so a respawn (UpdateEntry resets
// the flag from the template) and a statue spawned before the module came up are
// covered too; past the first update it costs a map compare.
class DungeonClearIronHallGuardianScript : public AllCreatureScript
{
public:
    DungeonClearIronHallGuardianScript() : AllCreatureScript("DungeonClearIronHallGuardianScript") {}

    void OnAllCreatureUpdate(Creature* creature, uint32 /*diff*/) override
    {
        if (!creature || creature->GetMapId() != DcBlackrockDepths::MAP_ID)
            return;
        uint32 const entry = creature->GetEntry();
        if (entry != DcBlackrockDepths::NPC_IRONHAND_GUARDIAN &&
            entry != DcBlackrockDepths::NPC_IRONHAND_GUARDIAN_IP)
            return;
        if (creature->IsCombatDisallowed() || !DcModule::IsEnabled())
            return;

        bool const wasInCombat = creature->IsInCombat();
        creature->SetIsCombatDisallowed(true);
        creature->GetCombatManager().EndAllCombat();
        LOG_INFO("playerbots.dungeonclear",
                 "[DC] Ironhand Guardian {} (entry {}) set CANNOT_ENTER_COMBAT{} "
                 "(IP 108982 data lost stock 8982's flags_extra 0x2000)",
                 creature->GetGUID().ToString(), entry,
                 wasInCombat ? ", its combat ended" : "");
    }
};

// WORKAROUND for the Sunken Temple (map 109) Shade of Eranikus event holding the
// party in combat forever — the same class of bug as the Zul'Farrak stray-summon
// hook above, and likewise unfixable for us in core. instance_sunken_temple.cpp's
// SetData(DATA_ERANIKUS_FIGHT) throws EVERY loaded dragonkin in the temple into
// combat with the whole zone via Creature::SetInCombatWithZone(). The scattered
// ones that can't path to the party never reach it and never trip their home
// leash, so once the Shade is dead they keep a combat reference on every party
// member indefinitely — killing the adds that DID reach the party never clears the
// stranded ones, and the DungeonClear run then freezes on its "party not ready /
// resting" gate. The core instance script never resets these minions on the
// Shade's own death (its OnUnitDeath handles only Jammal'an), and we can't patch
// core, so do that cleanup here: when the Shade of Eranikus dies, evade every
// still-stranded awakened dragonkin so the party drops combat and the run
// continues. Scoped strictly to the Shade's death on map 109; universal (helps
// real players too), not gated on DungeonClear.
class DungeonClearEranikusCombatReleaseScript : public UnitScript
{
public:
    DungeonClearEranikusCombatReleaseScript()
        : UnitScript("DungeonClearEranikusCombatReleaseScript", true, {
            UNITHOOK_ON_UNIT_DEATH
        }) {}

    void OnUnitDeath(Unit* unit, Unit* /*killer*/) override
    {
        if (!DcModule::IsEnabled())
            return;

        constexpr uint32 NPC_SHADE_OF_ERANIKUS = 5709;
        constexpr uint32 MAP_SUNKEN_TEMPLE = 109;
        if (!unit || !unit->IsCreature() || unit->GetEntry() != NPC_SHADE_OF_ERANIKUS)
            return;
        if (unit->GetMapId() != MAP_SUNKEN_TEMPLE)
            return;

        // Sweep the temple around the Shade's corpse for the awakened dragonkin.
        // The radius spans the inner sanctum plus the surrounding ring where the
        // SetInCombatWithZone'd dragonkin patrol or strand; the grid visitor is
        // 2D-cell based so it returns them across the event's vertical levels too.
        // One-shot on a boss death, so the broad sweep is cheap.
        constexpr float SWEEP = 400.0f;
        std::list<Creature*> nearby;
        Acore::AnyUnitInObjectRangeCheck check(unit, SWEEP);
        Acore::CreatureListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(unit, nearby, check);
        Cell::VisitObjects(unit, searcher, SWEEP);

        uint32 released = 0;
        for (Creature* c : nearby)
        {
            if (!c || c == unit || !c->IsAlive() || !c->IsInCombat())
                continue;
            if (c->GetCreatureType() != CREATURE_TYPE_DRAGONKIN)
                continue;
            if (c->GetEntry() == NPC_SHADE_OF_ERANIKUS)
                continue;  // the Shade itself / any second copy — never our target
            if (CreatureAI* ai = c->AI())
            {
                ai->EnterEvadeMode();
                ++released;
            }
        }

        if (released)
            LOG_INFO("playerbots.dungeonclear",
                     "[DC] Shade of Eranikus died — evaded {} stranded awakened "
                     "dragonkin to release the party from combat "
                     "(SetInCombatWithZone workaround).", released);
    }
};

void AddSC_dungeon_clear_module()
{
    new DungeonClearRegistrarWorldScript();
    new DungeonClearLoginPlayerScript();
    new DungeonClearTestRunLootScript();
    new DungeonClearPullBrakeScript();
    new DungeonClearLateJoinerScript();
    // Opening half only — the End script registers on the first world tick so
    // it sorts after playerbots' AI-update hook (see the ordering contract).
    new DungeonClearSpectatorMoverBeginScript();
    new DungeonClearSpectatorPlayerScript();
    new DungeonClearSpectatorDeathGuardScript();
    new DungeonClearLeaderFirstHitScript();
    new DungeonClearReaperScript();
    new DungeonClearZfMovementScript();
    new DungeonClearZfTempleScript();
    new DungeonClearZfStraySummonScript();
    new DungeonClearStratFallenCritterScript();
    new DungeonClearIronHallGuardianScript();
    new DungeonClearEranikusCombatReleaseScript();

    // `.dc test` harness: receive each changed STATUS frame for the monitored
    // tank (addon messages only reach real players in the bot's group, and the
    // test-run GM deliberately isn't one). Registered here, once, before any
    // run can exist.
    DcStatusPublisher::SetStatusObserver(
        [](ObjectGuid tank, std::string const& payload)
        {
            DcTestRunManager::Instance().OnStatusPayload(tank, payload);
        });
}
