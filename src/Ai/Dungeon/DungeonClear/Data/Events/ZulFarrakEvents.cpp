/*
 * Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3 license, you may redistribute it
 * and/or modify it under version 3 of the License, or (at your option), any later version.
 */

#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonEventTables.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/DungeonRosterBuilders.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/ZulFarrakRamp.h"
#include "Ai/Dungeon/DungeonClear/Data/Events/ZulFarrakTemple.h"
#include "Ai/Dungeon/DungeonClear/Util/DcLeaderSignal.h"
#include "Ai/Dungeon/DungeonClear/Util/DcRun.h"
#include "Ai/Dungeon/DungeonClear/Util/DungeonEventExecutor.h"

#include "AbstractFollower.h"
#include "CharmInfo.h"
#include "CombatManager.h"
#include "Creature.h"
#include "InstanceScript.h"
#include "Map.h"
#include "MotionMaster.h"
#include "MovementGenerator.h"
#include "Spell.h"
#include "TemporarySummon.h"
#include "WorldSession.h"
#include "Player.h"
#include "Playerbots.h"

// --- ZulFarrak (map 209) — the TEMPLE (pyramid) event --------------------
// The scripted set-piece between Witch Doctor Zum'rah and the final boss Chief
// Ukorz Sandscalp. Verified from the core scripts (instance_zulfarrak.cpp /
// zulfarrak.cpp): the door to Ukorz stays sealed until the party plays this out,
// so without it the tank bee-lines to Ukorz, hits the closed door and stalls.
//
// The event is ONE persistent anchored step list (eventId 1) tied to the temple
// objective anchor (BossRosterRegistry, at the Sandfury Executioner's spot atop
// the great staircase, ordered at Ukorz's bit 7 so the tank goes up FIRST). It is
// Persistent + the at-objective trigger is sticky, so the SAME progress survives
// the many wave/boss fights (each a >1s gap on the combat engine that would
// otherwise rewind the chain) and the tank may roam far from the anchor — down
// the stairs to the bosses and back to the NPCs — while the event drives.
//
// The scripted phases (instance DATA_PYRAMID), all driven by the steps below:
//   1. Kill the Sandfury Executioner (7274) guarding the summit, then open a
//      Troll Cage (GO 141070-141074). Using one cage (go->Use cheats the lock —
//      no key needed) fires go_troll_cageAI::GossipHello, which frees Bly's band
//      (passive in cages) and starts the assault.
//   2. The cages / executioner sit BACK from the staircase, but the waves charge
//      UP the ramp and hit the freed NPC crew (who stage at the ramp head) first —
//      if the party loiters at the summit it never aggros the waves and the NPCs
//      die. So we move forward onto the ramp head (the crew's staging line,
//      verified from initBlyCrewMember) and hold there to tank the waves off the
//      NPCs.
//   3. Wave 3 spawns at the BOTTOM of the stairs together with the temple bosses
//      Nekrum Gutchewer (7796) and Shadowpriest Sezz'ziz (7275); the NPC crew
//      moves down to engage. We descend (engage steps drive the long walk-in) and
//      help kill them.
//   4. With the trolls dead the crew settles at the bottom. We talk to the goblin
//      Weegli Blastfuse (7607) FIRST — his gossip sends him to blow open the door
//      to Ukorz — then dwell ~10s before provoking Bly. (Per live experience: a
//      ~10s gap is enough; Bly's faction-flip of the crew only fires ~10s after
//      HIS gossip, by which point Weegli is well clear, so the door still opens. A
//      full wait-for-Weegli-despawn is unnecessary.)
//   5. Then talk to Sergeant Bly (7604, human) — his band turns hostile; killing
//      Bly ends the event (DATA_PYRAMID = DONE, door to Ukorz open). The clear
//      then latches the objective and proceeds to Chief Ukorz naturally.
//
// Gossip uses the executor's opcode-forgery path (proven on Shadowfang Keep), and
// the engage steps reuse the normal engage pipeline (long-range path + combat +
// follower assist) so the party fights alongside the NPC helpers.

