"""Checks every tests/fixtures/jsonl capture against the schema its lines' number names."""

import copy
import glob
import math
import os
import re
import tempfile
import unittest

from jsonl_schema import (fits, key_table, load, load_number, non_finite, parse_capture, parse_line,
                         required, schema_number)
from test_anonymize import ANON_MAC_RE

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CAPTURES = sorted(glob.glob(os.path.join(ROOT, "tests", "fixtures", "jsonl", "*.jsonl")))

SCHEMA = load()
KEYS = key_table(SCHEMA)

# Keys a release added after 2.0.0. A capture from an older release lacks them all.
ADDED_IN = {"ap": {"width": (2, 1, 0), "center": (2, 1, 0), "stations": (2, 1, 0),
                   "utilization": (2, 1, 0)}}
WIDTHS = (20, 40, 80, 160)

ORDER = {"scan": 0, "ap": 1, "link": 2, "channel": 3, "analysis": 4}
ANON_SSID = re.compile(r"^(net-\d{2,})?$")
# Written by tests/test_events.c from synthetic SSIDs that exercise escaping.
SYNTHETIC_SSIDS = {"escaped-cycle.jsonl"}


def type_of(e):
    return e.get("type") if isinstance(e, dict) else None


def cycle_of(group):
    return next(e["cycle"] for _, e in group if e["type"] != "dropped")


def version_of(start):
    m = re.match(r"(\d+)\.(\d+)\.(\d+)", start.get("version", "")) \
        if isinstance(start, dict) and isinstance(start.get("version"), str) else None
    return tuple(int(n) for n in m.groups()) if m else None


def placed(band, freq, width, center):
    """The parser's rule: a 20 MHz centre is the primary, a wider one is an odd multiple of 10 MHz
    from it and within the channel. 2.4 GHz has no 80 or 160 MHz."""
    dist = abs(freq - center)
    if width == 20:
        return dist == 0
    return (band == "5" or width == 40) and dist % 20 == 10 and dist <= width // 2 - 10


def ap_value_problems(e):
    out = []
    if e["width"] not in WIDTHS + (None,):
        out.append("width %r isn't 20, 40, 80, 160 or null" % (e["width"],))
    if (e["width"] is None) != (e["center"] is None):
        out.append("width and center aren't null together")
    elif e["width"] in WIDTHS and not placed(e["band"], e["freq"], e["width"], e["center"]):
        out.append("center %d and width %d don't contain freq %d"
                   % (e["center"], e["width"], e["freq"]))
    if (e["stations"] is None) != (e["utilization"] is None):
        out.append("stations and utilization aren't null together")
    elif e["utilization"] is not None and not 0 <= e["utilization"] <= 100:
        out.append("utilization %d isn't 0 to 100" % e["utilization"])
    if e["stations"] is not None and e["stations"] < 0:
        out.append("stations %d is negative" % e["stations"])
    return out


PICK_RULES = (None, "radar", "not_1_6_11")
CHANNEL_COUNTS = ("same_radios", "cover_radios", "overlap_radios", "same_load", "cover_load",
                  "overlap_load")


def channel_value_problems(e):
    """36 to 48 are radar only at a width_5 of 160 (their block holds 52 to 64), which
    wide_problems() checks."""
    out = []
    rule = e["pick_rule"]
    if e["band"] == "2.4":
        allowed = ("not_1_6_11" if e["ch"] not in (1, 6, 11) else None,)
    elif is_radar(e["ch"]):
        allowed = ("radar",)
    else:
        allowed = ("radar", None) if 36 <= e["ch"] <= 48 else (None,)
    if rule not in PICK_RULES:
        out.append("pick_rule %r isn't radar, not_1_6_11 or null" % (rule,))
    elif rule not in allowed:
        out.append("pick_rule %r doesn't go with ch %r" % (rule, e["ch"]))
    if e["band"] == "2.4" and "wide_score" in e and e["wide_score"] != e["score"]:
        out.append("wide_score %r isn't its score %r" % (e["wide_score"], e["score"]))
    out += ["%s %r is negative" % (k, e[k]) for k in CHANNEL_COUNTS if e[k] < 0]
    return out


def analysis_value_problems(e):
    if e["width_5"] in WIDTHS:
        return []
    return ["width_5 %r isn't 20, 40, 80 or 160" % (e["width_5"],)]


def event_problems(e, version=None, schema=SCHEMA):
    """What's wrong with one event's schema, type, keys and value types.

    version is the stream's start version: keys added after it may all be missing.
    """
    if not isinstance(e, dict) or list(e)[:2] != ["schema", "type"]:
        return ["doesn't start with schema and type"]
    if non_finite(e):
        return ["%s=%r isn't a finite number" % (k, e[k]) for k in non_finite(e)]
    number, table = schema_number(schema), key_table(schema)
    if not fits(e["schema"], "int") or e["schema"] != number:
        return ["schema isn't %d" % number]
    if not isinstance(e["type"], str) or e["type"] not in table:
        return ["unknown type %r" % (e["type"],)]
    keys = table[e["type"]]
    added = ADDED_IN.get(e["type"], {})
    # Only schema 1 spans releases from before a key was added.
    older = [k for k, v in added.items() if number == 1 and version is not None and version < v]
    if list(e)[2:] not in ([k for k, _ in keys], [k for k, _ in keys if k not in older]):
        return ["keys %s, want %s" % (list(e)[2:], [k for k, _ in keys])]
    out = ["%s=%r isn't %s" % (k, e[k], t) for k, t in keys if k in e and not fits(e[k], t)]
    if not out and e["type"] == "ap" and "width" in e:
        out = ap_value_problems(e)
    if not out and e["type"] == "channel" and "pick_rule" in e:
        out = channel_value_problems(e)
    if not out and e["type"] == "analysis" and "width_5" in e:
        out = analysis_value_problems(e)
    return out


