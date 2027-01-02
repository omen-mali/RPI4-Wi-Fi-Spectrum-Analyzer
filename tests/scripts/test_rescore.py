"""scripts/rescore.py and the wsa_rescore tool it feeds (tests/tools/rescore.c).

Tests that run the tool need WSA_RESCORE, its path (CTest sets it). Without it they skip, unless
WSA_RESCORE_REQUIRED=1, which makes them fail.
"""

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_jsonl_contract import CYCLE, stream, stream_1

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
import rescore

SCRIPT = os.path.join(ROOT, "scripts", "rescore.py")
JSONL = os.path.join(ROOT, "tests", "fixtures", "jsonl")
FIXTURES = os.path.join(ROOT, "tests", "fixtures", "rescore")


def tool(test):
    path = os.environ.get("WSA_RESCORE", "")
    if path and os.path.isfile(path) and os.access(path, os.X_OK):
        return path
    if os.environ.get("WSA_RESCORE_REQUIRED") == "1":
        test.fail("WSA_RESCORE_REQUIRED=1, but WSA_RESCORE=%r isn't an executable" % path)
    test.skipTest("needs WSA_RESCORE, the wsa_rescore binary (scripts/host-test.sh builds it)")


def fixture(name, directory=FIXTURES):
    path = os.path.join(directory, name)
    with open(path, encoding="utf-8") as f:
        return rescore.load(name, f)


def by_cycle(events):
    return {c["cycle"]: c for c in rescore.cycles(events)}


def cycle(n, **scan):
    """A whole cycle numbered n over the contract test's defaults."""
    return [(t, dict(kv, cycle=n, **(scan if t == "scan" else {}))) for t, kv in CYCLE]


def golden(name):
    with open(os.path.join(JSONL, name), encoding="utf-8") as f:
        return f.read().splitlines()


def model_cycle():
    return golden("model-cycle.jsonl")


def lines_of(events):
    return [json.dumps(e) for e in events]


def run_script(test, lines, *args, tool_path=None):
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "capture.jsonl")
        with open(path, "w", encoding="utf-8") as f:
            f.write("".join(line + "\n" for line in lines))
        return subprocess.run([sys.executable, SCRIPT, "--tool", tool_path or tool(test), *args,
                               path], capture_output=True, text=True)


def run_tool(test, country, text):
    return subprocess.run([tool(test), country], input=text, capture_output=True, text=True)


def tool_channels(test, country, text):
    r = run_tool(test, country, text)
    test.assertEqual(r.returncode, 0, r.stderr)
    return {int(f[1]): f for f in (line.split() for line in r.stdout.splitlines())
            if f[0] == "ch"}