namespace
{
    constexpr uint32 ZF_EXECUTIONER = 7274;
    // Any one cage starts the event; 141073 sits ~9yd off the objective anchor.
    constexpr uint32 ZF_TROLL_CAGE = 141073;
    constexpr uint32 ZF_BLY = 7604;      // human — final fight ends the event

    // Where to hold during the waves: PARTWAY DOWN the ramp, clearly IN FRONT of
    // Bly's crew (they stage at the head, ~y1263 z41.5), facing the waves coming
    // up the stairs. This is essential — the party does NOT auto-assist the NPCs,
    // so unless a party member takes the first aggro nobody engages and the crew
    // dies. Sitting down-ramp of the crew puts the tank in the waves' path so it
    // grabs them first. Coords interpolate the staircase (head y1263/z41.5 ->
    // bottom y1228/z~10, verified from initBlyCrewMember + the PRE_WAVE_3 NPC
    // moves); a generous arrive radius tolerates the per-step z of the stairs.
    constexpr float ZF_RAMP_X = 1886.0f;
    constexpr float ZF_RAMP_Y = 1250.0f;
    constexpr float ZF_RAMP_Z = 30.0f;

    // The wave sequence (cages open -> wave 3 / bosses spawn) runs several
    // minutes; a generous timeout keeps the long survive-the-waves wait from
    // escalating to a stall. The NPC gossips / door-blow likewise take a while.
    constexpr uint32 ZF_WAVES_TIMEOUT = 900000;  // 15 min
    constexpr uint32 ZF_NPC_TIMEOUT = 180000;    // 3 min

    // Lead time between gossiping Weegli (door) and Bly (fight) — enough that
    // Bly's faction-flip of the crew can't catch Weegli mid-walk (live-verified).
    constexpr uint32 ZF_WEEGLI_LEAD_MS = 10000;  // 10 s

    // --- The Sacred Pool (Gahz'rilla gong) — the OPTIONAL final boss --------
    // The Gong of Zul'Farrak (GO 141832) sits by the sacred pool near the
    // entrance. USING it (GameObject::Use -> SmartGameObjectAI GOSSIP_HELLO with
    // reportUse=false, which the gong's filter==1 passes) summons Gahz'rilla
    // (7273) from the pool, gated by the smart event's condition instance
    // GetData(1)==0 and its NOT_REPEATABLE flag — so it fires exactly once on a
    // fresh instance. No Mallet of Zul'Farrak is needed: go->Use() runs the
    // GossipHello BEFORE the GOOBER lock check (lock 99 / LockType 14), exactly
    // as the troll cage above and the Razorfen Downs gong cheat their locks.
    //
    // Gahz'rilla emerges (a brief non-attackable scripted walk via its own
    // SmartAI) but does NOT auto-aggro the party, so we must PULL it. On its
    // death the encounter mask records the kill. Wait for the walk to finish
    // before engaging or the tank can follow it into the pool.
    constexpr uint32 ZF_GONG = 141832;        // Gong of Zul'Farrak — summons Gahz'rilla
    constexpr uint32 ZF_GAHZRILLA = 7273;     // the summoned pool boss
    // Comfortably covers the objective anchor's arrive radius so a tank parked at
    // the edge of the pool still finds the gong and HopTos the last yards.
    constexpr float ZF_GONG_SEARCH = 30.0f;
    // Gahz'rilla's emerge-from-pool walk takes a few seconds; a generous wait
    // bridges the summon delay without escalating to a stall.
    constexpr uint32 ZF_GAHZRILLA_SPAWN_TIMEOUT = 60000;  // 1 min

