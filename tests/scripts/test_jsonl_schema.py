"""Checks docs/jsonl.schema.json and the helpers that read it."""

import json
import os
import re
import tempfile
import unittest

from jsonl_schema import (DIALECT, SCHEMA_PATH, doc_table, frozen_problems, key_table, load,
                          load_number, pick_release, schema_number)
from test_jsonl_contract import made_up_next
from test_jsonl_release import changed, drop, git_out, show, swap

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
DOC = os.path.join(ROOT, "docs", "JSON-OUTPUT.md")


def raw():
    with open(SCHEMA_PATH, encoding="utf-8") as f:
        return json.load(f)


class SchemaTest(unittest.TestCase):
    def test_schema_number_matches_c(self):
        with open(os.path.join(ROOT, "include", "config.h"), encoding="utf-8") as f:
            m = re.search(r"#define EVENTS_SCHEMA\s+(\d+)", f.read())
        self.assertIsNotNone(m, "EVENTS_SCHEMA not defined in include/config.h")
        self.assertEqual(schema_number(load()), int(m.group(1)))

    def test_outside_subset_rejected(self):
        def change(f):
            s = raw()
            f(s, s["$defs"])
            return s

        def props(d, event, **kv):
            d[event]["properties"].update(kv)

        cases = {
            "scan.cycle": lambda s, d: d["scan"]["properties"]["cycle"].update(minimum=0),
            "ap.ssid": lambda s, d: props(d, "ap", ssid={"$ref": "#/$defs/x"}),
            "dropped.count": lambda s, d: props(d, "dropped",
                                                count={"type": ["integer", "string"]}),
            "overrun.type": lambda s, d: props(d, "overrun", type={"const": "dropped"}),
            "shutdown.schema": lambda s, d: props(d, "shutdown", schema={"const": 3}),
            "start.schema": lambda s, d: props(d, "start", schema={"const": 3}),
            "link.rssi": lambda s, d: d["link"]["properties"].pop("rssi"),
            "oneOf": lambda s, d: s["oneOf"].pop(),
            "root.not": lambda s, d: s.update({"not": {}}),
            "root.title": lambda s, d: s.update(title=42),
            "root.$schema": lambda s, d: s.update(
                {"$schema": "http://json-schema.org/draft-07/schema#"}),
            "scan.maxProperties": lambda s, d: d["scan"].update(maxProperties=2),
            "scan.cycle twice": lambda s, d: d["scan"]["required"].append("cycle"),
            "scan.required": lambda s, d: d["scan"]["required"].append([]),
            "scan.schema not a dict": lambda s, d: props(d, "scan", schema=1),
            "ap.schema not a dict": lambda s, d: props(d, "ap", schema=None),
            "ap.dbm": lambda s, d: props(d, "ap", dbm={"type": [[], "null"]}),
        }
        for label, f in cases.items():
            where = label.split(" ")[0]
            with self.subTest(label):
                with self.assertRaises(ValueError) as cm:
                    load(json.dumps(change(f)))
                self.assertIn(where, str(cm.exception))

    def test_load_number(self):
        three = made_up_next(load())
        self.assertEqual(load_number(1), load(frozen_text(1)))
        self.assertEqual(load_number(2), load())
        self.assertEqual(load_number(1, three), load(frozen_text(1)))
        self.assertIs(load_number(3, three), three)
        with self.assertRaises(ValueError) as cm:
            load_number(9)
        self.assertIn("no schema 9", str(cm.exception))
        self.assertIn("jsonl.schema-9.json", str(cm.exception))
        with tempfile.TemporaryDirectory() as d:
            with open(os.path.join(d, "jsonl.schema-5.json"), "w", encoding="utf-8") as f:
                f.write(frozen_text(1))
            with self.assertRaises(ValueError) as cm:
                load_number(5, three, directory=d)
            self.assertIn("carries schema 1, not 5", str(cm.exception))

    def test_strict_json(self):
        cases = {"NaN": ('{"a": NaN}', "NaN is not JSON"),
                 "Infinity": ('{"a": -Infinity}', "-Infinity is not JSON"),
                 "duplicate key": ('{"a": 1, "a": 2}', "duplicate key 'a'")}
        for label, (text, what) in cases.items():
            with self.subTest(label):
                with self.assertRaises(ValueError) as cm:
                    load(text)
                self.assertIn(what, str(cm.exception))

    def test_order_preserved(self):
        props = {"schema": {"const": 1}, "type": {"const": "x"},
                 "b": {"type": "integer"}, "a": {"type": ["string", "null"]}}
        s = {"$schema": DIALECT, "oneOf": [{"$ref": "#/$defs/x"}],
             "$defs": {"x": {"type": "object", "properties": props, "required": list(props),
                             "additionalProperties": True}}}
        self.assertEqual(key_table(load(json.dumps(s))), {"x": [("b", "int"), ("a", "str?")]})


def frozen_text(n):
    with open(os.path.join(ROOT, "docs", "jsonl.schema-%d.json" % n), encoding="utf-8") as f:
        return f.read()


