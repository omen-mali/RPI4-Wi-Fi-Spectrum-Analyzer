"""Checks the -j format against the last release, so a break needs a schema bump."""

import copy
import os
import subprocess
import unittest

from jsonl_schema import (all_required, compared, key_table, load, load_number, order_problems,
                          pick_release, reader_problems, release_problems, required, schema_number,
                          table_problems, tagged_keys)
from test_jsonl_contract import ORDER, made_up_next

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CONTRACT_TEST = "tests/scripts/test_jsonl_contract.py"


def git(*args):
    # show() reads git's English messages.
    env = dict(os.environ, LC_ALL="C", LANGUAGE="C")
    return subprocess.run(["git", "-C", ROOT, *args], capture_output=True, text=True, env=env)


def git_out(*args):
    r = git(*args)
    if r.returncode:
        raise RuntimeError("git %s: %s" % (" ".join(args), r.stderr.strip()))
    return r.stdout


def show(tag, path):
    """The file at the tag, or None when the tag doesn't have it."""
    r = git("show", "%s:%s" % (tag, path))
    if r.returncode == 0:
        return r.stdout
    if "does not exist" in r.stderr or "exists on disk, but not in" in r.stderr:
        return None
    raise RuntimeError("git show %s:%s: %s" % (tag, path, r.stderr.strip()))


def changed(f, base=None):
    s = copy.deepcopy(load() if base is None else base)
    f(s["$defs"])
    return s


def drop(d, event, key):
    del d[event]["properties"][key]
    d[event]["required"].remove(key)


def swap(d, event, a, b):
    props = list(d[event]["properties"].items())
    i, j = [n for n, (k, _) in enumerate(props) if k in (a, b)]
    props[i], props[j] = props[j], props[i]
    d[event]["properties"] = dict(props)


class PickReleaseTest(unittest.TestCase):
    def test_pick_release(self):
        tags = ["v1.0.1", "v2.9.0", "v2.10.0", "v2.1.0-rc1", "vnext", "0.3.0"]
        self.assertEqual(pick_release(tags, set()), "v2.10.0")
        self.assertEqual(pick_release(tags, {"v2.10.0"}), "v2.9.0")

    def test_no_tag_fails(self):
        for tags, exclude in (([], set()), (["v2.0.0"], {"v2.0.0"})):
            with self.subTest(tags=tags):
                with self.assertRaises(LookupError) as cm:
                    pick_release(tags, exclude)
                self.assertIn("fetch-depth: 0", str(cm.exception))


class GitTest(unittest.TestCase):
    def test_git_errors_fail(self):
        with self.assertRaises(RuntimeError):
            git_out("tag", "--points-at", "no-such-ref")


class TaggedKeysTest(unittest.TestCase):
    def test_tagged_keys(self):
        keys = tagged_keys(show("v2.0.0", CONTRACT_TEST))
        self.assertEqual(len(keys), 10)
        self.assertEqual(keys["ap"][-1], ("same_router", "bool"))
        self.assertIn(("band", "band"), keys["channel"])
        self.assertIsNone(tagged_keys("x = 1\n"))


class ReaderProblemsTest(unittest.TestCase):
    def dropped(self, **kv):
        return dict({"schema": 2, "type": "dropped", "count": 1}, **kv)

    def test_reader_problems(self):
        schema = load()
        self.assertEqual(reader_problems(self.dropped(), schema), [])
        missing = self.dropped()
        del missing["count"]
        for label, e in (("unknown key", self.dropped(n=1)), ("missing", missing),
                         ("string", self.dropped(count="1")), ("bool", self.dropped(count=True))):
            with self.subTest(label):
                problems = reader_problems(e, schema)
                self.assertEqual(len(problems), 1, problems)
                self.assertIn("dropped.n:" if label == "unknown key" else "dropped.count:",
                              problems[0])
        ap = {"schema": 2, "type": "ap", "cycle": 1, "freq": 2412, "bssid": "02:00:00:00:00:10",
              "ssid": "net-01", "ch": 1, "band": "2.4", "dbm": -40, "own": True,
              "same_radio": True, "same_router": True}
        problems = reader_problems(ap, schema)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("order", problems[0])
        self.assertEqual(len(reader_problems({"schema": 2, "type": "hello"}, schema)), 1)
        self.assertEqual(len(reader_problems([1], schema)), 1)
        one = load_number(1)
        for bad, against in ((True, schema), (2.0, schema), ("2", schema), (3, schema),
                             (True, one)):
            with self.subTest(schema=bad, against=schema_number(against)):
                problems = reader_problems(self.dropped(schema=bad), against)
                self.assertEqual(len(problems), 1, problems)
                self.assertIn("dropped.schema:", problems[0])


