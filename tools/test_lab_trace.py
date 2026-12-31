# Copyright (C) 2016+ AzerothCore <www.azerothcore.org>, released under GNU AGPL v3.
import json
import math
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


VIEWER = Path(__file__).with_name("lab_trace.py")
PRIEST, TANK, ENEMY = "0xA", "0xB", "0xC"
ADD, OTHER, THIRD = "0xD", "0xE", "0xF"
SPLINE = "0x12"


def event(t, ev, a, b="0x0", v=0, s=""):
    return dict(k="ev", t=t, ev=ev, a=a, b=b, v=v, s=s)


def unit_frame(t, g, *, alive=True, cbt=False, vic="0x0"):
    return dict(k="fu", t=t, g=g, alive=alive, cbt=cbt, vic=vic)


def launch(t=100):
    return event(t, "approachLaunch", PRIEST, SPLINE, 200, "slot=1 requestedMs=200 points=4")


def contact(t, target, *, combat="false"):
    return event(t, "approachContact", PRIEST, target, 44, f"dist=4 los=true combat={combat}")


class LabTraceTest(unittest.TestCase):
    def view(self, rows, *args):
        header = [dict(k="hdr", schema=1, runId="lr-test")]
        header += [dict(k="member", g=g, name=name, role=role) for g, name, role in
                   [(PRIEST, "Priest", "heal"), (TANK, "Tank", "tank")]]
        header += [dict(k="unit", g=g, name=name, spawnId=i) for i, (g, name) in enumerate(
            [(ENEMY, "Enemy"), (ADD, "Add"), (OTHER, "Other"), (THIRD, "Third")], 40)]
        with tempfile.TemporaryDirectory() as directory:
            trace = Path(directory) / "trace.jsonl"
            trace.write_text("\n".join(map(json.dumps, [*header, *rows])), encoding="utf-8")
            return subprocess.check_output([sys.executable, str(VIEWER), str(trace), *args], text=True)

    def test_zf_recordings_use_the_engagement_and_death_hooks(self):
        samples = VIEWER.parents[1] / "lab" / "samples"
        for arm, victim, delta in (("direct", "Warrior at 3.239s", 2989),
                                   ("flee", "Priest at 0.637s", 367)):
            with self.subTest(arm=arm):
                path = samples / f"zf-theka-{arm}.jsonl"
                text = subprocess.check_output([sys.executable, str(VIEWER), str(path)], text=True)
                self.assertIn("Witch Doctor[witch-doctor]: engaged on " + victim, text)
                self.assertIn(f"+{delta} ms vs Sandfury Shadowcaster[target] death hook (after)", text)
                if arm == "direct":
                    self.assertIn("no playback launch observed", text)
                else:
                    self.assertIn("before handback", text)
                    self.assertIn("gap=0 finalized=true", text)
                    # The next sampled victim is not the first one the hook saw.
                    frame = subprocess.check_output(
                        [sys.executable, str(VIEWER), str(path), "--frame", "0.676"], text=True)
                    self.assertRegex(frame, r"Witch Doctor\[witch-doctor\].*vic=Warrior")

    def test_zf_recorded_priest_positions_match_the_staged_path(self):
        lab = VIEWER.parents[1] / "lab"
        scenarios = lab / "scenarios" / "calibration" / "outside-adds"
        direct, flee = (json.loads((scenarios / f"zf-theka-{arm}.json").read_text(encoding="utf-8"))
                        for arm in ("direct", "flee"))
        leg, = flee["combatStart"].pop("approach")
        self.assertEqual(direct["combatStart"], flee["combatStart"])
        self.assertEqual(direct["party"], flee["party"])
        start = flee["combatStart"]["party"][leg["slot"]][:3]
        end, = leg["path"]
        trace = lab / "samples" / "zf-theka-flee.jsonl"
        rows = [json.loads(line) for line in trace.read_text(encoding="utf-8").splitlines()]
        launch, = [r for r in rows if r.get("ev") == "approachLaunch"]
        self.assertEqual(launch["a"], next(r["g"] for r in rows if r["k"] == "member" and r["cls"] == "priest"))
        self.assertLessEqual(abs(launch["v"] - leg["durationMs"]), 1)
        elapsed = 0
        for row in rows:
            if row.get("ev") != "approachSample":
                continue
            self.assertEqual((row["a"], row["b"]), (launch["a"], launch["b"]))
            self.assertGreater(row["v"], elapsed)
            elapsed = row["v"]
            fields = dict(part.split("=") for part in row["s"].split())
            actual = [float(fields[k]) for k in "xyz"]
            expected = [a + (b - a) * elapsed / launch["v"] for a, b in zip(start, end)]
            self.assertLess(math.dist(actual, expected), 0.001, row)
        self.assertEqual(elapsed, launch["v"])

    def test_playback_reports_joins_on_both_sides_of_handback_and_death(self):
        text = self.view([
            event(30, "combatStartEngaged", ENEMY),
            launch(),
            event(150, "engage", ADD, TANK),
            contact(210, ADD, combat="true"),
            contact(210, OTHER),
            unit_frame(250, ENEMY),
            event(300, "approachSample", PRIEST, SPLINE, 200, "x=3 y=4 z=5 gap=0 finalized=true"),
            event(300, "approachHandback", PRIEST, SPLINE),
            unit_frame(350, ENEMY, alive=False),
            event(350, "death", ENEMY),
            event(400, "engage", OTHER, PRIEST),
            unit_frame(420, ADD, cbt=True, vic=TANK),
            unit_frame(450, ADD, alive=False),
            event(450, "death", ADD),
            event(500, "death", TANK),
        ])
        self.assertIn("Priest spline=0x12 durationMs=200 slot=1 requestedMs=200 points=4 [forced playback]", text)
        self.assertIn("elapsedMs=200 x=3 y=4 z=5 gap=0 finalized=true", text)
        self.assertIn("Enemy: first seen dead/absent at 0.350s (death edge, frame sampler; despawn counts)", text)
        self.assertIn("before handback; Enemy death/absence in (0.250s, 0.350s]; join before", text)
        self.assertIn("after handback; Enemy death/absence in (0.250s, 0.350s]; join after", text)
        self.assertNotIn("vs Add", text)

    def test_hook_beats_later_death_sample_and_contact_is_scoped_to_mover(self):
        text = self.view([
            event(5, "combatStartParty", PRIEST, "0x1"),
            event(5, "combatStartIdle", ADD, s="aggroRangeToHealer=19"),
            event(5, "combatStartEngaged", ENEMY),
            launch(),
            event(125, "approachContact", PRIEST, ADD, s="dist=20 los=true combat=false"),
            event(143, "approachContact", PRIEST, ADD, s="dist=18 los=true combat=false"),
            event(150, "creatureDeath", ENEMY),
            event(162, "engage", ADD, PRIEST),
            dict(event(162, "approachContact", PRIEST, ADD, s="dist=17 los=true cause=unknown"), s2="engage"),
            event(170, "approachContact", TANK, ADD, s="dist=3 los=false"),
            event(300, "death", ENEMY),
        ])
        self.assertIn("Priest: last outside 20.00 yd at 0.125s (#1); first sampled inside 19 yd at 0.143s", text)
        self.assertIn("Priest hook at 0.162s: dist=17 los=true cause=unknown", text)
        self.assertNotIn("Tank: first sampled", text)
        self.assertIn("+12 ms vs Enemy death hook", text)
        self.assertNotIn("-138 ms", text)

    def test_same_tick_contact_before_join_and_no_lower_bound_on_death(self):
        text = self.view([
            event(0, "combatStartParty", PRIEST, "0x1"),
            event(0, "combatStartIdle", ADD, s="aggroRangeToHealer=19"),
            event(0, "combatStartEngaged", ENEMY),
            launch(),
            event(124, "approachContact", PRIEST, ADD, s="dist=20 combat=false"),
            event(124, "approachContact", PRIEST, ADD, s="dist=18 combat=false"),
            event(150, "approachContact", PRIEST, ADD, s="dist=17.83 combat=false"),
            event(150, "engage", ADD, PRIEST),
            event(150, "approachContact", PRIEST, ADD, s="dist=17.78 combat=true"),
            event(1800, "death", ENEMY),
        ])
        self.assertIn("last outside 20.00 yd at 0.124s (#1); first sampled inside 19 yd at 0.124s (#2", text)
        self.assertIn("last sample before engage at 0.150s: dist=17.83", text)
        self.assertNotIn("dist=17.78", text)
        self.assertIn("death/absence in (?, 1.800s]; order unknown; cause unknown", text)
        self.assertNotIn("-1650 ms", text)

    def test_native_geometry_uses_only_the_latest_post_staging_frame_before_join(self):
        text = self.view([
            dict(unit_frame(0, ADD), x=15, y=5, z=0),
            event(1, "combatStartIdle", ADD, s="x=0 y=0 z=0 aggroRangeToHealer=19"),
            event(1, "combatStartRelease", TANK),
            dict(unit_frame(250, ADD), x=3, y=4, z=0),
            dict(k="fb", t=250, g=TANK, alive=True, x=3, y=4, z=7),
            dict(k="fb", t=250, g=PRIEST, alive=False, x=3, y=4, z=0),
            event(280, "engage", ADD, TANK),
            dict(unit_frame(380, ADD), x=0, y=0, z=0),
        ])
        self.assertIn("pre-engage frame 0.250s: 5.00 yd from staged position; nearest Tank 7.00 yd", text)
        self.assertIn("range unknown from frame", text)

    def test_sampled_join_excludes_later_approach_and_reengagement(self):
        rows = [launch(),
                event(140, "approachContact", PRIEST, ADD, s="dist=23 aggroRange=19 combat=false"),
                unit_frame(250, ADD, cbt=True, vic=TANK),
                event(500, "approachContact", PRIEST, ADD, s="dist=18 aggroRange=19 inRange=true")]
        for later in ([], [event(700, "engage", ADD, PRIEST),
                           dict(event(700, "approachContact", PRIEST, ADD, s="dist=15"), s2="engage")]):
            text = self.view(rows + later)
            self.assertIn("first sampled in combat on Tank at 0.250s", text)
            self.assertNotIn("first sampled inside", text)
            self.assertNotIn("Priest hook at", text)
            self.assertNotIn("last sample before engage", text)

    def test_recorded_range_wins_at_a_rounded_boundary(self):
        text = self.view([launch(),
                          event(130, "approachContact", PRIEST, ADD,
                                s="dist=20.0000 aggroRange=20.0000 inRange=true combat=false"),
                          event(145, "engage", ADD, PRIEST)])
        self.assertIn("first sampled inside 20.0000 yd at 0.130s", text)

    def test_sample_windows_and_equal_event_times_do_not_imply_exact_order(self):
        text = self.view([
            launch(),
            contact(180, ADD),
            contact(180, OTHER),
            contact(180, THIRD),
            unit_frame(250, ENEMY),
            event(300, "approachHandback", PRIEST, SPLINE),
            event(300, "engage", OTHER, TANK),
            unit_frame(330, THIRD),
            unit_frame(350, ADD, cbt=True, vic=PRIEST),
            event(350, "combatOn", ADD, PRIEST),
            unit_frame(350, ENEMY, alive=False),
            event(350, "death", ENEMY),
            unit_frame(400, THIRD, cbt=True, vic=TANK),
        ])
        self.assertIn("forced playback", text)
        self.assertIn("Add: first sampled in combat on Priest at 0.350s (join time not exact); "
                      "order vs handback ambiguous", text)
        self.assertIn("Other: engaged on Tank at 0.300s (engage event); order vs handback ambiguous", text)
        self.assertIn("Third: first sampled in combat on Tank at 0.400s (join time not exact); "
                      "after handback", text)

    def test_incomplete_playback_does_not_treat_contact_as_a_join_or_borrow_handback(self):
        rows = [event(30, "combatStartIdle", THIRD, s="combat=false"), launch(),
                contact(120, ADD, combat="true"), contact(120, OTHER), event(180, "engage", THIRD, TANK),
                event(300, "approachHandback", PRIEST, "0x99")]
        text = self.view(rows)
        self.assertIn("handback missing", text)
        self.assertNotIn("ms vs", text)
        self.assertIn("Add: combat observed; party join or target unconfirmed", text)
        self.assertIn("Other: no party join observed", text)
        self.assertIn("Third: engaged on Tank", text)
        self.assertIn("relative to handback unavailable", text)
        self.assertIn("spawn=44 dist=4 los=true combat=true", self.view(rows, "--timeline"))

    def test_partial_trace_and_failed_setup_do_not_imply_native_control(self):
        rows = [event(120, "engage", ADD, TANK)]
        partial = self.view([event(1, "combatStartRelease", TANK, s="replay"), *rows])
        self.assertIn("no playback launch observed", partial)
        self.assertNotIn("AI control", partial)
        ordinary = self.view(rows)
        self.assertNotIn("STAGED APPROACH", ordinary)
        native = self.view([event(0, "combatStartIdle", ADD, s="combat=false"),
                            event(1, "combatStartRelease", TANK, s="native"), *rows])
        self.assertIn("AI control", native)
        self.assertIn("Add: engaged on Tank at 0.120s", native)
        failed = self.view([event(2, "combatStartError", TANK, s="party size mismatch")])
        self.assertIn("setup failed: party size mismatch", failed)
        self.assertNotIn("AI control", failed)
        self.assertNotIn("forced", failed)
        self.assertIn("Add -> Tank", ordinary)


if __name__ == "__main__":
    unittest.main()