def cycle_problems(group):
    body = [e for e in group if e["type"] != "dropped"]
    types = [e["type"] for e in body]
    out = []
    if types != sorted(types, key=ORDER.get):
        out.append("out of order: %s" % types)
    if len({e["cycle"] for e in body}) > 1:
        out.append("mixed cycle numbers")
    if len(body) < len(group):
        return out  # the lost event may be any of them
    if types[0] != "scan" or types[-1] != "analysis" or types.count("link") != 1:
        return out + ["not scan, ap*, link, channel*, analysis: %s" % types]
    aps = [e for e in body if e["type"] == "ap"]
    link = body[types.index("link")]
    analysis = body[-1]
    if len(aps) != body[0]["ap_count"]:
        out.append("%d ap lines, ap_count %d" % (len(aps), body[0]["ap_count"]))
    if analysis["excluded_aps"] != sum(a["same_router"] for a in aps):
        out.append("excluded_aps isn't the same_router count")
    if analysis["excluded_bssid"] != (link["bssid"] if link["connected"] else None):
        out.append("excluded_bssid isn't the link's bssid")
    for a in aps:
        if a["own"] != (link["connected"] and a["bssid"] == link["bssid"]):
            out.append("own doesn't match the link for %s" % a["bssid"])
        if a["own"] > a["same_radio"] or a["same_radio"] > a["same_router"]:
            out.append("own, same_radio, same_router don't nest for %s" % a["bssid"])
    return out


def stream_problems(events, schema=SCHEMA):
    """What's wrong with a whole stream, as "line N: ..." strings."""
    out, groups, cur, last_cycle = [], [], None, None
    start = events[0] if events and type_of(events[0]) == "start" else None
    version = version_of(start)
    for n, e in enumerate(events, 1):
        bad = event_problems(e, version, schema)
        if bad:
            out += ["line %d: %s" % (n, p) for p in bad]
            continue
        t = e["type"]
        after_loss = n > 1 and type_of(events[n - 2]) == "dropped"
        lossy = cur is not None and any(x["type"] == "dropped" for _, x in cur)
        if t == "dropped":
            if cur is not None:
                cur.append((n, e))
            continue
        # A loss can take the end of one cycle and the start of the next.
        new = t in ("scan", "scan_failed") or cur is None or (
            t in ORDER and lossy and e["cycle"] != cycle_of(cur))
        if t in ORDER or t == "scan_failed":
            if new:
                if cur is not None and not lossy:
                    out.append("line %d: cycle %d not closed" % (n, cycle_of(cur)))
                if t not in ("scan", "scan_failed") and not after_loss:
                    out.append("line %d: %s outside a cycle" % (n, t))
                if last_cycle is not None and e["cycle"] <= last_cycle:
                    out.append("line %d: cycle %d after %d" % (n, e["cycle"], last_cycle))
                last_cycle = e["cycle"]
                cur = None
                if t != "scan_failed":
                    cur = [(n - 1, events[n - 2])] if t != "scan" and after_loss else []
                    cur.append((n, e))
                    groups.append(cur)
            else:
                cur.append((n, e))
            if t == "analysis":
                cur = None
            continue
        if cur is not None and not lossy:
            out.append("line %d: %s inside cycle %d" % (n, t, cycle_of(cur)))
        cur = None
        nxt = type_of(events[n]) if n < len(events) else None
        if t == "start" and n != 1:
            out.append("line %d: start isn't first" % n)
        if t == "shutdown" and n != len(events):
            out.append("line %d: shutdown isn't last" % n)
        if t == "overrun" and nxt not in (None, "scan", "scan_failed", "dropped"):
            out.append("line %d: overrun not followed by a cycle" % n)
    for g in groups:
        out += ["line %d: %s" % (g[0][0], p) for p in cycle_problems([e for _, e in g])]
    return out


def capture_problems(events, current=SCHEMA):
    """stream_problems against the schema number the capture's lines carry."""
    numbers = {e["schema"] for e in events if isinstance(e, dict)
               and type(e.get("schema")) is int}
    if len(numbers) > 1:
        return ["lines carry more than one schema: %s" % sorted(numbers)]
    try:
        schema = load_number(numbers.pop(), current) if numbers else current
    except ValueError as e:
        return [str(e)]
    return stream_problems(events, schema)


def rebuild_problems(events, constants=None):
    """Channel scores that the loads and two constants don't give within 0.1.

    constants is a start event's overlap_factor and half_load, by default the capture's own start.
    None when there is neither, or no channel line carries the loads.
    """
    start = events[0] if events and type_of(events[0]) == "start" else None
    start = constants if constants is not None else start
    if start is None or "overlap_factor" not in start or not any(
            type_of(e) == "channel" and "same_load" in e for e in events):
        return None
    out = []
    for n, e in enumerate(events, 1):
        if type_of(e) != "channel":
            continue
        if type(e["score"]) not in (int, float) or not math.isfinite(e["score"]):
            out.append("line %d: score %r isn't a finite number" % (n, e["score"]))
            continue
        load = e["same_load"] + e["cover_load"] + start["overlap_factor"] * e["overlap_load"]
        want = 100 / (1 + load / start["half_load"])
        if abs(e["score"] - want) > 0.1:
            out.append("line %d: score %r, the loads give %.2f" % (n, e["score"], want))
    return out


# The 5 GHz blocks of each width, by their lowest channel.
BLOCK_STARTS = {40: (36, 44, 52, 60, 100, 108, 116, 124, 132, 140, 149, 157, 165, 173),
                80: (36, 52, 100, 116, 132, 149, 165),
                160: (36, 100, 149)}


CHANNELS_5 = (*range(36, 65, 4), *range(100, 145, 4), *range(149, 178, 4))


def block(ch, width):
    """The 5 GHz channels of ch's block at width, or () when it is in none."""
    if ch not in CHANNELS_5:
        return ()
    if width == 20:
        return (ch,)
    n = width // 20
    return next((tuple(s + 4 * k for k in range(n)) for s in BLOCK_STARTS.get(width, ())
                 if s <= ch < s + 4 * n), ())


def is_radar(ch):
    return 52 <= ch <= 144


def whole_cycles(events):
    """{cycle: (channel lines, analysis)}, leaving out a cycle without its analysis or with a
    dropped line among its channel and analysis lines."""
    groups, after_drop = {}, False
    for e in events:
        t = type_of(e)
        if t in ("channel", "analysis"):
            g = groups.setdefault(e["cycle"], {"channels": [], "analysis": None, "lossy": False})
            g["lossy"] |= after_drop
            if t == "channel":
                g["channels"].append(e)
            else:
                g["analysis"] = e
        after_drop = t == "dropped"
    return {n: (g["channels"], g["analysis"]) for n, g in groups.items()
            if g["analysis"] is not None and not g["lossy"]}


