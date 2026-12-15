"""Checks docs/jsonl.schema.json and the helpers that read it."""

import json
import os
import re
import unittest

from jsonl_schema import DIALECT, SCHEMA_PATH, key_table, load, schema_number

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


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
            "shutdown.schema": lambda s, d: props(d, "shutdown", schema={"const": 2}),
            "start.schema": lambda s, d: props(d, "start", schema={"const": 2}),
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


if __name__ == "__main__":
    unittest.main()