    // --- Witch Doctor Zum'rah — the area-trigger wake-up ------------------
    // Zum'rah (7271) is a normal roster boss (order key 3), but he spawns FRIENDLY:
    // creature_template faction 35, no NOT_SELECTABLE / IMMUNE_TO_PC flag. He turns
    // hostile only when a party member crosses area trigger 962 (3yd off his spawn),
    // whose SmartAI row sets his faction to 37. That row runs off CMSG_AREATRIGGER,
    // which bots never send for a non-teleport trigger — so with a human in the party
    // he flips as a side effect of the human walking in, and in an all-bot party
    // (every `dc test` run) he never does. The engage gate is attackability-blind
    // (GetLiveBoss only asks IsAlive), so the tank walks up to a friendly Zum'rah and
    // the run deadlocks on him forever with no stall message.
    //
    // A conditional event fixes it entirely module-side: hook 5 (WakeZumrah) sets the
    // faction the trigger's SmartAI row would have set. An earlier attempt forged the
    // CMSG_AREATRIGGER packet instead, to run the genuine script — it did not work in
    // a live all-bot run, so the packet path (and the MoveTo onto the trigger centre
    // that existed only to satisfy the core's range check) is gone. See
    // ObjectiveHookRegistry for the full reasoning.
    //
    // Travel to him is NOT this event's job — he is a roster boss, so boss-nav
    // delivers the tank; the scan range below both gates the event on the party
    // having arrived and doubles as this conditional's proximity check (it has no
    // arrival step, so it is listed in the integrity test's near-gated whitelist).
    //
    // REPEATABLE, like the Razorfen Downs gong: a wipe runs his "On Reset - Restore
    // faction" row, putting him back to 35, and a one-shot latch would leave the
    // second attempt deadlocked exactly as before. The condition ends the loop by
    // itself the moment he is hostile (or dead), so the repeat is self-limiting.
    constexpr uint32 ZF_ZUMRAH = 7271;
    // Comfortably beyond boss engage range so the event fires as soon as boss-nav
    // parks the tank at him, before the engage loop settles into its deadlock —
    // but near enough that it can never fire from across the dungeon.
    constexpr float ZF_ZUMRAH_SCAN = 60.0f;
    constexpr uint32 ZF_ZUMRAH_FACTION_FRIENDLY = 35;  // creature_template default
    constexpr uint32 ZF_HOOK_WAKE_ZUMRAH = 5;  // ObjectiveHookRegistry id

    bool ZfZumrahAsleep(Player* bot, AiObjectContext* context);

    bool Escorting(Player* bot, Unit* weegli)
    {
        if (!bot || !bot->IsInWorld() || bot->GetMap() != weegli->GetMap() || bot->IsCharmed())
            return false;
        PlayerbotAI* ai = GET_PLAYERBOT_AI(bot);
        if (!ai || ai->GetMaster() == bot)
            return false;
        Player* owner = DcLeaderSignal::FindRunOwner(bot);
        return owner && owner->IsInWorld() && owner->GetMap() == bot->GetMap() && owner->IsInSameRaidWith(bot) &&
               DcZulFarrakTemple::ActiveStep(owner);
    }

    bool IsEscaping(Unit* weegli)
    {
        InstanceScript* instance = weegli->GetInstanceScript();
        return weegli->GetFaction() == DcZulFarrakTemple::EscapeFaction && instance &&
               instance->GetData(DcZulFarrakTemple::EndDoor) != NOT_STARTED;
    }