class TableProblemsTest(unittest.TestCase):
    def setUp(self):
        self.current = load()
        self.table, self.req = key_table(self.current), required(self.current)

    def test_unchanged_passes(self):
        self.assertEqual(table_problems(self.table, self.req, self.current), [])
        v2 = tagged_keys(show("v2.0.0", CONTRACT_TEST))
        self.assertEqual(table_problems(v2, all_required(v2), load_number(1)), [])

    def test_breaks_caught(self):
        def future(required):
            def f(d):
                d["ap"]["properties"]["future"] = {"type": ["integer", "null"]}
                if required:
                    d["ap"]["required"].append("future")
            return f

        cases = {
            "shutdown": lambda d: d.pop("shutdown"),
            "overrun": lambda d: d.pop("overrun"),
            "scan.ap_count": lambda d: drop(d, "scan", "ap_count"),
            "ap.freq": lambda d: swap(d, "ap", "freq", "ch"),
            "link.rssi": lambda d: d["link"]["properties"].update(rssi={"type": "integer"}),
            "ap.dbm nullable": lambda d: d["ap"]["properties"].update(
                dbm={"type": ["integer", "null"]}),
            "ap.dbm number": lambda d: d["ap"]["properties"].update(dbm={"type": "number"}),
            "ap.dbm optional": lambda d: d["ap"]["required"].remove("dbm"),
            "ap.future": future(True),
        }
        for label, f in cases.items():
            with self.subTest(label):
                problems = table_problems(self.table, self.req, changed(f))
                self.assertEqual(len(problems), 1, problems)
                self.assertIn(label.split(" ")[0], problems[0])

    def test_band_retypes_caught(self):
        v2 = tagged_keys(show("v2.0.0", CONTRACT_TEST))
        cases = {
            "scan_failed.reason": lambda d: d["scan_failed"]["properties"].update(
                reason={"enum": ["2.4", "5"]}),
            "channel.band": lambda d: d["channel"]["properties"].update(band={"type": "string"}),
        }
        for where, f in cases.items():
            with self.subTest(where):
                problems = table_problems(v2, all_required(v2), changed(f, load_number(1)))
                self.assertEqual(len(problems), 1, problems)
                self.assertIn(where, problems[0])

    def test_optional_made_required(self):
        old = {**self.table, "ap": self.table["ap"] + [("future", "int?")]}
        req = {**self.req, "ap": set(self.req["ap"])}
        new = changed(lambda d: (d["ap"]["properties"].update(future={"type": ["integer", "null"]}),
                                 d["ap"]["required"].append("future")))
        problems = table_problems(old, req, new)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("ap.future: now required", problems[0])

    def test_compatible_additions_pass(self):
        def hello(d):
            d["hello"] = {"type": "object", "additionalProperties": True,
                          "properties": {"schema": {"const": 2}, "type": {"const": "hello"}},
                          "required": ["schema", "type"]}

        for f in (lambda d: d["ap"]["properties"].update(future={"type": ["integer", "null"]}),
                  hello):
            self.assertEqual(table_problems(self.table, self.req, changed(f)), [])


