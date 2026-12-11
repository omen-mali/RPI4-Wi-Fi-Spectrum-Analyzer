"""Checks every tests/fixtures/jsonl capture against docs/JSON-OUTPUT.md."""

import glob
import json
import os
import re
import unittest

from test_anonymize import ANON_MAC_RE

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CAPTURES = sorted(glob.glob(os.path.join(ROOT, "tests", "fixtures", "jsonl", "*.jsonl")))

# Each event type's keys after schema and type, in order, with their JSON
# types as docs/JSON-OUTPUT.md lists them. "?" marks a key that can be null.
KEYS = {
    "start": [("version", "str"), ("iface", "str"), ("country", "str"),
              ("radio_country", "str?"), ("period_ms", "int"), ("wake_tolerance_ns", "int")],
    "scan": [("cycle", "int"), ("mono_ms", "int"), ("scan_ms", "int"), ("ap_count", "int"),
             ("truncated", "bool")],
    "ap": [("cycle", "int"), ("bssid", "str"), ("ssid", "str"), ("freq", "int"), ("ch", "int"),
           ("band", "str"), ("dbm", "int"), ("own", "bool"), ("same_radio", "bool"),
           ("same_router", "bool")],
    "link": [("cycle", "int"), ("connected", "bool"), ("wpa_state", "str"), ("bssid", "str?"),
             ("ssid", "str?"), ("freq", "int?"), ("rssi", "int?"), ("linkspeed", "int?")],
    "channel": [("cycle", "int"), ("ch", "int"), ("freq", "int"), ("band", "str"), ("aps", "int"),
                ("avg_dbm", "int?"), ("max_dbm", "int?"), ("score", "num")],
    "analysis": [("cycle", "int"), ("best_24_ch", "int?"), ("best_24_score", "num?"),
                 ("best_5_ch", "int?"), ("best_5_score", "num?"), ("excluded_bssid", "str?"),
                 ("excluded_aps", "int")],
    "scan_failed": [("cycle", "int"), ("reason", "str")],
    "overrun": [("skipped", "int"), ("total", "int")],
    "dropped": [("count", "int")],
    "shutdown": [("exit_code", "int")],
}

TYPES = {"int": int, "num": (int, float), "str": str, "bool": bool}
ORDER = {"scan": 0, "ap": 1, "link": 2, "channel": 3, "analysis": 4}
ANON_SSID = re.compile(r"^(net-\d{2,})?$")
# Written by tests/test_events.c from synthetic SSIDs that exercise escaping.
SYNTHETIC_SSIDS = {"escaped-cycle.jsonl"}


def type_ok(value, spec):
    if spec.endswith("?"):
        if value is None:
            return True
        spec = spec[:-1]
    return isinstance(value, TYPES[spec]) and (spec == "bool" or not isinstance(value, bool))


def type_of(e):
    return e.get("type") if isinstance(e, dict) else None


def cycle_of(group):
    return next(e["cycle"] for _, e in group if e["type"] != "dropped")


def event_problems(e):
    """What's wrong with one event's schema, type, keys and value types."""
    if not isinstance(e, dict) or list(e)[:2] != ["schema", "type"]:
        return ["doesn't start with schema and type"]
    if not type_ok(e["schema"], "int") or e["schema"] != 1:
        return ["schema isn't 1"]
    if not isinstance(e["type"], str) or e["type"] not in KEYS:
        return ["unknown type %r" % (e["type"],)]
    keys = KEYS[e["type"]]
    if list(e)[2:] != [k for k, _ in keys]:
        return ["keys %s, want %s" % (list(e)[2:], [k for k, _ in keys])]
    return ["%s=%r isn't %s" % (k, e[k], t) for k, t in keys if not type_ok(e[k], t)]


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


def stream_problems(events):
    """What's wrong with a whole stream, as "line N: ..." strings."""
    out, groups, cur, last_cycle = [], [], None, None
    for n, e in enumerate(events, 1):
        bad = event_problems(e)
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


def load_all():
    events = {}
    for path in CAPTURES:
        with open(path, encoding="utf-8") as f:
            events[os.path.basename(path)] = [json.loads(line) for line in f]
    return events


EVENTS = load_all()

DEFAULTS = {
    "start": {"version": "1", "iface": "bcm0", "country": "CA", "radio_country": "CA",
              "period_ms": 10000, "wake_tolerance_ns": 0},
    "scan": {"cycle": 1, "mono_ms": 1, "scan_ms": 1, "ap_count": 1, "truncated": False},
    "ap": {"cycle": 1, "bssid": "02:00:00:00:00:10", "ssid": "net-01", "freq": 2412, "ch": 1,
           "band": "2.4", "dbm": -40, "own": True, "same_radio": True, "same_router": True},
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
            self.assertEqual(stream_problems(events), [], name)

    def test_pi_captures_have_cycles(self):
        pis = {name: ev for name, ev in EVENTS.items() if name.startswith("pi-")}
        self.assertTrue(pis)
        for name, events in pis.items():
            types = [e["type"] for e in events]
            self.assertGreater(types.count("analysis"), 1, name)
            self.assertEqual([t for t in types if t in ("start", "shutdown")],
                             ["start", "shutdown"], name)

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