    // End only this unit's link to Weegli, not the fight with Bly or any
    // other player's combat. Never stop Weegli's own scripted movement.
    bool DropAttack(Unit* unit, Creature* weegli)
    {
        if (Spell* shot = unit->GetCurrentSpell(CURRENT_AUTOREPEAT_SPELL);
            shot && shot->m_targets.GetUnitTargetGUID() == weegli->GetGUID())
            unit->InterruptSpell(CURRENT_AUTOREPEAT_SPELL);
        bool const attacking = unit->GetVictim() == weegli;
        if (attacking)
            unit->AttackStop();

        MotionMaster* motion = unit->GetMotionMaster();
        MovementGenerator* active = motion->GetMotionSlot(MOTION_SLOT_ACTIVE);
        auto const* chase = active && active->GetMovementGeneratorType() == CHASE_MOTION_TYPE
            ? dynamic_cast<AbstractFollower const*>(active) : nullptr;
        if (chase && chase->GetTarget() == weegli)
        {
            motion->MovementExpiredOnSlot(MOTION_SLOT_ACTIVE, false);
            if (!motion->GetMotionSlot(MOTION_SLOT_CONTROLLED) && !unit->IsFalling())
                unit->StopMoving();
        }
        auto const& refs = unit->GetCombatManager().GetPvECombatRefs();
        if (auto it = refs.find(weegli->GetGUID()); it != refs.end())
            it->second->EndCombat();
        return attacking;
    }
}

EventStep const* DcZulFarrakTemple::ActiveStep(Player* owner)
{
    PlayerbotAI* ai = GET_PLAYERBOT_AI(owner);
    if (!ai)
        return nullptr;
    AiObjectContext* ctx = ai->GetAiObjectContext();
    auto const& run = DcRun::Of(ctx);
    if (!run.enabled || run.paused)
        return nullptr;

    auto const& progress = ctx->GetValue<DungeonEventProgress&>(DcKey::EventProgress)->Get();
    auto const next = ctx->GetValue<std::optional<DungeonBossInfo>>(DcKey::NextDungeonBoss)->Get();
    return ResolveStep(progress, owner->GetInstanceId(), next ? &*next : nullptr);
}

EventStep const* DcZulFarrakTemple::ResolveStep(DungeonEventProgress const& progress, uint32 instanceId,
                                                DungeonBossInfo const* next)
{
    using DcZulFarrakRamp::EventId;
    using DcZulFarrakRamp::MapId;
    // Skip changes the objective immediately but may leave the last step
    // stamped in event progress until the next event begins.
    if (progress.eventId != EventId || progress.instanceId != instanceId || !next ||
        next->kind != DungeonAnchorKind::Objective || next->mapId != MapId || next->eventId != EventId)
        return nullptr;
    DungeonEvent const* event = DungeonEventRegistry::Find(MapId, EventId);
    return event && progress.stepIndex < event->steps.size() ? &event->steps[progress.stepIndex] : nullptr;
}

void DcZulFarrakTemple::ReleaseWeegli(Player* bot)
{
    InstanceScript* instance = bot->GetInstanceScript();
    if (!instance || instance->GetData(EndDoor) == NOT_STARTED)
        return;

    Creature* weegli = bot->GetMap()->GetCreature(instance->GetGuidData(Weegli));
    if (!weegli || !weegli->IsAlive() || !IsEscaping(weegli) || !Escorting(bot, weegli))
        return;

    auto* current = GET_PLAYERBOT_AI(bot)->GetAiObjectContext()->GetValue<Unit*>(DcKey::Stock::CurrentTarget);
    if (current->Get() == weegli)
        current->Set(nullptr);
    if (bot->GetTarget() == weegli->GetGUID())
        bot->SetSelection(ObjectGuid::Empty);
    DropAttack(bot, weegli);

    // GetPet alone misses controllable temporary summons. Use the core's
    // single-guardian command so no unrelated controlled unit is recalled.
    if (Guardian* pet = bot->GetGuardianPet(); pet && DropAttack(pet, weegli) && !pet->GetVictim() &&
        pet->GetCharmInfo() && !pet->GetMotionMaster()->GetMotionSlot(MOTION_SLOT_CONTROLLED))
        bot->GetSession()->HandlePetActionHelper(pet, pet->GetGUID(), COMMAND_FOLLOW, ACT_COMMAND, ObjectGuid::Empty);
}

