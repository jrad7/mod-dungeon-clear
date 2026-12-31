# Pull Lab

A rig that puts the pull pipeline into a chosen situation — a real pack in a real
instance, a chosen party, optional faults at chosen moments — runs it for a
minute, and scores it automatically. A fix is proven against the whole failure
catalogue before it merges, instead of one live dungeon run at a time.

The Lab runs inside the worldserver against the real code: DC's actions and
triggers, stock playerbots arbitration, core aggro/threat/call-for-help, VMAP
line of sight, SmartAI. Nothing is modelled. (The offline Sim is a later phase.)

## Commands

```
.dc lab list [glob]                      scenarios under lab/scenarios (with known failures)
.dc lab show <id>                        what a scenario stages
.dc lab run <id> [seed=N] [repeat=N] [sweep=all|phases|events]
.dc lab batch <glob> [repeat=N]          e.g. `.dc lab batch museum/*`
.dc lab status | stop
.dc test start <dungeon> ... trace=1     record + score an ordinary test run too
```

Runs are queued by party key (map, difficulty, comp, level, gear, human slot).
Up to `DungeonClear.Lab.MaxParties` (default 15, max 20) warm parties drain the
queues in parallel; each is a normal test-run party that re-stages its own
instance between runs instead of re-provisioning.

## What a run does

1. **Staging**: `dc off`, the party healed, revived, cooldowns reset, and placed
   at `party.start` in a small formation with seeded jitter. Every hostile
   creature the scenario does not keep is hidden. It is phased out and set
   passive, which needs no DB write and can be reversed. Kept spawns are revived
   or reset at home. A creature whose grid loads later is hidden the moment it
   enters the world.
2. **Starting**: settings overrides, then the pull setting, then `dc on`. Every
   roster boss except `geometry.objective` is skipped, so DC routes toward the
   objective and pulls whatever stands on that route. With
   `party.seedTarget: true`, the pull latch is pinned on the target pack.
3. **Running**: the LabTrace recorder samples every 250 ms. It also takes the
   pull-phase, verdict and passive taps, damage and engage hooks, and every
   executed playerbots action. The run ends on the goal (every goal-pack mob
   dead), a wipe, the timeout, or DC switching itself off.
4. **Scoring**: the ten oracles (O1–O10) produce a verdict
   (`pass` / `fail` / `expected-fail` / `unexpected-pass`), written to:
   - one record per run in `dc_labruns.jsonl`;
   - the trace in `lab_traces/<lr-id>.jsonl`;
   - one chat line to the issuer, and a matrix when the batch ends.

### Starting at a decision

Omit `combatStart` for normal navigation. To skip the approach, supply the exact
`party` positions `[x,y,z,facing]` in slot order. `healthPct` and `manaPct`
are optional arrays in the same order (default full, zero mana allowed; not
rage or energy). Use distinct kept native spawns in `engaged` and `idle`.
Each engaged actor takes `spawn`, `pos`, optional `healthPct`, and optional
`threat` in slot order. One slot must have the unique highest threat; it gets
the initial victim. Default: 250 on the tank only. Positive tank threat on
any engaged mob starts the fight with the tank's release delay already
elapsed. O2 exempts only the mobs with that threat (`combatStartLead`),
not other staged mobs or new pulls. `firstDmg` still records actual hits.
`engaged: []` with at least one idle spawn starts before contact.
Idle spawns must be at home. No puppet or `seedTarget`.
Read `combatStartParty`, `combatStartThreat` and
`combatStartRelease` to check the resulting state; gear, cooldown history and
old AI orders are not replayed.

For an assisted movement comparison, add `combatStart.approach`, e.g.
`[{"slot":1,"durationMs":1100,"path":[[1618.1254,864.7098,9.813212]]}]`.
Each listed slot follows one recorded ground path from its staged position
(omit the origin, 1–128 points, constant speed, at most 10 seconds). Only
those slots withhold engine actions, **including heals**, until their own
spline finishes. Other bots, enemies, combat and the clock run normally.
Compare `approachLaunch`, `approachSample`, `approachContact`, `approachVeto`
and `approachHandback` with the actual engage events. A join before handback
is assisted, not evidence the bot chose that move. An interrupted path is an
error, not a successful replay. See `calibration/outside-adds/zf-theka-direct`
and `zf-theka-flee` for a paired example.

Keep the party, seed and `combatStart` the same across a comparison, changing
only `approach`. Omit it for normal AI or supply the selected paths for
forced playback. A path bypasses the bot's movement decisions; it cannot
tell you whether the bot would have chosen that route.

`tools/lab_trace.py TRACE` shows the launch, handback, first
bystander contact and timing against the staged enemies. Negative deltas
mean engagement came before a `creatureDeath` hook. The older
`death` edge is a sampled absence (nominally every 250 ms, including
despawns), not an exact kill timestamp. Overlapping time windows leave
the order unknown. Scenario pack labels are not DB links. Range, LOS,
nearest member, waypoint and hook victim describe conditions at engagement,
not whether proximity, assistance or a linked pack caused it. `--timeline`
includes the proposed points and action vetoes. A setup mismatch or
interrupted spline invalidates the replay, even if the pack died.

### Try the ZF pair without a server

Does the Witch Doctor join **during the priest's retreat**, or later?
From the module root, with Python 3.8+ and no packages:

```sh
python3 tools/lab_trace.py lab/samples/zf-theka-direct.jsonl
python3 tools/lab_trace.py lab/samples/zf-theka-flee.jsonl
python3 tools/lab_trace.py lab/samples/zf-theka-flee.jsonl --frame 0.676
python3 tools/test_lab_trace.py
```

Read `STAGED APPROACH`. Both runs started with 500 tank threat on the
Shadowcaster and an idle Witch Doctor. Times are from the live event hooks:

| Recording | First non-tank hit | Shadowcaster died | Witch Doctor engaged |
| --- | --- | --- | --- |
| `direct` (AI) | 0.230 s | 0.250 s | Warrior at 3.239 s |
| `flee` (prescribed) | 0.268 s | 0.270 s | Priest at 0.637 s |

The Witch Doctor engaged **after** the kill in both recordings. In `flee`
it joined during the retreat, before handback at 1.400 s. The 0.676 s
frame already shows the warrior as its victim. Use the engagement event,
not the next frame, to identify the first victim.

Add `--timeline` to inspect the held actions and 11 movement samples.
The last sample has `gap=0 finalized=true`. Spline elapsed time (1,101 ms)
and the recorder clock are different clocks. The tests check the recorded
positions against the single straight segment in the scenario.

These are anonymized excerpts from one live batch, not full runs for
rescoring. They retain the five bots, two relevant creatures, selected
frames and events. That batch still ran on to a later pack, so the
recordings do not end where the scenarios now do.

Both scenarios end once the Shadowcaster and the Witch Doctor are dead,
with a 55 s timeout. In three live pairs all six runs killed both with no
deaths in 6.2 to 10.0 s. O2 failed in the four runs where the Witch Doctor
joined on the priest: a DPS hit it 0.0 to 0.4 s after the tank's first
hit, inside the 1.5 s lead. That was every `flee` run and one `direct`
run. In the other two `direct` runs it joined on the warrior and O2
passed. Both scenarios record the early hit as an open known failure, so
a batch reports `expected-fail` (`x`), or `unexpected-pass` (`U`) for a
run without one. Successful playback alone is not a passing calibration.

To repeat in game, set `DungeonClear.Lab.MaxParties = 1` to reuse one
party and run the two scenarios together:

```text
.dc lab batch calibration/outside-adds/zf-theka-* seed=73184
```

Inspect each new `lab_traces/<lr-id>.jsonl` with the same viewer. Look for
no launch in `direct`, and a priest launch, finalized arrival and matching
handback in `flee`. The seed does not fix combat rolls or creature levels:
the Shadowcaster had 299/3,741 HP in `direct` and 288/3,603 HP in `flee`.
A different first victim does not by itself mean playback failed.

## Reading results

```
tools/dc_test_run.py lr-...            record, oracle verdicts, LAB log lines
tools/dc_test_run.py lb-...            the whole batch
tools/lab_trace.py lr-...              summary, pull timeline
tools/lab_trace.py lr-... --oracle O1  the violation + the frame it happened in
tools/lab_trace.py lr-... --actions Tank   executed-action stream (tick thieves)
tools/dc_analytics.py                  labruns + labrun_oracles tables
```

The oracles are pure over the trace, so an oracle change can be checked
against a whole recorded baseline without re-running anything:

```
clang++ -std=c++20 -O2 -I src t/LabRescore.cpp src/Lab/DcLab{Json,Trace,Oracles,Scenario}.cpp \
        src/TestRun/DcTestComp.cpp -o lab_rescore
./lab_rescore <data-dir>/lab_traces/lr-*.jsonl --scenario-dir lab/scenarios
```

## Oracles

| id | fails when |
|---|---|
| O1 | a mob on the party is unattended (nobody attacking, tank not near or closing) > 3 s (6 s parked ranged / LOS pull) |
| O2 | a non-tank follower hits or starts attacking a pull mob before the tank hit it + `PullPlayerReleaseDelay` |
| O3 | a held (passive/stay) follower loses > 30 % hp while not released |
| O4 | a DPS is idle (out of combat, or no damage) > 4 s while the tank has fought > 4 s |
| O5 | one executed action repeats > 8 s with no movement/target/cast/damage change (tick thief) |
| O6 | Forming > 9 s, Advancing > 20 s, Returning > 25 s, or Idle-in-combat under an Advanced verdict with no maneuver tick |
| O7 | engaged mobs exceed the governor's prediction by > 1; any outside-pack joiner (attributed: patrol / call-for-help / proximity) |
| O8 | > 3 verdict flips or > 5 movement reversals inside 10 s |
| O9 | (human scenarios) followers drawn to the human during the threat lead, tank parked on a far human, human fighting alone |
| O10 | goal pack alive at the end, any death, wipe |

Every threshold can be overridden per scenario under `expect.oracles`.
Examples: `"O7": {"joinersMax": 2}`, `"O1": {"unattendedS": 5}`. The keys are in
`DcLabOracles::ApplyOverrides`.

## Scenario files

`lab/scenarios/<group>/<name>.json`. The id is the path without `.json`.
`//` and `#` comments and trailing commas are allowed.

```jsonc
{
  "about": "what this reproduces",
  "geometry": { "map": 36, "dungeon": "deadmines", "heroic": false,
                "region": { "center": [x, y, z], "radius": 70 },
                "objective": 639 },               // roster boss DC routes toward (required for committed scenarios)
  "actors": {
    "native": { "packs": { "target": [spawnId, ...], "side": [...] },
                "keep": [spawnId, ...] },         // bare keep list = the "target" pack
    "synthetic": [ { "tag": "add1", "entry": 1708, "pos": [x, y, z, o], "spawn": "onInject" } ]
  },
  "party": { "comp": "warrior-tank,priest,mage,rogue,hunter", "level": 20,
             "start": [x, y, z, o], "react": "fast", "seedTarget": true,
             "human": { "slot": 4, "script": "humans/hunter-pulls-ahead" } },
  "settings": { "PullSetting": 2, "PullDynamicMaxLeeroyMobs": 5 },
  "injections": [ { "when": { "phaseEnter": "Returning", "delayMs": 400 },
                    "do": { "spawn": "add1", "aggro": "heal" } } ],
  "goal": { "kill": "pack:target", "timeoutS": 90 },
  "expect": { "oracles": { "O1": "pass", "O7": { "joinersMax": 1, "expect": "fail" } },
              "knownFailure": "open:#17" }
}
```

- **Comp tokens** have the form `class[-spec|-tank|-heal|-dps]`. A bare class
  takes the positional role: slot 0 tanks, slot 1 heals, the rest are DPS.
  Slot 0 must be the tank. An empty comp draws a seeded random one.
- **Expectations**:
  - `knownFailure: "open:<ref>"` marks a museum entry that is expected to fail
    today. A run that reproduces it is `expected-fail`; a run that no longer
    does is `unexpected-pass`, which means fixed and the entry needs updating.
  - `"fixed:<ref>"` entries must pass.
- **Native vs synthetic**: formations, waypoint patrols, SmartAI range mode and
  linked respawn only behave for real DB spawns, so keep those natively. Summons
  are only for "something aggroes now" injections.

### Injections: faults at chosen moments

Each injection is a `when` plus a `do`. Injections key on pull events, not wall
clock, so "an add aggroes the healer 400 ms after the drag-back starts" lands at
the same point of the pull on every run.

- **`when`**:
  - `{"atMs": N}`
  - `{"phaseEnter": "Forming|Advancing|Returning|Engage|Idle", "delayMs": N, "occurrence": K}`
  - `{"event": E, "delayMs": N}`, where `E` is one of `commit`, `aggroConfirmed`,
    `campReached`, `safetyRelease`, `followerReleased`, `verdict:Leeroy`,
    `verdict:Advanced`, `verdict:PatrolHold`, `tagCast` (= Advancing),
    `plant` (= campReached), `endCampFight`, `nextScoutStart`
  - `{"predicate": "<lhs> <op> <n>"}`, where `<lhs>` is one of `tankDistToCamp`,
    `tankHp`, `tankDistToPack`, `partyMinHp`, `elapsedS`, `packEngaged`
- **`do`** — `<ref>` below is a unit reference: `tank`, `heal`, `dps`,
  `dps2`, `slot:N`, `human`, `party`, `pack:<tag>`, a synthetic tag,
  `spawn:<spawnId>`, `pullTarget`, `nearest`, `nearestIdle`.

| `do` | effect |
|---|---|
| `{"spawn": "<tag>", "aggro": "<ref>"}` | summon a synthetic actor (registered in the trace), optionally engaging `<ref>` |
| `{"aggro": "<ref>", "on": "<ref>"}` | make existing mobs engage a party member |
| `{"startPatrol": "<ref>", "path": [[x,y,z],...]}` | walk mobs along a path (default: to the party start) |
| `{"forceCallForHelp": "<ref>", "radius": 15}` | `Creature::CallForHelp` now |
| `{"stun"\|"root"\|"fear"\|"daze": "<ref>", "spell": id, "durationMs": n}` | aura on the unit (defaults: Hammer of Justice, Frost Nova, Fear, Dazed) |
| `{"knockback": "<ref>", "from": "<ref>", "speedXY": 10, "speedZ": 5}` | knock back away from `from` |
| `{"evade": "<ref>"}` / `{"dropCombat": "<ref>"}` / `{"kill": "<ref>"}` | |
| `{"door": spawnId, "state": "open\|close"}` | set a door's state |
| `{"spawnLosBlocker": [x,y,z,o], "entry": 18972}` | a closed portcullis that blocks dynamic LOS but not the navmesh (removed at the next staging) |
| `{"setReact": "<ref>", "profile": "fast\|masterless"}` | switch bots between the GM-master fast path and the masterless slow think |
| `{"humanAction": "attack", "target": "<ref>"}` | drive the puppet (any puppet action) |
| `{"note": "..."}` | just mark the trace |

### Sweeps and heat-maps

`.dc lab run <id> sweep=all` runs the scenario once per point of a timing grid.
The swept injection is the one marked `"sweep": true`, or the first one. Its
`when` is replaced at each point:
- every holding-phase entry × `delayMs` ∈ {0, 150, 400, 1000, 2500};
- plus every pull event (`sweep=phases` or `sweep=events` runs one half).

All 25 points share one party key, so one warm party walks the whole grid. The
batch ends with a phase × delay matrix in chat and the log, and in
`lab_heatmaps/<batchId>.json`. Each cell is a verdict letter (`P`, `F`,
`x` expected-fail, `U` unexpected-pass, `E` error) plus the oracles that failed
there. It shows which windows are holes instead of finding them by luck.

### The human puppet

`party.human: {"slot": N, "script": "humans/<name>"}` turns slot N into a human.
Slot N must not be 0, which is the DC tank.

- **How it becomes human.** The Lab detaches the character's PlayerbotAI through
  the public `PlayerbotHolder::DisablePlayerBot`. Playerbots defines a real
  player as one with no AI, so from then on every stock gate (real-player
  master, wait-for-attack, avoid-aoe, follow-master, master-threat ownership)
  and every DC human branch sees a human.
- **Its place in the party.** The puppet leads the group and is every bot's
  master. The bots keep stock follow-master, as they would under a real player.
- **Restoring it.** At teardown, `OnBotLogin` on the same holder restores the AI
  and files the bot back under the holder, so the normal logout runs. No
  playerbots code is edited.
- **Its script** (`lab/humans/<name>.json`) is a list of steps, each a `when`
  plus one action:
  - `follow <ref> [dist]`;
  - `attack <ref> [spell, everyMs, range]`;
  - `moveTo [x,y,z]`;
  - `runAhead <yd>`;
  - `standAt camp|start`;
  - `castAoe <spellId>`;
  - `idle`.

  `humanAction` injections use the same actions.

Known gap: client-only behaviour is not reproduced. That covers areatriggers a
client fires, client movement packets and addon traffic.

### Synthetic formations (spike result)

Summoned actors cannot join a formation. `CreatureGroup::AddMember` looks the
member up in `FormationMgr::CreatureGroupMap` by DB spawnId and dereferences the
result without an end check. A summon has spawnId 0, so that lookup is undefined
behaviour. Waypoint patrols are equally DB-keyed. Formation and patrol cases
therefore use native spawns; `startPatrol` approximates a patrol with MovePoint
legs, which DC's lone-patroller detection does not classify as a patrol.

### Authoring from a real pull

Every pull a test run makes lands in `dungeonclear_pull_snapshots.jsonl`.
`tools/lab_from_snapshot.py` turns one into a scenario:

```
tools/lab_from_snapshot.py --list --over --dungeon strat
tools/lab_from_snapshot.py 'tr-20260922-185150-2#3' --id calibration/outside-adds/x --write
```

The converter keeps the pack and every creature that really joined, starts the
party where the tank stood, and aims DC at the boss the run killed next. That
boss must have a DB spawn on the map; a gong- or event-summoned boss falls back
to the nearest spawned roster boss.

## Layout

- `scenarios/calibration/`: converted from real pulls (`source.snapshot` names
  the pull).
- `scenarios/museum/`: the regression museum, one scenario per catalogued
  failure (plan §3).
- `humans/`: puppet scripts for scenarios with a human in the party.
