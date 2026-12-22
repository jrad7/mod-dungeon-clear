#!/usr/bin/env python3
# Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3.
"""View a Pull Lab trace (LabTrace JSONL, src/Lab/DcLabTrace.h).

A trace is written for every Lab run (lr-...) and every `.dc test start ...
trace=1` run (tr-...) into <data-dir>/lab_traces/<runId>.jsonl.

  lab_trace.py <runId|path>                 summary: party, units, oracles, pull timeline
  lab_trace.py <id> --timeline              every event in order, names resolved
  lab_trace.py <id> --actions [BOT]         executed-action stream (repeats collapsed)
  lab_trace.py <id> --frame SECONDS         the frame nearest a time, all units/bots
  lab_trace.py <id> --oracle O5             one oracle, plus the frame at its violation
  lab_trace.py <id> --grep RE               raw lines matching RE (names substituted)
  lab_trace.py --list                       recent traces

The data dir (worldserver's cwd) is found the same way dc_test_run.py finds it;
override with --data-dir or $DC_DATA_DIR. $DC_LAB_TRACE_DIR overrides the trace dir.
"""

import argparse
import json
import math
import os
import re
import sys
from pathlib import Path

PHASES = ["Idle", "Forming", "Advancing", "Returning", "Engage"]

APPROACH_SPLINE_EVENTS = {"approachLaunch", "approachSample", "approachHandback", "approachInterrupted"}


def die(msg):
    print(f"lab_trace: {msg}", file=sys.stderr)
    sys.exit(2)


def find_data_dir(explicit):
    if explicit:
        return Path(explicit).expanduser()
    if os.environ.get("DC_DATA_DIR"):
        return Path(os.environ["DC_DATA_DIR"]).expanduser()
    for start in [Path(__file__).resolve().parent, Path.cwd().resolve()]:
        for cand in [start, *start.parents]:
            hit = cand / "env" / "dist" / "bin"
            if (hit / "dc_testruns.jsonl").exists():
                return hit
            if (cand / "dc_testruns.jsonl").exists():
                return cand
    return Path.cwd()


def trace_dir(data_dir):
    env = os.environ.get("DC_LAB_TRACE_DIR")
    if env:
        p = Path(env)
        return p if p.is_absolute() else data_dir / p
    return data_dir / "lab_traces"


def resolve(arg, data_dir):
    p = Path(arg)
    if p.exists():
        return p
    d = trace_dir(data_dir)
    for cand in [d / arg, d / f"{arg}.jsonl"]:
        if cand.exists():
            return cand
    hits = sorted(d.glob(f"{arg}*.jsonl")) if d.exists() else []
    if len(hits) == 1:
        return hits[0]
    if hits:
        die(f"'{arg}' is ambiguous: " + ", ".join(h.stem for h in hits[:10]))
    die(f"no trace '{arg}' in {d}")


class Trace:
    def __init__(self, path):
        self.path = path
        self.hdr = {}
        self.settings = []
        self.members = []
        self.units = []
        self.frames = {}  # t -> {"u": [...], "b": [...], "d": {...}}
        self.events = []
        self.actions = []
        self.end = {}
        self.oracles = []
        self.raw = []
        with open(path) as fh:
            for line in fh:
                line = line.strip()
                if not line:
                    continue
                self.raw.append(line)
                try:
                    r = json.loads(line)
                except json.JSONDecodeError:
                    continue
                k = r.get("k")
                t = r.get("t", 0)
                if k == "hdr":
                    self.hdr = r
                elif k == "setting":
                    self.settings.append(r)
                elif k == "member":
                    self.members.append(r)
                elif k == "unit":
                    self.units.append(r)
                elif k in ("fu", "fb", "fd"):
                    fr = self.frames.setdefault(t, {"u": [], "b": [], "d": None})
                    if k == "fu":
                        fr["u"].append(r)
                    elif k == "fb":
                        fr["b"].append(r)
                    else:
                        fr["d"] = r
                elif k == "ev":
                    self.events.append(r)
                elif k == "act":
                    self.actions.append(r)
                elif k == "end":
                    self.end = r
                elif k == "oracle":
                    self.oracles.append(r)
        self.names = {}
        for m in self.members:
            self.names[m["g"]] = m["name"]
        for u in self.units:
            tag = f"[{u['pack']}]" if u.get("pack") else ""
            self.names[u["g"]] = f"{u.get('name') or u['g']}{tag}"
        self.names["0x0"] = "-"

    def name(self, g):
        return self.names.get(g, g)

    def member_by(self, who):
        who_l = who.lower()
        for m in self.members:
            if m["name"].lower() == who_l or m["role"] == who_l or m["g"].lower() == who_l:
                return m
        die(f"no party member '{who}' (have: {', '.join(m['name'] for m in self.members)})")

    def frame_near(self, t):
        if not self.frames:
            return None, None
        best = min(self.frames, key=lambda ft: abs(ft - t))
        return best, self.frames[best]