class CaptureTest(unittest.TestCase):
    """The capture rules, without the tool."""

    def test_no_start_needs_country(self):
        events = fixture("no-start.jsonl")
        with self.assertRaisesRegex(ValueError, "--country"):
            rescore.country(events, None)
        self.assertEqual(rescore.country(events, "US"), "US")
        r = run_script(self, [], tool_path=sys.executable)
        self.assertNotEqual(r.returncode, 0)
        r = run_script(self, [json.dumps(e) for e in events], tool_path=sys.executable)
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("--country", r.stderr)
        self.assertEqual(r.stdout, "")

    def test_country_from_start(self):
        events = fixture("dropped-ap.jsonl")
        self.assertEqual(rescore.country(events, None), "CA")
        self.assertEqual(rescore.country(events, "ca"), "CA")
        with self.assertRaisesRegex(ValueError, "US"):
            rescore.country(events, "US")

    def test_dropped_ap_skips_cycle(self):
        cycles = by_cycle(fixture("dropped-ap.jsonl"))
        self.assertIn("dropped line inside", cycles[1]["skipped"])
        self.assertEqual(cycles[2]["skipped"], [])

    def test_dropped_line_inside_skips_a_cycle_whose_aps_add_up(self):
        events = stream(("start", {}), ("scan", {}), ("ap", {}), ("link", {}), ("dropped", {}),
                        ("analysis", {}))
        self.assertEqual(by_cycle(events)[1]["skipped"], ["dropped line inside"])

    def test_dropped_between_cycles_skips_nothing(self):
        events = stream(("start", {}), ("dropped", {}), *cycle(1), ("dropped", {}), *cycle(2),
                        ("dropped", {}))
        self.assertEqual([(c["cycle"], c["skipped"]) for c in rescore.cycles(events)],
                         [(1, []), (2, [])])

    def test_missing_link_skips_cycle(self):
        cycles = by_cycle(fixture("missing-link.jsonl"))
        self.assertEqual(cycles[1]["skipped"], ["no link"])
        self.assertEqual(cycles[2]["skipped"], [])

    def test_missing_scan_or_analysis_skips_cycle(self):
        no_scan = stream(("ap", {}), ("link", {}), ("channel", {}), ("analysis", {}))
        no_analysis = stream(("scan", {}), ("ap", {}), ("link", {}), ("channel", {}))
        self.assertEqual(by_cycle(no_scan)[1]["skipped"], ["no scan"])
        self.assertEqual(by_cycle(no_analysis)[1]["skipped"], ["no analysis"])

    def test_ap_count_mismatch_skips_cycle(self):
        events = stream(("start", {}), *cycle(1, ap_count=2))
        self.assertEqual(by_cycle(events)[1]["skipped"], ["1 ap lines, ap_count 2"])

    def test_scan_failed_skipped(self):
        events = stream(("start", {}), ("scan_failed", {"cycle": 1}), *cycle(2))
        self.assertEqual(by_cycle(events)[1]["skipped"], ["scan failed: SCAN request failed"])

    def test_truncated_flagged(self):
        cycles = by_cycle(fixture("truncated.jsonl"))
        self.assertEqual((cycles[1]["skipped"], cycles[1]["flagged"]), ([], ["truncated"]))
        self.assertEqual(cycles[2]["flagged"], [])

    def test_unread_width_flagged_in_schema_1(self):
        cycles = by_cycle(fixture("unread-width.jsonl"))
        self.assertEqual((cycles[1]["skipped"], cycles[1]["flagged"]),
                         ([], ["unread width (1 of 2 ap lines)"]))
        self.assertEqual(cycles[2]["flagged"], [])
        # Before 2.1.0 no width was read at all.
        for c in rescore.cycles(fixture("pi-capture.jsonl", JSONL)):
            self.assertRegex(c["flagged"][0], r"^unread width \((\d+) of \1 ap lines\)$")
        # Schema 2 widths are used as emitted.
        self.assertEqual(by_cycle(stream(("start", {}), *cycle(1)))[1]["flagged"], [])
        self.assertEqual(by_cycle(stream_1(("start", {}), *cycle(1)))[1]["flagged"],
                         ["unread width (1 of 1 ap lines)"])

    def test_bad_capture_rejected(self):
        good = [json.dumps(e) for e in stream(("start", {}), *cycle(1))]
        for lines in (good[:2] + ["{not json"] + good[2:],
                      good[:2] + [json.dumps(dict(json.loads(good[2]), schema=1))] + good[3:],
                      [json.dumps({k: v for k, v in json.loads(line).items() if k != "dbm"})
                       for line in good],
                      [json.dumps(dict(json.loads(line), schema=7)) for line in good]):
            with self.assertRaises(ValueError):
                rescore.load("x.jsonl", lines)

    def test_tool_input(self):
        events = stream(("start", {}), *cycle(1))
        self.assertEqual(rescore.tool_input(by_cycle(events)[1]),
                         "link 02:00:00:00:00:10 2412\nap 02:00:00:00:00:10 2412 -40 0 0\n")
        events = stream(("scan", {}), ("ap", {"width": 40, "center": 2422}),
                        ("link", {"connected": False, "wpa_state": "SCANNING", "bssid": None,
                                  "ssid": None, "freq": None}), ("analysis", {}))
        self.assertEqual(rescore.tool_input(by_cycle(events)[1]),
                         "link -\nap 02:00:00:00:00:10 2412 -40 40 2422\n")

    def test_width_needs_its_center(self):
        for ap in ({"width": 40}, {"center": 2422}):
            c = by_cycle(stream_1(*cycle(1)[:1], ("ap", ap), *cycle(1)[2:]))[1]
            with self.assertRaisesRegex(ValueError, "without the other"):
                rescore.tool_input(c)
        events = stream(*cycle(1))
        del events[1]["width"], events[1]["center"]
        with self.assertRaisesRegex(ValueError, "no width or center key"):
            rescore.tool_input(by_cycle(events)[1])

    def test_duplicate_channel_skips_cycle(self):
        events = stream(("start", {}), ("scan", {}), ("ap", {}), ("link", {}),
                        ("channel", {"score": 50.0}), ("channel", {}), ("analysis", {}))
        self.assertEqual(by_cycle(events)[1]["skipped"], ["2 channel lines for ch 1"])

    def test_unknown_types_and_keys_ignored(self):
        lines = model_cycle()
        changed = list(lines)
        changed[1] = changed[1][:-1] + ',"later":[1,{"x":null}]}'
        changed.insert(3, '{"schema":2,"type":"later","cycle":7}')
        self.assertEqual(rescore.load("x.jsonl", changed), rescore.load("x.jsonl", lines))
        with self.assertRaisesRegex(ValueError, "more than one schema"):
            rescore.load("x.jsonl", lines + ['{"schema":3,"type":"later"}'])

    def test_schema_not_an_integer(self):
        lines = lines_of(stream(("start", {}), *cycle(1)))
        for bad in ([2], "2", None, True):
            changed = lines[:2] + [json.dumps(dict(json.loads(lines[2]), schema=bad))] + lines[3:]
            with self.assertRaisesRegex(ValueError, r"^x\.jsonl:3: schema .* isn't an integer$"):
                rescore.load("x.jsonl", changed)

    def test_type_not_a_string(self):
        lines = lines_of(stream(("start", {}), *cycle(1)))
        for bad in ({}, {"type": None}, {"type": False}, {"type": ["scan"]}):
            event = {k: v for k, v in json.loads(lines[2]).items() if k != "type"}
            changed = lines[:2] + [json.dumps(dict(event, **bad))] + lines[3:]
            with self.assertRaisesRegex(ValueError, r"^x\.jsonl:3: type .* isn't a string$"):
                rescore.load("x.jsonl", changed)

    def test_nothing_scored_fails(self):
        no_link = [("scan", {}), ("ap", {}), ("channel", {}), ("analysis", {})]
        for events in (stream(("start", {})), stream_1(("start", {})),
                       stream(("start", {}), *no_link), stream_1(("start", {}), *no_link)):
            r = run_script(self, lines_of(events), tool_path=sys.executable)
            self.assertEqual(r.returncode, 1, r.stderr)
            self.assertEqual(r.stderr, "rescore.py: no whole cycle found\n")
            self.assertIn("skipped: %d" % (len(events) > 1), r.stdout)

    def test_country_00(self):
        events = stream(("start", {"country": "00"}), *cycle(1))
        self.assertEqual(rescore.country(events, None), "00")
        with self.assertRaisesRegex(ValueError, "says country 00, --country says CA"):
            rescore.country(events, "CA")

    def test_load_text(self):
        self.assertEqual([rescore.load_text(n) for n in (0, 1, 8, 25, 30, 61)],
                         ["0.0000", "0.0333", "0.2667", "0.8333", "1.0000", "2.0333"])
        self.assertEqual([rescore.tenths_text(t) for t in (0, 5, 583, 1000)],
                         ["0.0", "0.5", "58.3", "100.0"])

    def test_pick_line_parsed(self):
        head = "ch 36 1000 - 0 0 0 0 0 0 1000\nbest 2.4 - -\nbest 5 36 1000\n"
        self.assertEqual(rescore.parse_output(head + "pick 80 1 0 52 583\n")["pick"],
                         {"width": 80, "assumed": True, "radar": False, "radar_best": (52, 583)})
        self.assertIsNone(rescore.parse_output(head + "pick 40 0 1 - -\n")["pick"]["radar_best"])
        with self.assertRaisesRegex(RuntimeError, "^wsa_rescore printed no pick line$"):
            rescore.parse_output(head)
        for text, bad in ((head + "pick 80 1 0 - -\npick 80 1 0 - -\n", "pick 80 1 0 - -"),
                          (head + "pick 80 2 0 - -\n", "pick 80 2 0 - -"),
                          (head + "pick 80 1 0 52 -\n", "pick 80 1 0 52 -"),
                          (head + "pick 30 1 0 - -\n", "pick 30 1 0 - -"),
                          (head + "pick 80 1 0 -\n", "pick 80 1 0 -")):
            with self.assertRaises(RuntimeError) as cm:
                rescore.parse_output(text)
            self.assertEqual(str(cm.exception), "wsa_rescore printed %r" % bad)

    def test_missing_tool_fails_when_required(self):
        name = "test_rescore.ToolTest.test_country_tables"
        env = {k: v for k, v in os.environ.items()
               if k not in ("WSA_RESCORE", "WSA_RESCORE_REQUIRED")}
        here = os.path.dirname(os.path.abspath(__file__))

        def run(**extra):
            return subprocess.run([sys.executable, "-m", "unittest", "-v", name], cwd=here,
                                  env=dict(env, PYTHONDONTWRITEBYTECODE="1", **extra),
                                  capture_output=True, text=True)

        r = run()
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("skipped", r.stderr)
        self.assertIn("WSA_RESCORE", r.stderr)
        r = run(WSA_RESCORE_REQUIRED="1")
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn("WSA_RESCORE", r.stderr)
        r = run(WSA_RESCORE_REQUIRED="1", WSA_RESCORE=os.path.join(here, "no-such-tool"))
        self.assertNotEqual(r.returncode, 0, r.stderr)
        self.assertIn("no-such-tool", r.stderr)