void DcZulFarrakTemple::OnDamage(Unit* attacker, Unit* victim, uint32& damage)
{
    if (victim->GetEntry() == Weegli)
    {
        // An area effect or a pet's in-flight attack can still hit the
        // passive goblin after the door run starts.
        Player* bot = attacker->GetCharmerOrOwnerPlayerOrPlayerItself();
        if (IsEscaping(victim) && Escorting(bot, victim))
            damage = 0;
        return;
    }

    // Match Unit::DealDamage: these hits count toward the party's share.
    if (attacker->IsControlledByPlayer() || attacker->IsCreatedByPlayer())
        return;
    Creature* boss = victim->ToCreature();
    if (!boss || boss->IsDamageEnoughForLootingAndReward())
        return;
    uint32 const limited = LimitNpcDamage(boss->GetHealth(), damage, boss->GetPlayerDamageReq());
    if (limited == damage)
        return;

    // Bly's crew and land mines can otherwise take both bosses below the
    // damage still required from players. Don't keep a boss alive on a wipe.
    for (auto const& ref : boss->GetMap()->GetPlayers())
    {
        Player* member = ref.GetSource();
        if (!member || !member->IsAlive() || !member->IsInWorld() || !GET_PLAYERBOT_AI(member))
            continue;
        // The tank owns the event even if a surviving follower finishes it.
        Player* owner = DcLeaderSignal::FindRunOwner(member);
        if (owner && owner->IsInWorld() && owner->GetMap() == boss->GetMap() &&
            owner->IsInSameRaidWith(member) && ActiveStep(owner))
        {
            damage = limited;
            return;
        }
    }
}