def sec(ms):
    return f"{ms / 1000:7.2f}s"


def print_summary(tr):
    h = tr.hdr
    print(f"{h.get('runId')}  scenario={h.get('scenario') or '-'}  sweep={h.get('sweep') or '-'}  "
          f"map={h.get('map')} instance={h.get('instance')}  seed={h.get('seed')}")
    print(f"  module {h.get('sha') or '?'}  playerbots {h.get('pbSha') or '?'}  "
          f"pullSetting={h.get('pullSetting')} releaseDelay={h.get('releaseDelayMs')}ms  goal={h.get('goal') or '-'}")
    if tr.settings:
        print("  settings: " + ", ".join(f"{s['key']}={s['v']}" for s in tr.settings))
    end = f"end {sec(tr.end['t']).strip()} reason={tr.end.get('reason', '?')}" if "t" in tr.end else "partial trace (no end)"
    print(f"  {end}  frames={len(tr.frames)} events={len(tr.events)} actions={len(tr.actions)}")
    print("\nPARTY")
    for m in tr.members:
        flags = ("leader " if m.get("leader") else "") + ("HUMAN " if m.get("human") else "")
        print(f"  {m['name']:<14} {m['role']:<5} {m.get('cls', ''):<8} {flags}{m.get('react', '')}")
    packs = {}
    for u in tr.units:
        packs.setdefault(u.get("pack") or "(none)", []).append(u)
    print("\nUNITS")
    for pack, us in packs.items():
        print(f"  {pack}: " + ", ".join(f"{u.get('name')}#{u.get('spawnId')}" for u in us[:12]) +
              (f" (+{len(us) - 12})" if len(us) > 12 else ""))
    if tr.oracles:
        print("\nORACLES")
        for o in tr.oracles:
            mark = {"fail": "FAIL", "pass": "pass", "na": " n/a"}.get(o["res"], o["res"])
            at = f"@{o['t'] / 1000:.1f}s {tr.name(o.get('g', '0x0'))}" if o["res"] == "fail" else ""
            print(f"  {o['id']:<4} {mark}  {o.get('name', ''):<24} {at}")
            if o.get("detail"):
                print(f"         {o['detail']}")
    print("\nPULL TIMELINE")
    for e in tr.events:
        if e["ev"] in ("phase", "verdict", "commit", "aggroConfirmed", "campReached", "safetyRelease",
                       "inject", "passive", "death", "engage"):
            print("  " + fmt_event(tr, e))
    print_approach(tr)


def payload_field(e, key):
    prefix = key + "="
    return next((part[len(prefix):] for part in e.get("s", "").split() if part.startswith(prefix)), None)


def at(ms):
    return f"{ms / 1000:.3f}s"


def relative_to(observed, reference, label):
    # Compare bounds on transitions, not just when the recorder noticed them.
    if reference is None:
        return f"relative to {label} unavailable"
    lower, upper = observed
    ref_lower, ref_upper = reference
    if ref_lower is not None and upper < ref_lower:
        return f"before {label}"
    if lower is not None and lower > ref_upper:
        return f"after {label}"
    return f"order vs {label} ambiguous"