PI_CYCLE_0 = {1: "41.2", 5: "71.2", 6: "63.6", 11: "41.6", 36: "100.0", 40: "93.3", 44: "68.9",
              52: "100.0", 149: "82.4", 157: "95.5", 161: "58.3"}


class ToolTest(unittest.TestCase):
    """The tool, alone and through rescore.py."""

    def rescored(self, name, directory=JSONL, country=None):
        events = fixture(name, directory)
        return events, rescore.rescore(tool(self), events, rescore.country(events, country))

    def test_pi_capture_cycle_0(self):
        _, results = self.rescored("pi-capture.jsonl")
        got = {c["ch"]: rescore.tenths_text(c["score_tenths"])
               for c in results[0]["rescored"]["channels"]}
        self.assertEqual({ch: got.get(ch) for ch in PI_CYCLE_0}, PI_CYCLE_0)

    def test_pi_capture_best_channels(self):
        _, results = self.rescored("pi-capture.jsonl")
        best = [(r["rescored"]["best"]["2.4"][0], r["rescored"]["best"]["5"][0]) for r in results]
        self.assertEqual(best, [(6, 36)] * 5 + [(11, 36)])

    def test_country_tables(self):
        text = ("link -\n"
                "ap 02:00:00:00:01:10 5600 -60 20 5600\n"
                "ap 02:00:00:00:02:10 5620 -55 40 5630\n"
                "ap 02:00:00:00:03:10 5180 -50 80 5210\n")
        ca, us = tool_channels(self, "CA", text), tool_channels(self, "US", text)
        self.assertEqual(sorted(set(us) - set(ca)), [120, 124, 128])
        self.assertEqual(set(ca) - set(us), set())
        # 116's 80 MHz block runs to 128, which only US allows, so only its wide score differs.
        self.assertEqual([ca[ch] for ch in ca if ch != 116], [us[ch] for ch in ca if ch != 116])
        self.assertEqual(ca[116][:10], us[116][:10])
        self.assertEqual((ca[116][10], us[116][10]), ("-", "583"))
        # Only the -60 dBm radio on 5600 reaches 120 (the 40 MHz one is -90 there): weight
        # 30/30, so a load of 1 and 100 / (1 + 1 / 1.4) = 58.3.
        self.assertEqual(us[120], "ch 120 583 radar 1 0 0 30 0 0 583".split())

    def test_country_00_rescores(self):
        events = stream(("start", {"country": "00"}), *cycle(1))
        results = rescore.rescore(tool(self), events, rescore.country(events, None))
        self.assertIsNotNone(results[0]["rescored"])

    def test_link_leaves_router_out(self):
        aps = ("ap 02:00:00:00:00:10 2437 -40 20 2437\n"   # the connected AP
               "ap 02:00:00:00:00:11 2437 -42 20 2437\n"   # a guest network on its radio
               "ap 02:00:00:00:00:18 5180 -45 80 5210\n"   # the router's 5 GHz radio
               "ap 02:00:00:00:10:10 2462 -60 20 2462\n")  # a neighbour
        linked = tool_channels(self, "CA", "link 02:00:00:00:00:10 2437\n" + aps)
        alone = tool_channels(self, "CA", "link -\n" + aps)
        self.assertEqual([linked[ch][4] for ch in (6, 36, 11)], ["0", "0", "1"])
        self.assertEqual([alone[ch][4] for ch in (6, 36, 11)], ["1", "1", "1"])

    def test_off_grid_ap_counts_nowhere(self):
        empty = tool_channels(self, "CA", "link -\n")
        self.assertEqual(tool_channels(self, "CA", "link -\nap 02:00:00:00:01:10 2413 -40 20 2413\n"),
                         empty)

    def test_tool_rejects_bad_input(self):
        ap = "ap 02:00:00:00:01:10 2412 -40 20 2412\n"
        cases = {
            "unknown kind": ("CA", "link -\nbogus 1\n"),
            "missing field": ("CA", "link -\nap 02:00:00:00:01:10 2412 -40 20\n"),
            "extra field": ("CA", "link -\nap 02:00:00:00:01:10 2412 -40 20 2412 7\n"),
            "not a number": ("CA", "link -\nap 02:00:00:00:01:10 24x2 -40 20 2412\n"),
            "frequency 0": ("CA", "link -\nap 02:00:00:00:01:10 0 -40 20 2412\n"),
            "dbm out of range": ("CA", "link -\nap 02:00:00:00:01:10 2412 -200 20 2412\n"),
            "bssid too long": ("CA", "link -\nap 02:00:00:00:01:10:00 2412 -40 20 2412\n"),
            "too many aps": ("CA", "link -\n" + ap * 129),
            "no link": ("CA", ap),
            "two links": ("CA", "link -\nlink -\n" + ap),
            "empty line": ("CA", "link -\n\n" + ap),
            "unknown country": ("ZZ", "link -\n" + ap),
            "line too long": ("CA", "link -\nap 02:00:00:00:01:10 %s -40 20 2412\n" % ("0" * 92
                                                                                  + "2412")),
            "width over 65535": ("CA", "link -\nap 02:00:00:00:01:10 2412 -40 65536 2412\n"),
            "negative frequency": ("CA", "link -\nap 02:00:00:00:01:10 -2412 -40 20 2412\n"),
            "dbm over 127": ("CA", "link -\nap 02:00:00:00:01:10 2412 128 20 2412\n"),
        }
        for name, (country, text) in cases.items():
            r = run_tool(self, country, text)
            self.assertNotEqual(r.returncode, 0, name)
            self.assertEqual(r.stdout, "", name)
            self.assertNotEqual(r.stderr, "", name)
        for data in (b"link -\0junk\n", b"link -\nap 02:00:00:00:01:10 2412 -40 20 2412\0\n"):
            r = subprocess.run([tool(self), "CA"], input=data, capture_output=True)
            self.assertEqual((r.returncode, r.stdout), (1, b""), data)
            self.assertIn(b"NUL byte", r.stderr, data)
        self.assertEqual(run_tool(self, "CA", "link -\n" + ap * 128).returncode, 0)
        r = subprocess.run([tool(self)], input="link -\n", capture_output=True, text=True)
        self.assertNotEqual(r.returncode, 0)

    def test_longest_line(self):
        def ap(length):
            line = "ap 02:00:00:00:01:10 %s -40 20 2412"
            return line % "2412".rjust(length - len(line) + 2, "0")

        self.assertEqual(len(ap(127)), 127)
        empty = tool_channels(self, "CA", "link -\n")
        for text in ("link -\n" + ap(127), "link -\n" + ap(127) + "\n"):
            self.assertNotEqual(tool_channels(self, "CA", text), empty)
        for text in ("link -\n" + ap(128), "link -\n" + ap(128) + "\n"):
            r = run_tool(self, "CA", text)
            self.assertEqual((r.returncode, r.stdout), (1, ""))
            self.assertIn("line too long", r.stderr)

    def test_pi_model2_reproduces_itself(self):
        events, results = self.rescored("pi-model2.jsonl")
        self.assertEqual(len(results), sum(e["type"] == "analysis" for e in events))
        self.assertGreater(len(results), 1)
        for r in results:
            self.assertEqual((r["skipped"], r["flagged"], r["differences"]), ([], [], []),
                             r["cycle"])

    def test_schema_2_capture_reproduces_itself(self):
        events, results = self.rescored("model-cycle.jsonl")
        channels = [e for e in events if e["type"] == "channel"]
        self.assertEqual(len(results), 1)
        got = results[0]["rescored"]["channels"]
        self.assertEqual([c["ch"] for c in got], [e["ch"] for e in channels])
        for c, e in zip(got, channels):
            self.assertEqual(
                (rescore.tenths_text(c["score_tenths"]), c["rule"], c["same_radios"],
                 c["cover_radios"], c["overlap_radios"],
                 rescore.load_text(c["same_n"]), rescore.load_text(c["cover_n"]),
                 rescore.load_text(c["overlap_n"]),
                 None if c["wide_tenths"] is None else rescore.tenths_text(c["wide_tenths"])),
                ("%.1f" % e["score"], e["pick_rule"], e["same_radios"], e["cover_radios"],
                 e["overlap_radios"],
                 "%.4f" % e["same_load"], "%.4f" % e["cover_load"], "%.4f" % e["overlap_load"],
                 None if e["wide_score"] is None else "%.1f" % e["wide_score"]),
                "ch %d" % e["ch"])
        a = next(e for e in events if e["type"] == "analysis")
        best = {band: (ch, t / 10) for band, (ch, t) in results[0]["rescored"]["best"].items()}
        self.assertEqual(best, {"2.4": (a["best_24_ch"], a["best_24_score"]),
                                "5": (a["best_5_ch"], a["best_5_score"])})
        self.assertEqual(results[0]["differences"], [])
        with open(os.path.join(JSONL, "model-cycle.jsonl"), encoding="utf-8") as f:
            r = run_script(self, f.read().splitlines())
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("cycle 7: reproduced", r.stdout)

    def test_schema_2_mismatch_fails(self):
        lines = model_cycle()
        ch36 = '"ch":36,"freq":5180,"band":"5","aps":1,"avg_dbm":-60,"max_dbm":-60,"score":58.3,'
        for old, new in ((ch36, ch36.replace("58.3", "58.4")),
                         (ch36, ch36.replace("58.3", "58.34")),
                         ('"overlap_load":0.2667', '"overlap_load":0.2666'),
                         ('"overlap_load":0.2667', '"overlap_load":0.26671'),
                         ('"best_5_ch":149', '"best_5_ch":153'),
                         ('"best_5_score":100.0', '"best_5_score":100.04')):
            changed = [line.replace(old, new) for line in lines]
            self.assertNotEqual(changed, lines, new)
            r = run_script(self, changed)
            self.assertNotEqual(r.returncode, 0, new)
            self.assertIn("cycle 7: differs", r.stdout, new)
        ch44 = ('"score":40.6,"pick_rule":null,"same_radios":1,"cover_radios":1,'
                '"overlap_radios":1,')
        for old, new in (('"pick_rule":null,', '"pick_rule":"radar",'),
                         ('"same_radios":1,', '"same_radios":2,'),
                         ('"cover_radios":1,', '"cover_radios":2,'),
                         ('"overlap_radios":1,', '"overlap_radios":2,')):
            changed = [line.replace(ch44, ch44.replace(old, new)) for line in lines]
            self.assertNotEqual(changed, lines, new)
            r = run_script(self, changed)
            self.assertNotEqual(r.returncode, 0, new)
            self.assertIn("cycle 7: differs: ch 44\n", r.stdout, new)
        ch116 = next(line for line in lines if '"ch":116,' in line)
        ch120 = ch116.replace('"ch":116,"freq":5580,', '"ch":120,"freq":5600,')
        for changed, difference in (
                ([line for line in lines if '"ch":153,' not in line], "ch 153: no channel line"),
                ([line.replace('"same_load":1.0000,"cover_load":0.0000', '"same_load":0.9999,'
                               '"cover_load":0.0000') for line in lines], "ch 36"),
                ([line.replace('"cover_load":0.8000,"overlap_load":0.0000,', '"cover_load":0.7999,'
                               '"overlap_load":0.0000,') if '"ch":40,' in line else line
                  for line in lines], "ch 40"),
                ([line.replace('"best_24_ch":1,', '"best_24_ch":11,') for line in lines],
                 "best 2.4"),
                ([line.replace('"best_24_score":100.0,', '"best_24_score":99.9,')
                  for line in lines], "best 2.4"),
                ([x for line in lines for x in ([line, ch120] if line == ch116 else [line])],
                 "ch 120: not re-scored")):
            self.assertNotEqual(changed, lines, difference)
            r = run_script(self, changed)
            self.assertNotEqual(r.returncode, 0, difference)
            self.assertIn("cycle 7: differs: %s\n" % difference, r.stdout, difference)
        changed = [line.replace(ch36, ch36.replace("58.3", "58.30")) for line in lines]
        self.assertNotEqual(changed, lines)
        r = run_script(self, changed)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("cycle 7: reproduced", r.stdout)

    def test_pick_cycles_reproduce(self):
        _, results = self.rescored("pick-cycles.jsonl")
        self.assertEqual([(r["cycle"], r["differences"]) for r in results],
                         [(n, []) for n in range(1, 8)])
        r = run_script(self, golden("pick-cycles.jsonl"))
        self.assertEqual(r.returncode, 0, r.stderr)
        for n in range(1, 8):
            self.assertIn("cycle %d: reproduced" % n, r.stdout)
        self.assertIn("pick 5    capture 80 1 0 52 100.0  rescored 80 1 0 52 100.0", r.stdout)

    def test_radar_pick_below_100(self):
        events, results = self.rescored("radar-pick.jsonl", FIXTURES)
        a = next(e for e in events if e["type"] == "analysis")
        self.assertEqual((a["radar_5"], a["best_5_radar_ch"], a["best_5_radar_score"]),
                         (True, 36, 58.3))
        self.assertEqual(results[0]["rescored"]["pick"]["radar_best"], (36, 583))
        self.assertEqual(results[0]["differences"], [])

    def test_report_wide_column(self):
        r = run_script(self, golden("pick-cycles.jsonl"))
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.splitlines()
        rows = {int(f[0]): f for f in (line.split() for line in
                                        lines[lines.index("cycle 2") + 2:lines.index("cycle 3")])
                if f and f[0].isdigit()}
        self.assertEqual(rows[40][1:3] + rows[40][10:], ["75.0", "75.0", "67.7"])
        self.assertEqual(rows[165][10:], ["-"])

    def test_pick_mismatch_fails(self):
        lines = golden("pick-cycles.jsonl")

        def change(head, old, new):
            return [line.replace(old, new) if head in line else line for line in lines]

        def analysis(n, old, new):
            return change('"type":"analysis","cycle":%d,' % n, old, new)

        for changed, n, difference in (
                (change('"cycle":2,"ch":40,', '"wide_score":67.7}', '"wide_score":67.8}'),
                 2, "ch 40"),
                (change('"cycle":1,"ch":165,', '"wide_score":null}', '"wide_score":100.0}'),
                 1, "ch 165"),
                (analysis(6, '"width_5":40,', '"width_5":80,'), 6, "width_5"),
                (analysis(4, '"width_5_assumed":false,', '"width_5_assumed":true,'),
                 4, "width_5_assumed"),
                (analysis(5, '"radar_5":true,', '"radar_5":false,'), 5, "radar_5"),
                (analysis(4, '"best_5_radar_ch":100,', '"best_5_radar_ch":104,'),
                 4, "best 5 radar"),
                (analysis(4, '"best_5_radar_score":100.0}', '"best_5_radar_score":99.9}'),
                 4, "best 5 radar")):
            self.assertNotEqual(changed, lines, difference)
            r = run_script(self, changed)
            self.assertNotEqual(r.returncode, 0, difference)
            self.assertIn("cycle %d: differs: %s\n" % (n, difference), r.stdout, difference)

    def test_unknown_types_and_keys_still_reproduce(self):
        changed = model_cycle()
        changed[1] = changed[1][:-1] + ',"later":1}'
        changed.insert(3, '{"schema":2,"type":"later","cycle":7}')
        r = run_script(self, changed)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("cycle 7: reproduced", r.stdout)

    def test_schema_1_difference_is_not_a_failure(self):
        with open(os.path.join(JSONL, "pi-capture.jsonl"), encoding="utf-8") as f:
            r = run_script(self, f.read().splitlines())
        self.assertEqual(r.returncode, 0, r.stderr)
        lines = r.stdout.splitlines()
        rows = [line.split() for line in lines[lines.index("cycle 0") + 2:]]
        self.assertEqual(rows[0][:3], ["1", "25.9", "41.2"])
        self.assertIn("best 2.4  capture 6 87.0  rescored 6 63.6", r.stdout)
        self.assertIn("pick 5    capture -  rescored 80 1 0 52 100.0\n", r.stdout)

    def test_truncated_still_scored(self):
        _, results = self.rescored("truncated.jsonl", FIXTURES)
        self.assertEqual([(r["cycle"], r["flagged"], r["rescored"] is not None)
                          for r in results], [(1, ["truncated"], True), (2, [], True)])

    def test_tool_failure_fails_script(self):
        events = stream(("start", {"country": "ZZ"}), *cycle(1))
        r = run_script(self, [json.dumps(e) for e in events])
        self.assertNotEqual(r.returncode, 0)
        self.assertIn("ZZ", r.stderr)