def best_problems(n, analysis, lines, ch_key, score_key):
    """ch_key and score_key must name the highest wide_score among lines, or both be null."""
    scored = [e for e in lines if e["wide_score"] is not None]
    want = max((e["wide_score"] for e in scored), default=None)
    got = (analysis[ch_key], analysis[score_key])
    if want is None:
        ok = got == (None, None)
    else:
        ok = got[1] == want and got[0] in {e["ch"] for e in scored if e["wide_score"] == want}
    return [] if ok else ["cycle %d: %s %r and %s %r, the highest wide_score is %r"
                          % (n, ch_key, got[0], score_key, got[1], want)]


def wide_problems(events):
    """What in each whole schema 2 cycle breaks the wide scores, the 5 GHz pick rules or the
    picks, as a reader can check them from the lines."""
    out = []
    for n, (channels, a) in whole_cycles(events).items():
        width = a["width_5"]
        five = {e["ch"]: e for e in channels if e["band"] == "5"}
        for e in five.values():
            chs = block(e["ch"], width)
            want = min(five[c]["score"] for c in chs) if chs and all(c in five for c in chs) \
                else None
            if e["wide_score"] != want:
                out.append("cycle %d ch %d: wide_score %r, its block at %r MHz gives %r"
                           % (n, e["ch"], e["wide_score"], width, want))
            rule = "radar" if any(is_radar(c) for c in chs + (e["ch"],)) else None
            if e["pick_rule"] != rule:
                out.append("cycle %d ch %d: pick_rule %r at %r MHz, want %r"
                           % (n, e["ch"], e["pick_rule"], width, rule))
        out += best_problems(n, a, [e for e in five.values()
                                    if e["pick_rule"] != "radar" or a["radar_5"]],
                             "best_5_ch", "best_5_score")
        out += best_problems(n, a, [e for e in five.values() if e["pick_rule"] == "radar"],
                             "best_5_radar_ch", "best_5_radar_score")
        # Both picks use the same tie-breakers.
        pick = five.get(a["best_5_ch"])
        if pick and pick["pick_rule"] == "radar" and a["best_5_radar_ch"] != a["best_5_ch"]:
            out.append("cycle %d: best_5_ch %r has the radar rule, best_5_radar_ch is %r"
                       % (n, a["best_5_ch"], a["best_5_radar_ch"]))
        lines_24 = {e["ch"] for e in channels if e["band"] == "2.4"}
        if a["best_24_ch"] is not None and a["best_24_ch"] not in lines_24:
            out.append("cycle %d: best_24_ch %r has no channel line" % (n, a["best_24_ch"]))
        if lines_24 & {1, 6, 11} and a["best_24_ch"] not in (1, 6, 11):
            out.append("cycle %d: best_24_ch %r isn't 1, 6 or 11" % (n, a["best_24_ch"]))
    return out


def load_all(paths=CAPTURES):
    events = {}
    for path in paths:
        with open(path, encoding="utf-8") as f:
            events[os.path.basename(path)] = parse_capture(os.path.basename(path), f)
    return events


EVENTS = load_all()


def made_up_next(schema):
    """An in-memory next schema: every event's schema const raised, a key added at the end."""
    out = copy.deepcopy(schema)
    number = schema_number(schema) + 1
    for e in out["$defs"].values():
        e["properties"]["schema"] = {"const": number}
    out["$defs"]["dropped"]["properties"]["extra"] = {"type": "integer"}
    out["$defs"]["dropped"]["required"].append("extra")
    return out


DEFAULTS = {
    "start": {"version": "1", "iface": "bcm0", "country": "CA", "radio_country": "CA",
              "period_ms": 10000, "wake_tolerance_ns": 0, "score_model": 2,
              "overlap_factor": 1.5, "half_load": 1.4},
    "scan": {"cycle": 1, "mono_ms": 1, "scan_ms": 1, "ap_count": 1, "truncated": False},
    "ap": {"cycle": 1, "bssid": "02:00:00:00:00:10", "ssid": "net-01", "freq": 2412, "ch": 1,
           "band": "2.4", "dbm": -40, "own": True, "same_radio": True, "same_router": True,
           "width": None, "center": None, "stations": None, "utilization": None},
    "link": {"cycle": 1, "connected": True, "wpa_state": "COMPLETED", "bssid": "02:00:00:00:00:10",
             "ssid": "net-01", "freq": 2412, "rssi": None, "linkspeed": None},
    "channel": {"cycle": 1, "ch": 1, "freq": 2412, "band": "2.4", "aps": 0, "avg_dbm": None,
                "max_dbm": None, "score": 100.0, "pick_rule": None,
                "same_radios": 0, "cover_radios": 0, "overlap_radios": 0, "same_load": 0.0,
                "cover_load": 0.0, "overlap_load": 0.0, "wide_score": 100.0},
    "analysis": {"cycle": 1, "best_24_ch": 1, "best_24_score": 100.0, "best_5_ch": None,
                 "best_5_score": None, "excluded_bssid": "02:00:00:00:00:10", "excluded_aps": 1,
                 "width_5": 80, "width_5_assumed": True, "radar_5": False,
                 "best_5_radar_ch": None, "best_5_radar_score": None},
    "scan_failed": {"cycle": 1, "reason": "SCAN request failed"},
    "overrun": {"skipped": 1, "total": 1},
    "dropped": {"count": 1},
    "shutdown": {"exit_code": 0},
}
CYCLE = [("scan", {}), ("ap", {}), ("link", {}), ("channel", {}), ("analysis", {})]


def stream(*specs):
    """Events from (type, {key: value}) pairs, over valid defaults."""
    return [dict({"schema": 2, "type": t}, **dict(DEFAULTS[t], **kv)) for t, kv in specs]


SCHEMA_1 = load_number(1)


def stream_1(*specs):
    """stream() as schema 1 lines: number 1 and only schema 1's keys."""
    keys = key_table(SCHEMA_1)
    return [{k: v for k, v in dict(e, schema=1).items()
             if k in ("schema", "type") or k in dict(keys[e["type"]])} for e in stream(*specs)]