def contact_detail(tr, mover, rows, join, window, initial_range):
    # Preserve trace order within one millisecond. The hook, the last
    # pre-engage sample and the next tick can all share a timestamp.
    outside, inside, before, hook = None, None, None, None
    radius = initial_range
    source = "staged healer range"
    for index, row in enumerate(rows, 1):
        if row.get("s2") == "engage":
            if join and row["t"] == join["t"] and hook is None:
                hook = row
            continue
        if join:
            if (row["t"], row["_order"]) >= (join["t"], join["_order"]):
                continue
        elif window and row["t"] >= window[1]:
            # The first combat frame bounds the approach even if a later
            # re-engagement is the only hook in the trace.
            continue
        before = row
        if inside:
            continue
        measured = payload_field(row, "aggroRange") or payload_field(row, "radius")
        if measured:
            radius, source = measured, "measured for this mover"
        if radius is None:
            continue
        try:
            distance = float(payload_field(row, "dist"))
            in_range = payload_field(row, "inRange")
            inside_now = in_range == "true" if in_range is not None else distance < float(radius)
            if inside_now:
                inside = (row["t"], distance, index)
            else:
                outside = (row["t"], distance, index)
        except (TypeError, ValueError):
            continue
    name = tr.name(mover)
    if inside:
        prior = f"last outside {outside[1]:.2f} yd at {at(outside[0])} (#{outside[2]}); " if outside else ""
        print(f"      {name}: {prior}first sampled inside {radius} yd at {at(inside[0])} "
              f"(#{inside[2]}, {inside[1]:.2f} yd; {source})")
    if join and before:
        print(f"      {name} last sample before engage at {at(before['t'])}: {before['s']}")
    if hook:
        print(f"      {name} hook at {at(hook['t'])}: {hook['s']}")


def death_order(tr, mob, window, deaths, kills, samples):
    name = tr.name(mob)
    t = kills.get(mob, deaths.get(mob))
    lower = t if mob in kills else max((ft for ft, u in samples[mob] if ft < t and u.get("alive")), default=None)
    label = "death hook"
    if mob not in kills:
        interval = f"{name} death/absence in ({at(lower) if lower is not None else '?'}, {at(t)}]"
        if lower is not None and window[1] < lower:
            return interval + "; join before"
        if window[0] is not None and window[0] > t:
            return interval + "; join after"
        return interval + "; order unknown"
    if window[0] == window[1]:
        delta = window[1] - t
        if delta == 0:
            return f"same millisecond as {name} {label}; order unknown"
        return f"{delta:+d} ms vs {name} {label} ({'before' if delta < 0 else 'after'})"
    return relative_to(window, (lower, t), name + " " + label)


def join_context(tr, guid, join, idle, samples, combat):
    pack = next((u.get("pack") for u in tr.units if u["g"] == guid), None)
    if pack:
        same, other = [], []
        for unit in tr.units:
            g = unit["g"]
            if g == guid:
                continue
            for e in combat.get(g, []):
                if e["ev"] == "engage" and e["t"] < join["t"]:
                    group = same if unit.get("pack") == pack else other
                    group.append(f"{tr.name(g)} -> {tr.name(e['b'])} at {at(e['t'])}")
        print(f"      earlier engagements: same scenario group ({pack}): {', '.join(same) or 'none recorded'}; "
              f"other groups: {', '.join(other) or 'none recorded'}")

    # Arm samples the party before placement. Do not treat that frame as a
    # movement or estimate a non-healer's aggro radius from healer geometry.
    if not idle:
        return
    prior = next(((t, u) for t, u in reversed(samples) if idle["t"] < t < join["t"] and u.get("alive")), None)
    if prior is None:
        return
    t, unit = prior
    def position(u):
        return tuple(u[k] for k in "xyz")
    if not all(k in unit for k in "xyz"):
        return
    origin = tuple(payload_field(idle, k) for k in "xyz")
    detail = []
    if all(origin):
        displacement = math.dist(position(unit), tuple(map(float, origin)))
        detail.append(f"{displacement:.2f} yd from staged position")
    frame = tr.frames[t]
    nearest = min(((math.dist(position(unit), position(b)), b["g"]) for b in frame["b"]
                   if b.get("alive") and all(k in b for k in "xyz")), default=None)
    if nearest:
        distance, bot = nearest
        detail.append(f"nearest {tr.name(bot)} {distance:.2f} yd (range unknown from frame)")
    if pack:
        peers = {u["g"] for u in tr.units if u.get("pack") == pack and u["g"] != guid}
        active = [tr.name(u["g"]) for u in frame["u"] if u["g"] in peers and u.get("cbt")]
        if active:
            detail.append("same group in combat: " + ", ".join(active))
    if detail:
        print(f"      pre-engage frame {at(t)}: " + "; ".join(detail))