LOG = """rec="--
$(basename "$0")"
for a in "$@"; do rec="$rec
$a"; done
printf '%s\\n' "$rec" >>"$STUB_LOG/calls.txt"
"""
DOCKER = """#!/bin/sh
""" + LOG + """case "$*" in *"command -v gcc"*) [ -z "$STUB_PROBE_FAIL" ]; exit ;; esac
[ "$1" = build ] && echo BUILD-MARKER && exit 0
echo STUB-REPORT
"""
CMAKE = "#!/bin/sh\n" + LOG + "echo CMAKE-MARKER\n"
PYTHON3 = "#!/bin/sh\n" + LOG + "echo PY-REPORT\n"
RUN = ["run", "--rm", "--platform", "linux/amd64"]


def host_test_configure(cc, san):
    """The arguments host-test.sh configures build/host-<cc>-<san> with, after its -B."""
    with open(os.path.join(ROOT, "scripts", "host-test.sh")) as f:
        m = re.search(r'^cmake -S \. -B "\$BUILD" (.*?)\n(?=cmake --build)', f.read(),
                      re.M | re.S)
    words = m.group(1).replace("\\\n", " ").split()
    return [w.replace('"$CC_NAME"', cc).replace('"$SAN"', san) for w in words]
IMAGE = ["-w", "/work", "qnx800-build:latest", "scripts/rescore.sh"]