class JsonlContractTest(unittest.TestCase):
    def test_captures_pass(self):
        for name, events in EVENTS.items():
            self.assertEqual(capture_problems(events), [], name)

    def test_capture_checked_against_its_own_schema(self):
        events = EVENTS["pi-capture.jsonl"]
        self.assertEqual({e["schema"] for e in events}, {schema_number(SCHEMA) - 1})
        self.assertEqual(capture_problems(events), [])
        problems = capture_problems([dict(e, schema=7) for e in events])
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("no schema 7", problems[0])
        problems = capture_problems([dict(e, schema=schema_number(SCHEMA)) if n % 2 else e
                                     for n, e in enumerate(events)])
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("more than one schema", problems[0])
        first = next(n for n, e in enumerate(events) if e["type"] == "ap")
        problems = capture_problems(events[:first] + [dict(events[first], dbm="x")]
                                    + events[first + 1:])
        self.assertTrue(any("dbm='x'" in p for p in problems), problems)

    def test_scores_rebuild(self):
        # One build writes all the goldens, so one without a start takes model-cycle's constants.
        model = EVENTS["model-cycle.jsonl"][0]
        self.assertTrue(type_of(model) == "start" and "overlap_factor" in model,
                        "model-cycle.jsonl has no start with the constants")
        rebuilt = {}
        for name, events in EVENTS.items():
            own = events[0] if type_of(events[0]) == "start" else None
            problems = rebuild_problems(events, None if own else model)
            if problems is not None:
                rebuilt[name] = problems
        self.assertIsNone(rebuild_problems(EVENTS["pi-capture.jsonl"], model))
        self.assertEqual(sorted(rebuilt), ["basic-cycle.jsonl", "edge-cycle.jsonl",
                                           "escaped-cycle.jsonl", "model-cycle.jsonl",
                                           "pi-model2.jsonl", "pick-cycles.jsonl"])
        for name, problems in rebuilt.items():
            self.assertEqual(problems, [], name)
        # An empty channel at 100.0: a load of 0.01 takes it to about 99.3.
        events = copy.deepcopy(EVENTS["model-cycle.jsonl"])
        empty = next(e for e in events if type_of(e) == "channel" and e["ch"] == 149)
        self.assertEqual(empty["score"], 100.0)
        empty["same_load"] += 0.01
        self.assertEqual(len(rebuild_problems(events)), 1)

    def test_wide_scores(self):
        checked = []
        for name, events in EVENTS.items():
            if {e["schema"] for e in events} == {2}:
                checked.append(name)
                self.assertEqual(wide_problems(events), [], name)
        self.assertEqual(sorted(checked), ["basic-cycle.jsonl", "edge-cycle.jsonl",
                                           "escaped-cycle.jsonl", "model-cycle.jsonl",
                                           "pi-model2.jsonl", "pick-cycles.jsonl"])
        cycles = whole_cycles(EVENTS["pick-cycles.jsonl"])
        self.assertEqual(sorted(cycles), [1, 2, 3, 4, 5, 6, 7])
        rescore = load_all(glob.glob(os.path.join(ROOT, "tests", "fixtures", "rescore", "*.jsonl")))
        checked = sorted(name for name, events in rescore.items()
                         if {e["schema"] for e in events} == {2})
        self.assertEqual(checked, ["dropped-ap.jsonl", "missing-link.jsonl", "radar-pick.jsonl"])
        for name in checked:
            self.assertEqual(wide_problems(rescore[name]), [], name)

    def test_rebuild_tolerance(self):
        def problems(ch, score):
            events = copy.deepcopy(EVENTS["model-cycle.jsonl"])
            e = next(e for e in events if type_of(e) == "channel" and e["ch"] == ch)
            e["score"] = score(e["score"])
            return rebuild_problems(events)

        # Channel 149 rebuilds to 100.0, channel 44 to about 40.58.
        for score in (100.0, 99.95):
            self.assertEqual(problems(149, lambda _: score), [], score)
        self.assertEqual(len(problems(149, lambda _: 99.8)), 1)
        self.assertEqual(len(problems(44, lambda s: s + 0.2)), 1)

    def test_rebuild_uses_the_constants_given(self):
        start = copy.deepcopy(EVENTS["model-cycle.jsonl"][0])
        ch44 = copy.deepcopy(next(e for e in EVENTS["model-cycle.jsonl"]
                                  if type_of(e) == "channel" and e["ch"] == 44))
        # 100 / (1 + (0.5 + 0.8 + 2 * 0.5) / 1) is 30.3, and 40.6 under 1.5 and 1.4.
        other = dict(start, overlap_factor=2.0, half_load=1.0)
        events = [other, dict(ch44, score=30.3)]
        self.assertEqual(rebuild_problems(events), [])
        self.assertEqual(len(rebuild_problems(events, start)), 1)

    def test_rebuild_heavy_load(self):
        start = EVENTS["model-cycle.jsonl"][0]
        heavy = dict(DEFAULTS["channel"], schema=2, type="channel", same_load=3000.0)
        self.assertEqual(rebuild_problems([start, dict(heavy, score=0.0)]), [])
        self.assertEqual(len(rebuild_problems([start, dict(heavy, score=0.5)])), 1)

    def test_rebuild_rejects_nan(self):
        events = copy.deepcopy(EVENTS["model-cycle.jsonl"])
        next(e for e in events if type_of(e) == "channel" and e["ch"] == 149)["score"] = \
            float("nan")
        problems = rebuild_problems(events)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("finite", problems[0])

    def test_non_finite_numbers_rejected(self):
        with open(os.path.join(ROOT, "tests", "fixtures", "jsonl", "model-cycle.jsonl"),
                  encoding="utf-8") as f:
            lines = f.read().splitlines()
        n = next(i for i, line in enumerate(lines) if '"ch":44,"freq"' in line
                 and '"type":"channel"' in line)
        lines[n] = lines[n].replace('"same_load":0.5000', '"same_load":1e400') \
            .replace('"score":40.6', '"score":0.0')
        with self.assertRaises(ValueError) as cm:
            parse_capture("model-cycle.jsonl", lines)
        self.assertIn("model-cycle.jsonl:%d: same_load isn't a finite number" % (n + 1),
                      str(cm.exception))
        for key in ("same_load", "overlap_load"):
            with self.subTest(key):
                events = copy.deepcopy(EVENTS["model-cycle.jsonl"])
                e = next(e for e in events if type_of(e) == "channel" and e["ch"] == 44)
                e[key] = float("inf")
                if key == "same_load":
                    e["score"] = 0.0
                problems = capture_problems(events)
                self.assertEqual(problems, ["line %d: %s=inf isn't a finite number"
                                            % (n + 1, key)], problems)

    def test_load_all_rejects_non_finite(self):
        for text, what in (('{"schema":2,"type":"dropped","count":NaN}', "NaN is not JSON"),
                           ('{"schema":2,"type":"dropped","count":1e400}',
                            "count isn't a finite number")):
            with self.subTest(what), tempfile.TemporaryDirectory() as d:
                path = os.path.join(d, "bad.jsonl")
                with open(path, "w", encoding="utf-8") as f:
                    f.write('{"schema":2,"type":"dropped","count":1}\n' + text + "\n")
                with self.assertRaises(ValueError) as cm:
                    load_all([path])
                self.assertIn("bad.jsonl:2: " + what, str(cm.exception))

    def test_schema_2_capture_needs_added_keys(self):
        events = copy.deepcopy(EVENTS["model-cycle.jsonl"])
        self.assertEqual(events[0]["version"], "0.0.0")
        ap = next(e for e in events if type_of(e) == "ap")
        for k in ADDED_IN["ap"]:
            del ap[k]
        self.assertTrue(any("keys" in p for p in capture_problems(events)))

    def test_loader_rejects_nan(self):
        with self.assertRaises(ValueError) as cm:
            parse_capture("x.jsonl", ['{"schema":2,"type":"dropped","count":1}',
                                      '{"schema":2,"type":"dropped","count":NaN}'])
        self.assertIn("x.jsonl:2: NaN is not JSON", str(cm.exception))

    def test_pi_captures_have_cycles(self):
        pis = {name: ev for name, ev in EVENTS.items() if name.startswith("pi-")}
        self.assertTrue(pis)
        for name, events in pis.items():
            types = [e["type"] for e in events]
            self.assertGreater(types.count("analysis"), 1, name)
            self.assertEqual([t for t in types if t in ("start", "shutdown")],
                             ["start", "shutdown"], name)

    def test_pi_widths_has_wide(self):
        aps = [e for e in EVENTS["pi-widths.jsonl"] if e["type"] == "ap"]
        self.assertTrue(aps)
        for e in aps:
            self.assertLessEqual(set(ADDED_IN["ap"]), set(e), e)
        self.assertTrue(any((e["width"] or 0) > 20 for e in aps))

    def test_pi_model2_has_every_part(self):
        events = EVENTS["pi-model2.jsonl"]
        channels = [e for e in events if e["type"] == "channel"]
        for key in ("same_radios", "cover_radios", "overlap_radios"):
            self.assertTrue(any(e[key] for e in channels), key)
        self.assertEqual({e["pick_rule"] for e in channels}, {None, "radar", "not_1_6_11"})
        self.assertEqual({e["width_5_assumed"] for e in events if e["type"] == "analysis"},
                         {True, False})

    def test_anonymized(self):
        for name, events in EVENTS.items():
            for n, e in enumerate(events, 1):
                where = "%s:%d" % (name, n)
                for key in ("bssid", "excluded_bssid"):
                    if e.get(key) is not None:
                        self.assertRegex(e[key], ANON_MAC_RE, where)
                if e.get("ssid") is not None and name not in SYNTHETIC_SSIDS:
                    self.assertRegex(e["ssid"], ANON_SSID, where)