def print_approach(tr):
    if not any(e["ev"] in ("combatStartSetup", "combatStartRelease", "combatStartError", "approachLaunch")
               for e in tr.events):
        return
    idle, staged, combat, deaths, kills, contacts, legs = {}, {}, {}, {}, {}, {}, {}
    party = {m["g"] for m in tr.members}
    healer = None
    print("\nSTAGED APPROACH")
    for order, e in enumerate(tr.events):
        ev, a, b = e["ev"], e.get("a"), e.get("b")
        if ev in ("approachContact", "engage"):
            e["_order"] = order
        if ev == "approachLaunch":
            legs[a, b] = (e, {})
        elif ev in APPROACH_SPLINE_EVENTS and (a, b) in legs:
            legs[a, b][1].setdefault(ev, []).append(e)
        elif ev == "approachContact":
            contacts.setdefault(b, {}).setdefault(a, []).append(e)
        elif ev == "combatStartIdle":
            idle[a] = e
        elif ev == "combatStartEngaged":
            staged[a] = e
        elif ev == "combatStartParty" and b == "0x1":
            healer = a
        elif ev in ("engage", "combatOn"):
            combat.setdefault(a, []).append(e)
        elif ev == "death":
            deaths.setdefault(a, e["t"])
        elif ev == "creatureDeath":
            kills.setdefault(a, e["t"])
        elif ev == "combatStartError":
            print("  setup failed: " + e["s"])
        elif ev == "combatStartRelease" and e.get("s") == "native":
            print("  AI control: no prescribed movement")
    if not legs:
        print("  no playback launch observed")
    for g in staged:
        if g in kills:
            status = f"death hook at {at(kills[g])}"
        elif g in deaths:
            status = f"first seen dead/absent at {at(deaths[g])} (death edge, frame sampler; despawn counts)"
        else:
            status = "no death observed"
        print(f"  {tr.name(g)}: {status}")

    handbacks = {}
    for (mover, spline), (launch, leg) in legs.items():
        print("  " + fmt_event(tr, launch) + " [forced playback]")
        observed = leg.get("approachSample")
        if observed:
            print("    last matching " + fmt_event(tr, observed[-1]).lstrip())
        hand = leg.get("approachHandback", [])
        interrupted = leg.get("approachInterrupted", [])
        handbacks[mover] = None
        if len(hand) > 1 or (hand and interrupted):
            print("    handback ambiguous")
        elif hand:
            print("    " + fmt_event(tr, hand[0]).lstrip())
            handbacks[mover] = (hand[0]["t"],) * 2
        elif interrupted:
            print("    " + fmt_event(tr, interrupted[-1]).lstrip() + " (no handback)")
        else:
            print("    handback missing")

    samples = {g: [] for g in (*idle, *contacts, *staged)}
    for t, frame in tr.frames.items():
        for u in frame["u"]:
            if u["g"] in samples:
                samples[u["g"]].append((t, u))
    for g in dict.fromkeys((*idle, *contacts)):
        movers = contacts.get(g, {})
        observations = [e for rows in movers.values() for e in rows]
        detail, window = describe_join(tr, party, combat.get(g, []), samples[g], observations, idle.get(g))
        if window:
            for mover, hand in handbacks.items():
                label = "handback" if len(handbacks) == 1 else f"{tr.name(mover)} handback"
                detail += "; " + relative_to(window, hand, label)
            for mob in staged:
                if mob not in deaths and mob not in kills:
                    continue
                detail += "; " + death_order(tr, mob, window, deaths, kills, samples)
        join = None
        if window and window[0] == window[1]:
            join = next(e for e in combat[g] if e["ev"] == "engage" and e["b"] in party)
        if join:
            detail += "; cause unknown"
        print(f"    {tr.name(g)}: {detail}")
        if join:
            join_context(tr, g, join, idle.get(g), samples[g], combat)
        for mover, rows in movers.items():
            radius = payload_field(idle[g], "aggroRangeToHealer") if mover == healer and g in idle else None
            contact_detail(tr, mover, rows, join, window, radius)