void RegisterZulFarrakEvents(std::vector<DungeonEvent>& out)
{
    out.push_back(EventBuilder(DcZulFarrakRamp::MapId, DcZulFarrakRamp::EventId, "Temple (Executioner / Bly's Band event)")
                      .Anchored(7)
                      .Persistent()
                      // 1. Clear the summit guard, then crack a cage to begin.
                      .KillCreatureEngage(ZF_EXECUTIONER)
                      .UseGO(ZF_TROLL_CAGE, /*searchRadius*/ 25.0f)
                      // 2. GARRISON down the ramp, IN FRONT of the NPC crew, so the
                      //    tank takes the waves' first aggro (the party doesn't
                      //    auto-assist the NPCs) AND returns to this spot between
                      //    waves instead of resting wherever the last fight ended —
                      //    down on the wave spawn, where the next wave spawns on top
                      //    of the party. Holds here until the instance reaches
                      //    PRE_WAVE_3: both bosses spawn five seconds before the
                      //    crew descends. Release on phase, not "boss alive", so
                      //    continuous combat can't strand us after both kills.
                      .MoveToHoldUntilInstanceData(ZF_RAMP_X, ZF_RAMP_Y, ZF_RAMP_Z, /*radius*/ 10.0f,
                                                   DcZulFarrakRamp::PyramidDataId, DcZulFarrakRamp::ReleasePhase)
                          .Timeout(ZF_WAVES_TIMEOUT)
                      // 3. Descend and help the crew kill the temple bosses.
                      .KillCreatureEngage(DcZulFarrakTemple::Nekrum, /*count*/ 1, /*searchRadius*/ 250.0f)
                      .KillCreatureEngage(DcZulFarrakTemple::Sezziz, /*count*/ 1, /*searchRadius*/ 250.0f)
                      // 4. Goblin FIRST — opens the door — then a short dwell so
                      //    Bly's later faction-flip can't catch Weegli mid-walk.
                      //    WaitTargetStill: the crew's gossip is offered while they
                      //    are still walking DOWN to the temple floor — wait until
                      //    Weegli settles at his final spot before talking, or he is
                      //    interrupted mid-descent. SkipIfTargetMissing: if Weegli
                      //    died the boss is unreachable, but don't deadlock — skip
                      //    and still take Bly (the human can re-open / `dc skip`).
                      .Gossip(DcZulFarrakTemple::Weegli, /*option*/ 0, /*searchRadius*/ 40.0f)
                          .Timeout(ZF_NPC_TIMEOUT).WaitTargetStill().SkipIfTargetMissing()
                      .Wait(ZF_WEEGLI_LEAD_MS)
                      // 5. Human — starts the fight; killing Bly ends the event.
                      //    WaitTargetStill so we don't provoke Bly mid-descent;
                      //    SkipIfTargetMissing on the gossip + the engage gate's
                      //    own dead-check mean a dead Bly just completes the event
                      //    (all helpers gone => the clear continues to Ukorz).
                      // A party pulled away by the escaping goblin can be
                      // beyond the usual approach radius, but Bly is still alive.
                      .Gossip(ZF_BLY, /*option*/ 0, /*searchRadius*/ 250.0f)
                          .Timeout(ZF_NPC_TIMEOUT).WaitTargetStill().SkipIfTargetMissing()
                      .KillCreatureEngage(ZF_BLY, /*count*/ 1, /*searchRadius*/ 80.0f)
                      .Build());

    // The Sacred Pool (Gahz'rilla), ordered LAST (objective at encounterIndex 8,
    // after Chief Ukorz's bit 7 — see BossRosterRegistry). Boss-nav travels the
    // tank to the gong anchor, then this anchored event rings the gong and kills
    // the summoned boss. Persistent so the kill (a >1s combat tick-gap on the
    // engine) doesn't rewind the step list; WaitForSpawn is essential between the
    // ring and the kill, or KillCreatureEngage would read "no live Gahz'rilla"
    // before the summon and false-complete.
    out.push_back(EventBuilder(209, 2, "Sacred Pool (Gahz'rilla)")
                      .Anchored(8)
                      .Persistent()
                      .UseGO(ZF_GONG, ZF_GONG_SEARCH)
                      .WaitForAttackableSpawn(ZF_GAHZRILLA, ZF_GAHZRILLA_SPAWN_TIMEOUT)
                      .KillCreatureEngage(ZF_GAHZRILLA, /*count*/ 1, /*searchRadius*/ 100.0f)
                          .EngageOnlyWhenActive()
                      .Build());

    // Wake Zum'rah: flip him hostile once the party reaches him, so he fights an
    // all-bot party the same way he fights a human who walked in. Folded under
    // Zum'rah in the panel — it is his pull, not a step of its own.
    out.push_back(EventBuilder(209, 3, "Wake Witch Doctor Zum'rah")
                      .Conditional(&ZfZumrahAsleep)
                      .Repeatable()
                      .PanelBeforeBoss(ZF_ZUMRAH)
                      .Custom(ZF_HOOK_WAKE_ZUMRAH)
                      .Build());
}

// --- the wake-up gate (event 3, repeatable) ------------------------------
// DUE while Zum'rah is alive, within scan range, and still carrying his spawn
// faction. Reads false the instant the flip lands (the boss flow takes him from
// there) and once he is dead or out of range, so the repeat can never spin: the
// only state that keeps it true is the exact deadlock it fixes.
//
// Tests faction 35 DIRECTLY rather than asking IsValidAttackTarget. The first
// version used the latter and the live run never woke him — with no log we could
// not tell whether the predicate or the packet was at fault, so this reads the
// one value the whole bug is about, which is also the value the hook writes.
namespace
{
    bool ZfZumrahAsleep(Player* bot, AiObjectContext* /*context*/)
    {
        Creature* zumrah = bot->FindNearestCreature(ZF_ZUMRAH, ZF_ZUMRAH_SCAN);
        if (!zumrah || !zumrah->IsAlive())
            return false;

        // Still on his spawn faction => nobody has tripped area trigger 962.
        return zumrah->GetFaction() == ZF_ZUMRAH_FACTION_FRIENDLY;
    }
}