class CheckerTest(unittest.TestCase):
    def assertBroken(self, specs, what):
        problems = stream_problems(stream(*specs))
        self.assertTrue(any(what in p for p in problems), problems)

    def test_valid(self):
        good = [("start", {})] + CYCLE + [("overrun", {}), ("scan_failed", {"cycle": 3}),
                                          ("shutdown", {})]
        self.assertEqual(stream_problems(stream(*good)), [])
        self.assertEqual(stream_problems(stream(*good[:-1], ("dropped", {}))), [])
        self.assertEqual(rebuild_problems(stream(*good)), [])

    def test_band_values(self):
        self.assertBroken([CYCLE[0], ("ap", {"band": "6"})] + CYCLE[2:], "isn't band")

    def test_lost_scan_link_or_analysis_pass(self):
        nxt = [(t, {"cycle": 2}) for t, _ in CYCLE]
        for i in (0, 2, 4):
            lossy = CYCLE[:i] + [("dropped", {})] + CYCLE[i + 1:] + nxt
            self.assertEqual(stream_problems(stream(*lossy)), [], i)

    def test_loss_across_two_cycles_passes(self):
        for cut in (1, 2, 4):
            lossy = CYCLE[:2] + [("dropped", {})] + [(t, {"cycle": 2}) for t, _ in CYCLE[cut:]]
            self.assertEqual(stream_problems(stream(*lossy)), [], cut)

    def test_lost_scan_after_overrun_passes(self):
        lossy = CYCLE + [("overrun", {}), ("dropped", {})] + [
            (t, {"cycle": 3}) for t, _ in CYCLE[1:]]
        self.assertEqual(stream_problems(stream(*lossy)), [])
        self.assertEqual(stream_problems(stream(("overrun", {}), ("dropped", {}),
                                                ("shutdown", {}))), [])

    def test_event_inside_cycle(self):
        for t in ("start", "shutdown", "overrun"):
            self.assertBroken(CYCLE[:2] + [(t, {})] + CYCLE[2:], "inside cycle")

    def test_cycle_structure(self):
        self.assertBroken(CYCLE[:2] + CYCLE, "not closed")
        self.assertBroken(CYCLE + [("ap", {"cycle": 2})], "outside a cycle")
        self.assertBroken(CYCLE[:2] + CYCLE[3:], "not scan, ap*, link")
        self.assertBroken(CYCLE[:3] + [("link", {})] + CYCLE[3:], "not scan, ap*, link")
        self.assertBroken(CYCLE[:2] + [("link", {"cycle": 2})] + CYCLE[3:], "mixed cycle")

    def test_ap_count(self):
        self.assertBroken([("scan", {"ap_count": 2})] + CYCLE[1:], "ap_count 2")

    def test_relations(self):
        self.assertBroken(CYCLE[:4] + [("analysis", {"excluded_aps": 0})], "same_router count")
        self.assertBroken(CYCLE[:4] + [("analysis", {"excluded_bssid": None})], "excluded_bssid")
        self.assertBroken([CYCLE[0], ("ap", {"own": False})] + CYCLE[2:], "own doesn't match")
        self.assertBroken([CYCLE[0], ("ap", {"same_radio": False})] + CYCLE[2:], "don't nest")
        self.assertBroken([CYCLE[0], ("ap", {"same_router": False})] + CYCLE[2:], "don't nest")

    def test_order_and_cycle_numbers(self):
        self.assertBroken([CYCLE[0], CYCLE[2], CYCLE[1]] + CYCLE[3:], "out of order")
        self.assertBroken(CYCLE + [("scan_failed", {"cycle": 1})], "cycle 1 after 1")

    def test_start_and_shutdown_placement(self):
        self.assertBroken(CYCLE + [("start", {})], "start isn't first")
        self.assertBroken([("shutdown", {})] + CYCLE, "shutdown isn't last")
        self.assertBroken(CYCLE + [("shutdown", {}), ("dropped", {})], "shutdown isn't last")

    def test_overrun_placement(self):
        self.assertBroken([("overrun", {}), ("channel", {})], "overrun not followed")

    def without_added(self, events, keys=tuple(ADDED_IN["ap"])):
        for e in events:
            if e["type"] == "ap":
                for k in keys:
                    del e[k]
        return events

    def test_older_stream_may_omit_added_keys(self):
        for version in ("1.0.1", "2.0.0", "2.0.1"):
            events = self.without_added(stream_1(("start", {"version": version}), *CYCLE))
            self.assertEqual(stream_problems(events, SCHEMA_1), [], version)
        self.assertEqual(stream_problems(stream_1(("start", {"version": "2.0.0"}), *CYCLE),
                                         SCHEMA_1), [])

    def test_older_stream_with_some_added_keys_fails(self):
        events = self.without_added(stream_1(("start", {"version": "2.0.0"}), *CYCLE),
                                    ("center", "stations", "utilization"))
        self.assertTrue(any("keys" in p for p in stream_problems(events, SCHEMA_1)))

    def test_current_stream_needs_added_keys(self):
        for first in ([("start", {"version": "2.1.0"})], [("start", {"version": "2.1.1"})],
                      [("start", {"version": "2.10.0"})], []):
            events = self.without_added(stream_1(*first, *CYCLE))
            self.assertTrue(any("keys" in p for p in stream_problems(events, SCHEMA_1)), first)
        for first in ([("start", {"version": "2.0.0"})], [("start", {"version": "3.0.0"})], []):
            events = self.without_added(stream(*first, *CYCLE))
            self.assertTrue(any("keys" in p for p in stream_problems(events)), first)

    def test_values_are_checked_in_versioned_streams(self):
        for version in ("2.0.0", "2.1.0"):
            events = stream(("start", {"version": version}), CYCLE[0],
                            ("ap", {"width": 30, "center": 2412}), *CYCLE[2:])
            self.assertTrue(any("width 30" in p for p in stream_problems(events)), version)

    def test_added_in_matches_schema(self):
        req = required(SCHEMA)
        for t, keys in KEYS.items():
            optional = {k for k, _ in keys} - req[t]
            self.assertEqual(set(ADDED_IN.get(t, {})), optional, t)
        for k in ADDED_IN["ap"]:
            self.assertEqual(dict(KEYS["ap"])[k], "int?", k)

    def test_width_values(self):
        for w in (30, 0):
            self.assertBroken([CYCLE[0], ("ap", {"width": w, "center": 2412})] + CYCLE[2:],
                              "width")
        for w, c in ((20, 5180), (40, 5190), (80, 5210), (160, 5250)):
            self.assertEqual(stream_problems(stream(
                CYCLE[0], ("ap", {"band": "5", "freq": 5180, "width": w, "center": c}),
                *CYCLE[2:])), [], w)
        self.assertEqual(stream_problems(stream(
            CYCLE[0], ("ap", {"freq": 2437, "width": 40, "center": 2447}), *CYCLE[2:])), [])

    def test_width_and_center_null_together(self):
        self.assertBroken([CYCLE[0], ("ap", {"width": 20})] + CYCLE[2:], "width and center")
        self.assertBroken([CYCLE[0], ("ap", {"center": 2412})] + CYCLE[2:], "width and center")

    def test_center_must_contain_freq(self):
        def ap(freq, width, center, band="5"):
            return stream_problems(stream(CYCLE[0], ("ap", {
                "band": band, "freq": freq, "width": width, "center": center}), *CYCLE[2:]))

        for freq in (5180, 5240):
            self.assertEqual(ap(freq, 80, 5210), [], freq)
        broken = (
            (5180, 80, 5290),        # beyond the channel
            (5180, 80, 5100),        # beyond the channel, below
            (5160, 80, 5210),        # odd multiple of 10 past the 10 MHz margin
            (5260, 80, 5210),        # the same, above
            (5175, 80, 5210),        # not an odd multiple of 10
            (5245, 80, 5210),
            (5180, 80, 5180),        # centred on its own primary
            (5180, 80, 5200),        # an even multiple of 10
            (5180, 20, 5190),        # 20 MHz centre must be the primary
        )
        for case in broken:
            self.assertTrue(any("don't contain freq" in p for p in ap(*case)), case)
        for case in ((2437, 40, 2437), (2437, 80, 2447), (2437, 80, 2437), (2437, 160, 2447)):
            self.assertTrue(any("don't contain freq" in p for p in ap(*case, band="2.4")), case)

    def test_utilization_range(self):
        for u in (101, -1):
            self.assertBroken([CYCLE[0], ("ap", {"stations": 1, "utilization": u})]
                              + CYCLE[2:], "utilization")
        for load in ({"stations": 0, "utilization": 0}, {"stations": 1, "utilization": 100}):
            self.assertEqual(stream_problems(stream(CYCLE[0], ("ap", load), *CYCLE[2:])), [])

    def test_stations_not_negative(self):
        self.assertBroken([CYCLE[0], ("ap", {"stations": -1, "utilization": 5})] + CYCLE[2:],
                          "negative")

    def test_load_keys_null_together(self):
        self.assertBroken([CYCLE[0], ("ap", {"stations": 1})] + CYCLE[2:], "stations and")
        self.assertBroken([CYCLE[0], ("ap", {"utilization": 1})] + CYCLE[2:], "stations and")

    def test_pick_rule_values(self):
        self.assertBroken(CYCLE[:3] + [("channel", {"pick_rule": "dfs"})] + CYCLE[4:],
                          "isn't radar, not_1_6_11 or null")

    def test_pick_rule_goes_with_its_channel(self):
        ch = {1: (2412, "2.4"), 3: (2422, "2.4"), 6: (2437, "2.4"), 36: (5180, "5"),
              52: (5260, "5"), 144: (5720, "5"), 149: (5745, "5")}

        def line(n, rule):
            return ("channel", {"ch": n, "freq": ch[n][0], "band": ch[n][1], "pick_rule": rule})

        for n, rule in ((3, None), (6, "not_1_6_11"), (1, "radar"), (52, None), (144, None),
                        (36, "not_1_6_11")):
            self.assertBroken(CYCLE[:3] + [line(n, rule)] + CYCLE[4:], "doesn't go with")
        for n, rule in ((1, None), (3, "not_1_6_11"), (36, None), (36, "radar"), (52, "radar"),
                        (144, "radar"), (149, None)):
            self.assertEqual(stream_problems(stream(*CYCLE[:3], line(n, rule), *CYCLE[4:])), [],
                             (n, rule))

    def test_24_wide_checked_in_a_lossy_cycle(self):
        line = ("channel", {"score": 100.0, "wide_score": 0.1})
        self.assertBroken(CYCLE[:3] + [line, ("dropped", {})],
                          "wide_score 0.1 isn't its score 100.0")

    def test_radar_outside_its_reach_checked_in_a_lossy_cycle(self):
        line = ("channel", {"ch": 149, "freq": 5745, "band": "5", "pick_rule": "radar"})
        self.assertBroken(CYCLE[:3] + [line, ("dropped", {})],
                          "pick_rule 'radar' doesn't go with ch 149")
        for ch in (36, 48):
            self.assertEqual(stream_problems(stream(*CYCLE[:3], (
                "channel", {"ch": ch, "freq": 5000 + 5 * ch, "band": "5", "pick_rule": "radar"}),
                *CYCLE[4:])), [], ch)

    def test_dfs_rule_checked_in_a_lossy_cycle(self):
        line = ("channel", {"ch": 52, "freq": 5260, "band": "5", "pick_rule": None})
        self.assertBroken(CYCLE[:3] + [line, ("dropped", {})],
                          "pick_rule None doesn't go with ch 52")

    def test_width_5_values(self):
        for width in (0, 30):
            events = copy.deepcopy(EVENTS["edge-cycle.jsonl"])
            events[-1]["width_5"] = width
            self.assertEqual(events[-1]["type"], "analysis")
            self.assertIn("line %d: width_5 %d isn't 20, 40, 80 or 160" % (len(events), width),
                          capture_problems(events))

    def test_radios_and_loads_not_negative(self):
        for key in ("same_radios", "cover_radios", "overlap_radios", "same_load", "cover_load",
                    "overlap_load"):
            self.assertBroken(CYCLE[:3] + [("channel", {key: -1})] + CYCLE[4:], key + " -1")

    def test_events_checked_alone(self):
        e = stream(("dropped", {}))[0]
        for bad, what in (({"type": "dropped", "schema": 2, "count": 1}, "schema and type"),
                          (dict(e, schema=3), "schema isn't 2"),
                          (dict(e, schema=True), "schema isn't 2"),
                          (dict(e, type="new"), "unknown type"),
                          ({"schema": 2, "type": "dropped", "n": 1}, "keys"),
                          (dict(e, count="1"), "isn't int"),
                          (dict(e, count=True), "isn't int"),
                          (None, "schema and type"),
                          (3, "schema and type"),
                          (dict(e, type=[]), "unknown type")):
            problems = stream_problems([bad, e])
            self.assertTrue(any(what in p for p in problems), (bad, problems))
        self.assertEqual(stream_problems([dict(e, count=1)]), [])

    def test_schema_number_must_be_an_int(self):
        problems = stream_problems([dict(e, schema=2.0) for e in stream(*CYCLE)])
        self.assertTrue(problems and all("schema isn't 2" in p for p in problems), problems)
        events = list(EVENTS["pi-capture.jsonl"])
        events[1] = dict(events[1], schema=True)
        problems = capture_problems(events)
        self.assertIn("line 2: schema isn't 1", problems)