def describe_join(tr, party, events, samples, contacts, idle):
    # A frame or combatOn only observes state. The engage hook records an actual engagement.
    engage = next((e for e in events if e["ev"] == "engage" and e["b"] in party), None)
    sampled = [(t, u["vic"]) for t, u in samples if u.get("cbt") and u.get("vic") in party]
    sampled.extend((e["t"], e["b"]) for e in events if e["ev"] == "combatOn" and e["b"] in party)
    first_sample = min((t for t, _ in sampled), default=None)
    if engage and (first_sample is None or engage["t"] <= first_sample):
        t = engage["t"]
        geometry = " " + engage["s"] if engage.get("s") else ""
        return f"engaged on {tr.name(engage['b'])} at {at(t)} (engage event){geometry}", (t, t)
    contact_combat = [(e["t"], payload_field(e, "combat")) for e in contacts]
    idle_at_start = idle and payload_field(idle, "combat") == "false"
    if first_sample is not None:
        t = first_sample
        victims = {victim for ft, victim in sampled if ft == t}
        idle_times = [ft for ft, u in samples if ft < t and u.get("cbt") is False]
        idle_times.extend(ft for ft, flag in contact_combat if ft < t and flag == "false")
        if idle_at_start and idle["t"] < t:
            idle_times.append(idle["t"])
        target = tr.name(next(iter(victims))) if len(victims) == 1 else "ambiguous target"
        return f"first sampled in combat on {target} at {at(t)} (join time not exact)", (max(idle_times, default=None), t)
    if events or any(u.get("cbt") for _, u in samples) or any(flag == "true" for _, flag in contact_combat):
        return "combat observed; party join or target unconfirmed", None
    if idle_at_start or samples or any(flag == "false" for _, flag in contact_combat):
        return "no party join observed", None
    return "party join evidence unavailable", None


def fmt_event(tr, e):
    ev = e["ev"]
    a, b = tr.name(e.get("a", "0x0")), tr.name(e.get("b", "0x0"))
    s, s2, v = e.get("s", ""), e.get("s2", ""), e.get("v", 0)
    if ev == "phase":
        body = f"{s} ({s2})"
    elif ev == "verdict":
        body = f"{s} predicted={v // 1000} ceiling={v % 1000}"
    elif ev == "passive":
        body = f"{a} {'ON' if v else 'off'}"
    elif ev == "firstDmg":
        body = f"{a} -> {b} {v}"
    elif ev in ("combatOn", "engage"):
        body = f"{a} -> {b}"
    elif ev in ("death", "creatureDeath"):
        body = a + (" (sampled)" if ev == "death" else " (hook)")
    elif ev in APPROACH_SPLINE_EVENTS:
        span = {"approachLaunch": " durationMs=", "approachSample": " elapsedMs="}.get(ev)
        body = f"{a} spline={e.get('b', '?')}" + (f"{span}{v}" if span else "")
        if s:
            body += " " + s
    elif ev == "approachContact":
        body = f"{a} -> {b} spawn={v} {s} {s2}".rstrip()
    elif ev == "approachPoint":
        body = f"{a} point={v} {s}"
    else:
        body = " ".join(x for x in [a if a != "-" else "", b if b != "-" else "", s, s2] if x)
    stamp = f"{at(e['t']):>8}" if ev.startswith("approach") else sec(e["t"])
    return f"{stamp}  {ev:<14} {body}"


def print_timeline(tr):
    for e in tr.events:
        print(fmt_event(tr, e))


def print_actions(tr, who, show_all):
    g = tr.member_by(who)["g"] if who else None
    last = None
    count = 0
    first_t = 0
    rows = []
    for a in tr.actions:
        if g and a["g"] != g:
            continue
        if not show_all and not a.get("x"):
            continue
        key = (a["g"], a["a"], a.get("eng"), a.get("x"))
        if key == last:
            count += 1
            continue
        if last:
            rows.append((first_t, last, count))
        last, count, first_t = key, 1, a["t"]
    if last:
        rows.append((first_t, last, count))
    for t, (gg, act, eng, x), n in rows:
        who_s = "" if g else f"{tr.name(gg):<12} "
        print(f"{sec(t)}  {who_s}{eng:<2} {'x' if x else '-'} {act}" + (f"  x{n}" if n > 1 else ""))