class RescoreShTest(unittest.TestCase):
    """scripts/rescore.sh with uname, docker, cmake and python3 stubbed.

    The script and build-container.sh are copied into a temporary repo, so links and captures
    inside the repo stay out of the real one.
    """

    def setUp(self):
        self.dir = os.path.realpath(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.repo, self.stubs, self.logs, self.out = (
            os.path.join(self.dir, d) for d in ("repo", "stubs", "logs", "out dir"))
        for d in (os.path.join(self.repo, "scripts"), self.stubs, self.logs, self.out):
            os.makedirs(d)
        for name in ("rescore.sh", "build-container.sh"):
            shutil.copy2(os.path.join(ROOT, "scripts", name), os.path.join(self.repo, "scripts"))
        self.stub("uname", "#!/bin/sh\necho Darwin\n")
        for name, text in (("docker", DOCKER), ("cmake", CMAKE), ("python3", PYTHON3)):
            self.stub(name, text)

    def stub(self, name, text):
        path = os.path.join(self.stubs, name)
        with open(path, "w") as f:
            f.write(text)
        os.chmod(path, 0o755)

    def capture(self, *parts):
        path = os.path.join(*parts)
        with open(path, "w") as f:
            f.write("{}\n")
        return path

    def run_sh(self, *args, script=None, cwd=None, **env):
        base = {k: v for k, v in os.environ.items()
                if k not in ("CONTAINER_RUNTIME", "QNX_BUILD_IMAGE", "STUB_PROBE_FAIL")}
        base.update(PATH=self.stubs + os.pathsep + os.environ["PATH"], CONTAINER_RUNTIME="docker",
                    STUB_LOG=self.logs, **env)
        return subprocess.run([script or os.path.join(self.repo, "scripts", "rescore.sh"), *args],
                              cwd=cwd or self.dir, env=base, stdin=subprocess.DEVNULL,
                              capture_output=True, text=True, timeout=60)

    def all_calls(self):
        """Every stub call in order, as [name, arguments...]."""
        path = os.path.join(self.logs, "calls.txt")
        if not os.path.exists(path):
            return []
        calls = []
        with open(path) as f:
            for line in f.read().splitlines():
                if line == "--":
                    calls.append([])
                else:
                    calls[-1].append(line)
        return calls

    def calls(self, name="docker"):
        return [c[1:] for c in self.all_calls() if c[0] == name]

    def rerun(self, *args, **kwargs):
        """The whole docker call that re-runs rescore.sh."""
        r = self.run_sh(*args, **kwargs)
        self.assertEqual((r.returncode, r.stdout), (0, "STUB-REPORT\n"), r.stderr)
        return self.calls()[-1]

    def mounts(self, *pairs):
        return [a for pair in pairs for a in ("-v", pair)]

    def test_capture_in_repo(self):
        self.capture(self.repo, "cap.jsonl")
        self.assertEqual(self.rerun(os.path.join(self.repo, "cap.jsonl")),
                         RUN + self.mounts(self.repo + ":/work") + IMAGE + ["/work/cap.jsonl"])

    def test_name_starting_with_a_dash(self):
        self.capture(self.out, "-x.jsonl")
        self.assertEqual(self.rerun("--country", "DE", "-x.jsonl", cwd=self.out),
                         RUN + self.mounts(self.repo + ":/work", self.out + ":/capture:ro") + IMAGE
                         + ["--country", "DE", "/capture/-x.jsonl"])

    def test_cdpath_ignored(self):
        self.capture(self.repo, "cap.jsonl")
        script = os.path.join("repo", "scripts", "rescore.sh")
        capture = os.path.join("repo", "cap.jsonl")
        want = RUN + self.mounts(self.repo + ":/work") + IMAGE + ["/work/cap.jsonl"]
        self.assertEqual(self.rerun(capture, script=script), want)
        self.assertEqual(self.rerun(capture, script=script, CDPATH="."), want)

    def test_repo_through_a_link(self):
        self.capture(self.repo, "cap.jsonl")
        alias = os.path.join(self.dir, "alias")
        os.symlink(self.repo, alias)
        self.assertEqual(self.rerun(os.path.join(alias, "cap.jsonl"),
                                    script=os.path.join(alias, "scripts", "rescore.sh")),
                         RUN + self.mounts(alias + ":/work") + IMAGE + ["/work/cap.jsonl"])

    def test_capture_outside_repo_mounted_read_only(self):
        for d in (self.dir, self.out):
            path = self.capture(d, "cap.jsonl")
            self.assertEqual(self.rerun(path),
                             RUN + self.mounts(self.repo + ":/work", d + ":/capture:ro") + IMAGE
                             + ["/capture/cap.jsonl"])

    def test_country_forwarded(self):
        self.capture(self.repo, "cap.jsonl")
        self.assertEqual(self.rerun("--country", "US", os.path.join(self.repo, "cap.jsonl")),
                         RUN + self.mounts(self.repo + ":/work") + IMAGE
                         + ["--country", "US", "/work/cap.jsonl"])

    def test_link_to_a_file_outside_mounts_its_folder(self):
        real = self.capture(self.out, "real.jsonl")
        os.symlink(real, os.path.join(self.repo, "abs.jsonl"))
        os.symlink(os.path.join("..", "out dir", "real.jsonl"),
                   os.path.join(self.repo, "rel.jsonl"))
        for link in ("abs.jsonl", "rel.jsonl"):
            self.assertEqual(self.rerun(os.path.join(self.repo, link)),
                             RUN + self.mounts(self.repo + ":/work", self.out + ":/capture:ro")
                             + IMAGE + ["/capture/real.jsonl"])

    def test_links_followed_physically(self):
        # repo/linkdir -> out dir/x, whose rel.jsonl -> ../real.jsonl: that is out dir/real.jsonl,
        # not the decoy repo/real.jsonl a logical "linkdir/.." would give.
        os.makedirs(os.path.join(self.out, "x"))
        self.capture(self.out, "real.jsonl")
        self.capture(self.repo, "real.jsonl")
        os.symlink(os.path.join(self.out, "x"), os.path.join(self.repo, "linkdir"))
        os.symlink(os.path.join("..", "real.jsonl"), os.path.join(self.out, "x", "rel.jsonl"))
        want = RUN + self.mounts(self.repo + ":/work", self.out + ":/capture:ro") + IMAGE \
            + ["/capture/real.jsonl"]
        self.assertEqual(self.rerun(os.path.join(self.repo, "linkdir", "rel.jsonl")), want)
        self.assertEqual(self.rerun(os.path.join(self.repo, "linkdir", "..", "real.jsonl")), want)
        os.symlink(os.path.join("linkdir", "..", "real.jsonl"), os.path.join(self.repo, "via.jsonl"))
        self.assertEqual(self.rerun(os.path.join(self.repo, "via.jsonl")), want)
        os.symlink(self.out, os.path.join(self.dir, "outlink"))
        os.symlink(os.path.join(self.dir, "outlink", "real.jsonl"),
                   os.path.join(self.repo, "abs-via.jsonl"))
        self.assertEqual(self.rerun(os.path.join(self.repo, "abs-via.jsonl")), want)

    def test_link_loop_refused(self):
        # readlink drops the target's final newline, so this link reads as pointing to itself.
        self.capture(self.out, "self.jsonl\n")
        os.symlink("self.jsonl\n", os.path.join(self.out, "self.jsonl"))
        r = self.run_sh(os.path.join(self.out, "self.jsonl"))
        self.assertEqual((r.returncode, r.stdout), (1, ""))
        self.assertIn("more than 40 links", r.stderr)
        self.assertEqual(self.calls(), [])

    def test_errors_before_the_runtime(self):
        path = self.capture(self.repo, "cap.jsonl")
        os.makedirs(os.path.join(self.dir, "a:b"))
        colon = self.capture(self.dir, "a:b", "cap.jsonl")
        for args, message in (((os.path.join(self.out, "missing.jsonl"),), "can't read capture"),
                              (("--country",), "usage"),
                              ((path, "--country", "CA"), "usage"),
                              ((), "usage"),
                              ((colon,), "it has a colon")):
            r = self.run_sh(*args)
            self.assertEqual((r.returncode, r.stdout), (1, ""), args)
            self.assertIn(message, r.stderr, args)
            self.assertEqual(self.calls(), [], args)

    def test_image_build_output_on_stderr(self):
        path = self.capture(self.repo, "cap.jsonl")
        r = self.run_sh(path, STUB_PROBE_FAIL="1")
        self.assertEqual((r.returncode, r.stdout), (0, "STUB-REPORT\n"), r.stderr)
        self.assertIn("BUILD-MARKER", r.stderr)
        self.assertIn(">> Building", r.stderr)
        self.assertEqual([c[0] for c in self.calls()], ["run", "build", "run"])

    def test_linux_builds_then_runs_rescore_py(self):
        self.stub("uname", "#!/bin/sh\necho Linux\n")
        path = self.capture(self.out, "cap.jsonl")
        build = os.path.join(self.repo, "build", "host-gcc-none")
        for args in ((), ("--country", "US")):
            before = len(self.all_calls())
            r = self.run_sh(*args, path)
            self.assertEqual((r.returncode, r.stdout), (0, "PY-REPORT\n"), r.stderr)
            self.assertEqual(r.stderr, "CMAKE-MARKER\n" * 2)
            self.assertEqual(self.all_calls()[before:], [
                ["cmake", "-S", self.repo, "-B", build, *host_test_configure("gcc", "none")],
                ["cmake", "--build", build, "--target", "wsa_rescore"],
                ["python3", os.path.join(self.repo, "scripts", "rescore.py"), "--tool",
                 os.path.join(build, "tests", "wsa_rescore"), *args, path]])

if __name__ == "__main__":
    unittest.main()