def freq_of(ch):
    return 2407 + 5 * ch if ch < 36 else 5000 + 5 * ch


# ch: (score, wide_score, pick_rule) at 80 MHz. 52 and 149 have no whole block.
WIDE_LINES = {1: (90.0, 90.0, None), 3: (95.0, 95.0, "not_1_6_11"),
              36: (80.0, 60.0, None), 40: (70.0, 60.0, None), 44: (90.0, 60.0, None),
              48: (60.0, 60.0, None), 52: (100.0, None, "radar"),
              100: (95.0, 95.0, "radar"), 104: (96.0, 95.0, "radar"), 108: (97.0, 95.0, "radar"),
              112: (98.0, 95.0, "radar"), 149: (50.0, None, None)}
WIDE_ANALYSIS = {"best_24_ch": 1, "best_24_score": 90.0, "best_5_ch": 48, "best_5_score": 60.0,
                 "width_5": 80, "radar_5": False, "best_5_radar_ch": 100,
                 "best_5_radar_score": 95.0}


def wide_stream(lines=WIDE_LINES, **analysis):
    """One cycle's channel lines and analysis."""
    return stream(*[("channel", {"ch": ch, "freq": freq_of(ch), "band": "2.4" if ch < 36 else "5",
                                 "score": s, "wide_score": w, "pick_rule": r})
                    for ch, (s, w, r) in lines.items()],
                  ("analysis", dict(WIDE_ANALYSIS, **analysis)))