class FrozenTest(unittest.TestCase):
    def test_frozen_problems(self):
        old = load()
        cases = {
            "link.rssi": lambda d: d["link"]["properties"].update(rssi={"type": "integer"}),
            "ap.dbm": lambda d: d["ap"]["properties"].update(dbm={"type": ["integer", "null"]}),
            "scan.ap_count": lambda d: drop(d, "scan", "ap_count"),
            "ap.freq": lambda d: swap(d, "ap", "freq", "ch"),
            "shutdown": lambda d: d.pop("shutdown"),
        }
        for label, f in cases.items():
            with self.subTest(label):
                problems = frozen_problems(old, changed(f))
                self.assertEqual(len(problems), 1, problems)
                self.assertIn(label, problems[0])

        for label, f in (("ap.width", lambda d: d["ap"]["required"].append("width")),
                         ("ap.dbm", lambda d: d["ap"]["required"].remove("dbm"))):
            with self.subTest(label):
                problems = frozen_problems(old, changed(f))
                self.assertEqual(len(problems), 1, problems)
                self.assertIn(label, problems[0])

        def added(required):
            def f(d):
                d["ap"]["properties"]["future"] = {"type": ["integer", "null"]}
                if required:
                    d["ap"]["required"].append("future")
            return f

        for required in (False, True):
            with self.subTest(required=required):
                self.assertEqual(frozen_problems(old, changed(added(required))), [])

    def test_frozen_file_is_the_last_2x_schema(self):
        try:
            tag = pick_release(git_out("tag", "-l", "v2.*").split(), set())
        except LookupError as e:
            self.fail(str(e))
        self.assertEqual(frozen_text(1), show(tag, "docs/jsonl.schema.json"), tag)

    def test_frozen_against_current(self):
        self.assertEqual(frozen_problems(load(frozen_text(1)), load()), [])


def md(*rows, header=("| type | keys |", "| --- | --- |")):
    """A JSON-OUTPUT.md stand-in: an Events section holding these table rows."""
    return "\n".join(("# JSON output", "", "## Events", "") + header + rows + ("", "## Next", ""))


class DocTableTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        with open(DOC, encoding="utf-8") as f:
            cls.doc = f.read()
        cls.want = {t: [(k, spec.endswith("?")) for k, spec in keys]
                    for t, keys in key_table(load()).items()}

    def test_doc_matches_schema(self):
        self.assertEqual(doc_table(self.doc), self.want)

    def test_doc_drift_caught(self):
        cases = {
            "radio_country not null": ("`radio_country`\u2205", "`radio_country`"),
            "same_router removed": (", `same_router` (bool: `same_radio`, or the router's radio on"
                                    " the other band)", ""),
            "freq and ch swapped": ("`freq` (MHz), `ch` (0: unknown frequency)",
                                    "`ch` (0: unknown frequency), `freq` (MHz)"),
            "dropped removed": ("| `dropped` | `count` (events lost) |\n", ""),
        }
        for label, (old, new) in cases.items():
            with self.subTest(label):
                self.assertEqual(self.doc.count(old), 1)
                self.assertNotEqual(doc_table(self.doc.replace(old, new)), self.want)

    def test_rows(self):
        table = doc_table(md("| `e` | `a`, `b`\u2205 (see `c`), `d` \u2205 (x) |",
                             "|`f`|`exit-signal`|",
                             " | `g` | `a`: zero on success, nonzero on error |",
                             "`h` | `a` holds a \\| b |",
                             "| `i` |  |"))
        self.assertEqual(table, {"e": [("a", False), ("b", True), ("d", True)],
                                 "f": [("exit-signal", False)], "g": [("a", False)],
                                 "h": [("a", False)], "i": []})

    def test_prose_ignored(self):
        cases = {
            "trailing sentence": ("| `e` | `a`, `b`\u2205 (dBm). All are null, `c` also |",
                                  [("a", False), ("b", True)]),
            "parentheses": ("| `e` | `x` (string, the table `-c` selected), `reason` (string: "
                            "`SCAN request failed`, `SCAN not accepted`) |",
                            [("x", False), ("reason", False)]),
            "nested parentheses": ("| `e` | `band` (`\"2.4\"` (or `\"5\"`)), `dbm` |",
                                   [("band", False), ("dbm", False)]),
        }
        for label, (row, keys) in cases.items():
            with self.subTest(label):
                self.assertEqual(doc_table(md(row)), {"e": keys})

    def test_only_the_events_table(self):
        doc = md("| `e` | `a` |", "", "| `late` | `b` |")
        self.assertEqual(doc_table(doc), {"e": [("a", False)]})

    def test_bad_tables_rejected(self):
        no_table = "no | type | keys | table"
        bad_row = "not a | `type` | keys | row"
        cases = {
            "no section": ("# JSON output\n", "no ## Events section"),
            "no table": ("## Events\n\nNo table yet.\n", no_table),
            "wrong header": (md("| `e` | `a` |", header=("| kind | keys |", "| --- | --- |")),
                             no_table),
            "no separator": (md("| `e` | `a` |", "| `f` | `b` |", header=("| type | keys |",)),
                             no_table),
            "separator without hyphens": (md("| `e` | `a` |",
                                             header=("| type | keys |", "| --- | : |")), no_table),
            "no rows": (md(), "has no rows"),
            "unbackticked type": (md("| `e` | `a` |", "| f | `b` |"), bad_row),
            "third column": (md("| `e` | `a` | `b` |"), bad_row),
            "prose line in the table": (md("| `e` | `a` |", "Numbers are integers."), bad_row),
            "keys run together": (md("| `e` | `exit_code` `signal`\u2205 |"), "isn't one key"),
            "key in prose": (md("| `e` | `skipped`: replaces the old `total` field |"),
                             "isn't one key"),
            "prose before the first key": (md("| `e` | then `a` |"), "isn't one key"),
            "no key at all": (md("| `e` | text only |"), "isn't one key"),
            "two rows for one event": (md("| `e` | `a`, `b` |", "| `e` | `a` |"), "two rows for e"),
        }
        for label, (doc, what) in cases.items():
            with self.subTest(label):
                with self.assertRaises(ValueError) as cm:
                    doc_table(doc)
                self.assertIn(what, str(cm.exception))


if __name__ == "__main__":
    unittest.main()