class ReleaseProblemsTest(unittest.TestCase):
    def test_schema_number_changes(self):
        current = load()
        skip, problems = release_problems("v2.0.0", None, key_table(load_number(1)), {}, current,
                                          ORDER)
        self.assertIn("raised from 1 to 2", skip)
        self.assertEqual(problems, [])
        raised = made_up_next(current)
        skip, problems = release_problems("v4.0.0", raised, None, {}, current, ORDER)
        self.assertIsNone(skip)
        self.assertTrue(any("lowered from 3 to 2" in p for p in problems), problems)

    def test_release_check_ignores_older_captures(self):
        now = schema_number(load())
        nxt = made_up_next(load())
        old = ['{"schema":%d,"type":"dropped","count":1,"n":2}' % now]
        new = ['{"schema":%d,"type":"dropped","count":1,"extra":1}' % (now + 1)]
        self.assertEqual(release_problems("v9.0.0", nxt, None, {"old.jsonl": old, "new.jsonl": new},
                                          nxt, ORDER), (None, []))
        bad = ['{"schema":%d,"type":"dropped","count":1}' % (now + 1)]
        skip, problems = release_problems("v9.0.0", nxt, None, {"old.jsonl": old, "new.jsonl": bad},
                                          nxt, ORDER)
        self.assertEqual(len(problems), 1, problems)
        self.assertTrue(problems[0].startswith("new.jsonl:1: "), problems)

    def test_compared(self):
        one, two, bad = ['{"schema":1,"type":"dropped"}'], ['{"schema":2}'], ["nope"]
        self.assertTrue(compared(one, 1))
        self.assertFalse(compared(one, 2))
        self.assertTrue(compared(one + two, 2))
        self.assertTrue(compared(bad, 2))
        self.assertTrue(compared([], 2))

    def test_empty_baseline_fails(self):
        self.assertEqual(release_problems("v1.0.1", None, None, {}, load(), ORDER),
                         (None, ["v1.0.1 has no schema or key table to compare with"]))

    def test_captures_read(self):
        current = load()
        for label, line, what in (
                ("unknown key", '{"schema":2,"type":"dropped","count":1,"n":2}', "dropped.n:"),
                ("NaN", '{"schema":2,"type":"dropped","count":NaN}', "NaN is not JSON"),
                ("duplicate key", '{"schema":2,"type":"dropped","count":1,"count":2}',
                 "duplicate key"),
                ("type not a string", '{"schema":2,"type":[],"cycle":1}', "unknown event type")):
            with self.subTest(label):
                skip, problems = release_problems("v9.0.0", current, None, {"x.jsonl": [line]},
                                                  current, ORDER)
                self.assertIsNone(skip)
                self.assertEqual(len(problems), 1, problems)
                self.assertTrue(problems[0].startswith("x.jsonl:1: "), problems)
                self.assertIn(what, problems[0])

    def test_null_line_reported(self):
        current = load()
        lines = ['{"schema":2,"type":"dropped","count":1}', "null"]
        skip, problems = release_problems("v9.0.0", current, None, {"x.jsonl": lines}, current,
                                          ORDER)
        self.assertEqual(problems, ["x.jsonl:2: not an object: None"])

    def test_cycle_order_reported(self):
        lines = ['{"schema":2,"type":"scan","cycle":1,"mono_ms":1,"scan_ms":1,"ap_count":0,'
                 '"truncated":false}', "not json",
                 '{"schema":2,"type":"analysis","cycle":1,"best_24_ch":null,"best_24_score":null,'
                 '"best_5_ch":null,"best_5_score":null,"excluded_bssid":null,"excluded_aps":0,'
                 '"width_5":80,"width_5_assumed":true,"radar_5":false,"best_5_radar_ch":null,'
                 '"best_5_radar_score":null}',
                 '{"schema":2,"type":"link","cycle":1,"connected":false,"wpa_state":"",'
                 '"bssid":null,"ssid":null,"freq":null,"rssi":null,"linkspeed":null}']
        current = load()
        skip, problems = release_problems("v9.0.0", current, None, {"x.jsonl": lines}, current,
                                          ORDER)
        self.assertEqual(len(problems), 2, problems)
        self.assertTrue(problems[0].startswith("x.jsonl:2: "), problems)
        self.assertIn("x.jsonl:4: link after analysis", problems[1])

    def test_captures_without_baseline_fail(self):
        line = '{"schema":2,"type":"dropped","count":1}'
        self.assertEqual(release_problems("v9.0.0", None, None, {"x.jsonl": [line]}, load(), ORDER),
                         (None, ["v9.0.0 has no schema or key table to compare with"]))

    def test_table_break_reported(self):
        with_gone = changed(lambda d: (d["dropped"]["properties"].update(gone={"type": "integer"}),
                                       d["dropped"]["required"].append("gone")))
        v2 = tagged_keys(show("v2.0.0", CONTRACT_TEST))
        v2_with_gone = {**v2, "dropped": v2["dropped"] + [("gone", "int")]}
        for label, tag_schema, tag_keys, current in (
                ("schema", with_gone, None, load()),
                ("key table", None, v2_with_gone, load_number(1))):
            with self.subTest(label):
                self.assertEqual(release_problems("v9.0.0", tag_schema, tag_keys, {}, current,
                                                  ORDER), (None, ["dropped.gone: removed"]))


class OrderProblemsTest(unittest.TestCase):
    def ev(self, t, cycle=1):
        return {"schema": 2, "type": t, "cycle": cycle}

    def test_order_problems(self):
        good = [self.ev("scan"), self.ev("ap"), self.ev("link"), {"schema": 2, "type": "dropped",
                "count": 1}, self.ev("channel"), self.ev("analysis"), self.ev("scan", 2)]
        self.assertEqual(order_problems({"x.jsonl": good}, ORDER), [])
        bad = [self.ev("scan"), self.ev("link"), self.ev("ap"), self.ev("analysis")]
        problems = order_problems({"x.jsonl": bad}, ORDER)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn("x.jsonl:3: ap after link", problems[0])
        tied = order_problems({"x.jsonl": [self.ev("link"), self.ev("channel")]},
                              {"link": 1, "channel": 1})
        self.assertEqual(len(tied), 1, tied)


class LastReleaseTest(unittest.TestCase):
    def test_last_release_compatible(self):
        tags = git_out("tag", "-l", "v*").split()
        on_head = set(git_out("tag", "--points-at", "HEAD").split())
        try:
            tag = pick_release(tags, on_head)
        except LookupError as e:
            self.fail(str(e))
        tag_schema = show(tag, "docs/jsonl.schema.json")
        source = show(tag, CONTRACT_TEST)
        listing = git_out("ls-tree", "-z", "--name-only", tag, "tests/fixtures/jsonl/")
        captures = {os.path.basename(p): show(tag, p).splitlines()
                    for p in listing.split("\0") if p.endswith(".jsonl")}
        skip, problems = release_problems(tag, load(tag_schema) if tag_schema else None,
                                          tagged_keys(source) if source else None,
                                          captures, load(), ORDER)
        if skip:
            self.skipTest(skip)
        self.assertEqual(problems, [], "against %s" % tag)
        used = sum(compared(lines, schema_number(load())) for lines in captures.values())
        print("\n  compared with %s: %d of %d captures" % (tag, used, len(captures)), end=" ")


if __name__ == "__main__":
    unittest.main()
