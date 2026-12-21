"""Checks every tests/fixtures/jsonl capture against the schema its lines' number names."""

import copy
import glob
import json
import os
import re
import unittest

from jsonl_schema import fits, key_table, load, load_number, required, schema_number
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


def event_problems(e, version=None, schema=SCHEMA):
    """What's wrong with one event's schema, type, keys and value types.

    version is the stream's start version: keys added after it may all be missing.
    """
    if not isinstance(e, dict) or list(e)[:2] != ["schema", "type"]:
        return ["doesn't start with schema and type"]
    number, table = schema_number(schema), key_table(schema)
    if not fits(e["schema"], "int") or e["schema"] != number:
        return ["schema isn't %d" % number]
    if not isinstance(e["type"], str) or e["type"] not in table:
        return ["unknown type %r" % (e["type"],)]
    keys = table[e["type"]]
    added = ADDED_IN.get(e["type"], {})
    older = [k for k, v in added.items() if version is not None and version < v]
    if list(e)[2:] not in ([k for k, _ in keys], [k for k, _ in keys if k not in older]):
        return ["keys %s, want %s" % (list(e)[2:], [k for k, _ in keys])]
    out = ["%s=%r isn't %s" % (k, e[k], t) for k, t in keys if k in e and not fits(e[k], t)]
    if not out and e["type"] == "ap" and "width" in e:
        out = ap_value_problems(e)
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


def load_all():
    events = {}
    for path in CAPTURES:
        with open(path, encoding="utf-8") as f:
            events[os.path.basename(path)] = [json.loads(line) for line in f]
    return events


EVENTS = load_all()


def made_up_2(schema):
    """An in-memory schema 2: every event's schema const raised, a key added at the end."""
    out = copy.deepcopy(schema)
    for e in out["$defs"].values():
        e["properties"]["schema"] = {"const": 2}
    out["$defs"]["dropped"]["properties"]["extra"] = {"type": "integer"}
    out["$defs"]["dropped"]["required"].append("extra")
    return out


DEFAULTS = {
    "start": {"version": "1", "iface": "bcm0", "country": "CA", "radio_country": "CA",
              "period_ms": 10000, "wake_tolerance_ns": 0},
    "scan": {"cycle": 1, "mono_ms": 1, "scan_ms": 1, "ap_count": 1, "truncated": False},
    "ap": {"cycle": 1, "bssid": "02:00:00:00:00:10", "ssid": "net-01", "freq": 2412, "ch": 1,
           "band": "2.4", "dbm": -40, "own": True, "same_radio": True, "same_router": True,
           "width": None, "center": None, "stations": None, "utilization": None},
    "link": {"cycle": 1, "connected": True, "wpa_state": "COMPLETED", "bssid": "02:00:00:00:00:10",
             "ssid": "net-01", "freq": 2412, "rssi": None, "linkspeed": None},
    "channel": {"cycle": 1, "ch": 1, "freq": 2412, "band": "2.4", "aps": 0, "avg_dbm": None,
                "max_dbm": None, "score": 90.0},
    "analysis": {"cycle": 1, "best_24_ch": 1, "best_24_score": 90.0, "best_5_ch": None,
                 "best_5_score": None, "excluded_bssid": "02:00:00:00:00:10", "excluded_aps": 1},
    "scan_failed": {"cycle": 1, "reason": "SCAN request failed"},
    "overrun": {"skipped": 1, "total": 1},
    "dropped": {"count": 1},
    "shutdown": {"exit_code": 0},
}
CYCLE = [("scan", {}), ("ap", {}), ("link", {}), ("channel", {}), ("analysis", {})]


def stream(*specs):
    """Events from (type, {key: value}) pairs, over valid defaults."""
    return [dict({"schema": 1, "type": t}, **dict(DEFAULTS[t], **kv)) for t, kv in specs]


class JsonlContractTest(unittest.TestCase):
    def test_captures_pass(self):
        for name, events in EVENTS.items():
            self.assertEqual(capture_problems(events), [], name)

    def test_capture_checked_against_its_own_schema(self):
        current = made_up_2(SCHEMA)
        self.assertEqual(capture_problems(EVENTS["basic-cycle.jsonl"], current), [])
        for name, events in EVENTS.items():
            self.assertEqual(capture_problems(events, current), [], name)
        events = EVENTS["basic-cycle.jsonl"]
        problems = capture_problems([dict(e, schema=7) for e in events], current)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("no schema 7", problems[0])
        problems = capture_problems([dict(e, schema=2) if n % 2 else e
                                     for n, e in enumerate(events)], current)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("more than one schema", problems[0])
        first = next(n for n, e in enumerate(events) if e["type"] == "ap")
        problems = capture_problems(events[:first] + [dict(events[first], dbm="x")]
                                    + events[first + 1:], current)
        self.assertTrue(any("dbm='x'" in p for p in problems), problems)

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

    def without_added(self, *specs):
        events = stream(*specs)
        for e in events:
            if e["type"] == "ap":
                for k in ADDED_IN["ap"]:
                    del e[k]
        return events

    def test_older_stream_may_omit_added_keys(self):
        for version in ("1.0.1", "2.0.0", "2.0.1"):
            events = self.without_added(("start", {"version": version}), *CYCLE)
            self.assertEqual(stream_problems(events), [], version)
        self.assertEqual(stream_problems(stream(("start", {"version": "2.0.0"}), *CYCLE)), [])

    def test_older_stream_with_some_added_keys_fails(self):
        events = stream(("start", {"version": "2.0.0"}), *CYCLE)
        for e in events:
            if e["type"] == "ap":
                for k in ("center", "stations", "utilization"):
                    del e[k]
        self.assertTrue(any("keys" in p for p in stream_problems(events)))

    def test_current_stream_needs_added_keys(self):
        for first in ([("start", {"version": "2.1.0"})], [("start", {"version": "2.1.1"})],
                      [("start", {"version": "2.10.0"})], []):
            events = self.without_added(*first, *CYCLE)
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

    def test_events_checked_alone(self):
        e = stream(("dropped", {}))[0]
        for bad, what in (({"type": "dropped", "schema": 1, "count": 1}, "schema and type"),
                          (dict(e, schema=2), "schema isn't 1"),
                          (dict(e, schema=True), "schema isn't 1"),
                          (dict(e, type="new"), "unknown type"),
                          ({"schema": 1, "type": "dropped", "n": 1}, "keys"),
                          (dict(e, count="1"), "isn't int"),
                          (dict(e, count=True), "isn't int"),
                          (None, "schema and type"),
                          (3, "schema and type"),
                          (dict(e, type=[]), "unknown type")):
            problems = stream_problems([bad, e])
            self.assertTrue(any(what in p for p in problems), (bad, problems))
        self.assertEqual(stream_problems([dict(e, count=1)]), [])

if __name__ == "__main__":
    unittest.main()