// --- roster patch (relocated from BossRosterRegistry) --------------------
void RegisterZulFarrakRoster(std::vector<BossRosterPatch>& t)
{
    using namespace DcRoster;

    // --- ZulFarrak (map 209) -------------------------------------
    // ORDER FIX. The DBC encounter order does NOT match the travel path:
    // Hydromancer Velratha carries bit 0, so the auto path sent the tank
    // straight to the far sacred pool FIRST, before anything else. The
    // sensible (and Blizzard-intended) clear sweeps the dungeon front to
    // back and saves the pool for last:
    //   1. Theka the Martyr      (DBC bit 3)
    //   2. Antu'sul              (DBC bit 2)
    //   3. Witch Doctor Zum'rah  (DBC bit 4)
    //   4. Temple Summit         (objective — the Executioner event)
    //   5. Chief Ukorz Sandscalp (DBC bit 7 — opens after the event)
    //   6. Hydromancer Velratha  (DBC bit 0 — at the sacred pool)
    //   7. Sacred Pool           (objective — the Gahz'rilla gong)
    // Reorder the five auto-derived bosses in place (orderOverride keys
    // 1..6 on a contiguous scale shared with the two objectives) so each
    // sorts into its path slot while its real DBC kill-bit is untouched.
    //
    // The temple event (Executioner / Bly's Band) at the top of the great
    // staircase opens the door to Chief Ukorz; the tank must trigger it
    // before heading to Ukorz or it bee-lines into his closed door and
    // stalls. The Temple Summit objective (key 4) sits just before Ukorz
    // (key 5). eventId 1 is the full PERSISTENT temple step list (see
    // ZulFarrakEvents.cpp): kill the executioner, crack a cage, survive
    // the waves, descend to help kill the temple bosses, gossip Weegli
    // (door) and Bly (final fight). Only when Bly dies does the event
    // complete and latch this objective, after which the clear proceeds
    // to Ukorz with the door open.
    {
        BossRosterPatch p;
        p.mapId = 209;
        p.reorder = {
            { 7272, 1 },  // Theka the Martyr      (DBC bit 3)
            { 8127, 2 },  // Antu'sul              (DBC bit 2)
            { 7271, 3 },  // Witch Doctor Zum'rah  (DBC bit 4)
            { 7267, 5 },  // Chief Ukorz Sandscalp (DBC bit 7)
            { 7795, 6 },  // Hydromancer Velratha  (DBC bit 0)
        };
        p.add = {
            MakeObjective(OBJ(1), /*encounterIndex*/ 7, 209,
                          "Temple Summit (Executioner event)",
                          1886.8f, 1289.9f, 46.0f,
                          /*arriveRadius*/ 12.0f, /*gateEntry*/ 0,
                          /*hook*/ 0, /*eventId*/ 1, /*orderOverride*/ 4),
            // The optional Gahz'rilla gong, ordered LAST (key 7): the
            // strictly-ordinal picker only routes the tank to the sacred
            // pool once every real boss is dead. Anchor sits ON the gong
            // (GO 141832 spawn coords) so boss-nav delivers the tank right
            // to it; eventId 2 (see ZulFarrakEvents.cpp) rings it and kills
            // the summoned boss. gateEntry 0: the event owns completion
            // (Gahz'rilla dead), not "boss alive".
            MakeObjective(OBJ(2), /*encounterIndex*/ 8, 209,
                          "Sacred Pool (Gahz'rilla gong)",
                          1650.91f, 1171.88f, 10.901f,
                          /*arriveRadius*/ 12.0f, /*gateEntry*/ 0,
                          /*hook*/ 0, /*eventId*/ 2, /*orderOverride*/ 7),
        };
        // Gahz'rilla's DBC bit is 1, not the gong's ordering index (8).
        // Don't ring the one-shot gong again after a kill or on re-entry.
        p.add.back().objectiveKillMask = 1u << 1;
        p.add.back().summonedBossEntry = ZF_GAHZRILLA;
        t.push_back(std::move(p));
    }
}