def print_frame(tr, t_ms):
    ft, fr = tr.frame_near(t_ms)
    if fr is None:
        die("trace has no frames")
    print(f"frame {sec(ft).strip()}")
    d = fr["d"]
    if d and d.get("valid", True):
        print(f"  DC {d.get('phase')} decision={d.get('decision')} seq={d.get('seq')} pred={d.get('pred')} "
              f"camp=({d.get('cx'):.1f},{d.get('cy'):.1f}) pullT={tr.name(d.get('pullT'))} "
              f"released={d.get('released')} los={d.get('los')} on={d.get('on')} paused={d.get('paused')}")
    lead = None
    for b in fr["b"]:
        if any(m["g"] == b["g"] and m.get("leader") for m in tr.members):
            lead = b
    print("  BOTS")
    for b in fr["b"]:
        dist = math.hypot(b["x"] - lead["x"], b["y"] - lead["y"]) if lead else 0
        print(f"    {tr.name(b['g']):<12} hp={b['hp']:>3} {'cbt' if b['cbt'] else '   '} eng={b['eng']:<2} "
              f"vic={tr.name(b['vic']):<16} tgt={tr.name(b['tgt']):<16} "
              f"{'PASSIVE ' if b['passive'] else ''}{'STAY ' if b['stay'] else ''}"
              f"dmg={b['dmg']} @({b['x']:.1f},{b['y']:.1f},{b['z']:.1f}) {dist:.1f}yd")
    print("  UNITS")
    for u in fr["u"]:
        if not u["alive"] and not u["cbt"]:
            continue
        dist = math.hypot(u["x"] - lead["x"], u["y"] - lead["y"]) if lead else 0
        print(f"    {tr.name(u['g']):<22} hp={u['hp']:>3} {'cbt' if u['cbt'] else '   '} "
              f"{'EVADE ' if u['evade'] else ''}{'mov ' if u['mov'] else ''}mot={u['mot']} "
              f"vic={tr.name(u['vic']):<12} thr={tr.name(u['thr']):<12} {dist:.1f}yd")


def print_oracle(tr, oid):
    for o in tr.oracles:
        if o["id"].lower() == oid.lower():
            print(f"{o['id']} {o.get('name')}: {o['res']}  n={o.get('n')}  unit={tr.name(o.get('g'))}")
            print(f"  {o.get('detail', '')}")
            if o["res"] == "fail":
                print()
                print_frame(tr, o["t"])
            return
    die(f"no oracle {oid} in this trace")


def grep(tr, pattern):
    rx = re.compile(pattern)
    hexrx = re.compile(r'"(0x[0-9A-F]+)"')
    for line in tr.raw:
        if rx.search(line):
            print(hexrx.sub(lambda m: '"' + tr.name(m.group(1)) + '"', line))


def list_traces(data_dir):
    d = trace_dir(data_dir)
    if not d.exists():
        die(f"no trace dir {d}")
    files = sorted(d.glob("*.jsonl"), key=lambda p: p.stat().st_mtime, reverse=True)[:30]
    for f in files:
        summary = ""
        with open(f) as fh:
            for line in fh:
                if '"k":"oracle"' in line and '"res":"fail"' in line:
                    summary += json.loads(line)["id"] + " "
        print(f"{f.stem:<36} fails: {summary or '-'}")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace", nargs="?", help="run id (lr-/tr-...) or path to a .jsonl trace")
    ap.add_argument("--data-dir")
    ap.add_argument("--list", action="store_true")
    ap.add_argument("--timeline", action="store_true")
    ap.add_argument("--actions", nargs="?", const="", metavar="BOT")
    ap.add_argument("--all-actions", action="store_true", help="include non-executed actions")
    ap.add_argument("--frame", type=float, metavar="SECONDS")
    ap.add_argument("--oracle", metavar="ID")
    ap.add_argument("--grep", metavar="RE")
    args = ap.parse_args()

    data_dir = find_data_dir(args.data_dir)
    if args.list:
        list_traces(data_dir)
        return
    if not args.trace:
        ap.error("a trace id or path is required (or --list)")
    tr = Trace(resolve(args.trace, data_dir))
    if args.timeline:
        print_timeline(tr)
    elif args.actions is not None:
        print_actions(tr, args.actions, args.all_actions)
    elif args.frame is not None:
        print_frame(tr, int(args.frame * 1000))
    elif args.oracle:
        print_oracle(tr, args.oracle)
    elif args.grep:
        grep(tr, args.grep)
    else:
        print_summary(tr)


if __name__ == "__main__":
    main()