class WideTest(unittest.TestCase):
    def assertWide(self, events, what):
        problems = wide_problems(events)
        self.assertTrue(any(what in p for p in problems), problems)

    def lines(self, **changed):
        return {**WIDE_LINES, **{int(ch[2:]): v for ch, v in changed.items()}}

    def test_valid(self):
        self.assertEqual(wide_problems(wide_stream()), [])
        # 160 MHz: 36's block holds radar channels, so all eight carry the radar rule.
        wide = {ch: (100.0, 100.0, "radar") for ch in range(36, 68, 4)}
        self.assertEqual(wide_problems(wide_stream(
            {**wide, 100: (90.0, None, "radar")}, width_5=160, radar_5=True, best_5_ch=36,
            best_5_score=100.0, best_5_radar_ch=36, best_5_radar_score=100.0, best_24_ch=None,
            best_24_score=None)), [])
        no_radar = {ch: v for ch, v in WIDE_LINES.items() if not 100 <= ch <= 112}
        self.assertEqual(wide_problems(wide_stream(no_radar, best_5_radar_ch=None,
                                                   best_5_radar_score=None)), [])

    def test_channel_outside_any_block(self):
        events = copy.deepcopy(EVENTS["basic-cycle.jsonl"])
        i, ch36 = next((i, e) for i, e in enumerate(events)
                       if type_of(e) == "channel" and e["ch"] == 36)
        self.assertIsNotNone(ch36["wide_score"])
        events.insert(i + 1, dict(ch36, ch=37, freq=5185))
        self.assertEqual(wide_problems(events), [
            "cycle 3 ch 37: wide_score %r, its block at 80 MHz gives None" % ch36["wide_score"]])
        path = os.path.join(ROOT, "tests", "fixtures", "rescore", "dropped-ap.jsonl")
        events = load_all([path])["dropped-ap.jsonl"]
        i, ch36 = next((i, e) for i, e in enumerate(events)
                       if type_of(e) == "channel" and e["ch"] == 36 and e["cycle"] == 2)
        events.insert(i + 1, dict(ch36, ch=37, freq=5185))
        self.assertEqual(wide_problems(events),
                         ["cycle 2 ch 37: wide_score 58.3, its block at 20 MHz gives None"])

    def test_5_wide_is_its_blocks_lowest(self):
        self.assertWide(wide_stream(self.lines(ch36=(80.0, 59.0, None))),
                        "ch 36: wide_score 59.0, its block at 80 MHz gives 60.0")
        self.assertWide(wide_stream(self.lines(ch149=(50.0, 50.0, None))),
                        "ch 149: wide_score 50.0, its block at 80 MHz gives None")

    def test_5_radar_rule(self):
        self.assertWide(wide_stream(self.lines(ch36=(80.0, 60.0, "radar"))),
                        "ch 36: pick_rule 'radar' at 80 MHz, want None")
        self.assertWide(wide_stream(self.lines(ch52=(100.0, None, None))),
                        "ch 52: pick_rule None at 80 MHz, want 'radar'")
        self.assertWide(wide_stream(width_5=160), "ch 36: pick_rule None at 160 MHz, want 'radar'")

    def test_best_5(self):
        for analysis in ({"best_5_score": 59.0}, {"best_5_ch": 149},
                         {"best_5_ch": 100, "best_5_score": 95.0}, {"radar_5": True}):
            self.assertWide(wide_stream(**analysis), "best_5_ch")

    def test_best_5_radar(self):
        no_radar = {ch: v for ch, v in WIDE_LINES.items() if not 100 <= ch <= 112}
        for lines, analysis in ((WIDE_LINES, {"best_5_radar_score": 96.0}),
                                (WIDE_LINES, {"best_5_radar_ch": None, "best_5_radar_score": None}),
                                (no_radar, {})):
            self.assertWide(wide_stream(lines, **analysis), "best_5_radar_ch")

    def test_best_24_is_1_6_or_11(self):
        self.assertWide(wide_stream(best_24_ch=3), "best_24_ch 3 isn't 1, 6 or 11")
        no_1 = {ch: v for ch, v in WIDE_LINES.items() if ch != 1}
        self.assertEqual(wide_problems(wide_stream(no_1, best_24_ch=3, best_24_score=95.0)), [])

    def test_20_mhz_block_is_the_channel(self):
        lines = {1: (90.0, 90.0, None), 36: (80.0, 80.0, None), 165: (50.0, 50.0, None)}
        analysis = {"width_5": 20, "best_5_ch": 36, "best_5_score": 80.0,
                    "best_5_radar_ch": None, "best_5_radar_score": None}
        self.assertEqual(wide_problems(wide_stream(lines, **analysis)), [])
        self.assertWide(wide_stream({**lines, 165: (50.0, 49.0, None)}, **analysis),
                        "ch 165: wide_score 49.0, its block at 20 MHz gives 50.0")

    def test_radar_pick_is_the_radar_best(self):
        for changed in ({"best_5_radar_ch": 56}, {"best_5_ch": 60}):
            events = copy.deepcopy(EVENTS["pick-cycles.jsonl"])
            a = next(e for e in events if type_of(e) == "analysis" and e["cycle"] == 5)
            self.assertEqual((a["best_5_ch"], a["best_5_radar_ch"]), (52, 52))
            a.update(changed)
            problems = wide_problems(events)
            self.assertEqual(len(problems), 1, problems)
            self.assertIn("has the radar rule, best_5_radar_ch is", problems[0])

    def test_best_24_has_a_line(self):
        events = copy.deepcopy(EVENTS["edge-cycle.jsonl"])
        self.assertEqual({e["ch"] for e in events if type_of(e) == "channel"}, {6})
        events[-1]["best_24_ch"] = 11
        self.assertEqual(wide_problems(events),
                         ["cycle %d: best_24_ch 11 has no channel line" % events[-1]["cycle"]])

    def test_cycle_without_analysis_skipped(self):
        events = wide_stream(self.lines(ch52=(100.0, 59.0, None)))[:-1]
        self.assertEqual(wide_problems(events), [])
        self.assertTrue(any("doesn't go with ch 52" in p for p in stream_problems(events)))

    def test_lossy_cycle_not_checked(self):
        events = wide_stream(self.lines(ch36=(80.0, 59.0, None)))
        self.assertEqual(wide_problems(events[:2] + stream(("dropped", {})) + events[2:]), [])


if __name__ == "__main__":
    unittest.main()
