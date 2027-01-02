"""Reads docs/jsonl.schema.json, the -j format's source of truth.

Only a subset of JSON Schema is allowed, so these checks need no validator library and a
standard validator still accepts the file.
"""

import ast
import json
import math
import os
import re

SCHEMA_PATH = os.path.abspath(
    os.path.join(os.path.dirname(__file__), "..", "..", "docs", "jsonl.schema.json"))

TYPES = {"integer": "int", "number": "num", "string": "str", "boolean": "bool"}
BAND = ["2.4", "5"]
DIALECT = "https://json-schema.org/draft/2020-12/schema"
TOP_KEYS = {"$schema", "title", "oneOf", "$defs"}
EVENT_KEYS = {"type", "properties", "required", "additionalProperties"}


def spec_of(value):
    """The key-table spec for one key's value schema, or None outside the subset."""
    if value == {"enum": BAND}:
        return "band"
    if value == {"enum": BAND + [None]}:
        return "band?"
    if list(value) != ["type"]:
        return None
    t = value["type"]
    if isinstance(t, str) and t in TYPES:
        return TYPES[t]
    if isinstance(t, list) and len(t) == 2 and t[1] == "null" and isinstance(t[0], str) \
            and t[0] in TYPES:
        return TYPES[t[0]] + "?"
    return None


def check_event(name, e):
    """The event's schema number, after checking its definition against the subset."""
    if not isinstance(e, dict):
        raise ValueError("%s: must be an object" % name)
    for key in e:
        if key not in EVENT_KEYS:
            raise ValueError("%s.%s: not allowed on an event" % (name, key))
    if e.get("type") != "object" or e.get("additionalProperties") is not True:
        raise ValueError("%s: needs type object and additionalProperties true" % name)
    props, req = e.get("properties"), e.get("required")
    if not isinstance(props, dict) or not isinstance(req, list):
        raise ValueError("%s: needs properties and required" % name)
    if list(props)[:2] != ["schema", "type"]:
        raise ValueError("%s.schema: properties must start with schema and type" % name)
    number = props["schema"]
    if not isinstance(number, dict) or list(number) != ["const"] \
            or type(number["const"]) is not int:
        raise ValueError("%s.schema: must be an integer const" % name)
    if props["type"] != {"const": name}:
        raise ValueError("%s.type: must be {\"const\": \"%s\"}" % (name, name))
    for key, value in list(props.items())[2:]:
        if not isinstance(value, dict) or spec_of(value) is None:
            raise ValueError("%s.%s: %s is outside the schema subset" % (name, key, value))
    if not all(isinstance(key, str) for key in req):
        raise ValueError("%s.required: entries must be strings" % name)
    for key in req:
        if req.count(key) > 1:
            raise ValueError("%s.%s: listed twice in required" % (name, key))
        if key not in props:
            raise ValueError("%s.%s: required but not in properties" % (name, key))
    for key in ("schema", "type"):
        if key not in req:
            raise ValueError("%s.%s: must be required" % (name, key))
    return number["const"]


def check(schema):
    if not isinstance(schema, dict):
        raise ValueError("root: must be an object")
    for key in schema:
        if key not in TOP_KEYS:
            raise ValueError("root.%s: not allowed at the top level" % key)
    if schema.get("$schema") != DIALECT:
        raise ValueError("root.$schema: must be %s" % DIALECT)
    if not isinstance(schema.get("title", ""), str):
        raise ValueError("root.title: must be a string")
    defs = schema.get("$defs")
    if not isinstance(defs, dict) or not defs:
        raise ValueError("$defs: missing or empty")
    if schema.get("oneOf") != [{"$ref": "#/$defs/%s" % name} for name in defs]:
        raise ValueError("oneOf: must list a $ref to each of $defs, in order")
    numbers = {name: check_event(name, e) for name, e in defs.items()}
    values = list(numbers.values())
    common = max(set(values), key=values.count)
    odd = [name for name, n in numbers.items() if n != common]
    if odd:
        raise ValueError("%s: const differs from the %d the other events use"
                         % (", ".join("%s.schema" % name for name in odd), common))


def unique_keys(pairs):
    out = {}
    for key, value in pairs:
        if key in out:
            raise ValueError("duplicate key %r" % key)
        out[key] = value
    return out


def not_json(name):
    raise ValueError("%s is not JSON" % name)


def load(text=None):
    """The schema from text, or from the file, checked against the subset."""
    if text is None:
        with open(SCHEMA_PATH, encoding="utf-8") as f:
            text = f.read()
    schema = json.loads(text, object_pairs_hook=unique_keys, parse_constant=not_json)
    check(schema)
    return schema


def frozen_path(n, directory=os.path.dirname(SCHEMA_PATH)):
    return os.path.join(directory, "jsonl.schema-%d.json" % n)


def load_number(n, current=None, *, directory=os.path.dirname(SCHEMA_PATH)):
    """The schema numbered n: current (default: the file) if it carries n, else its frozen file."""
    current = load() if current is None else current
    if schema_number(current) == n:
        return current
    try:
        with open(frozen_path(n, directory), encoding="utf-8") as f:
            schema = load(f.read())
    except FileNotFoundError:
        raise ValueError("no schema %d: %s is missing" % (n, frozen_path(n, directory))) from None
    if schema_number(schema) != n:
        raise ValueError("%s carries schema %d, not %d"
                         % (frozen_path(n, directory), schema_number(schema), n))
    return schema


def key_table(schema):
    """Event type to [(key, spec)] after schema and type, in wire order."""
    return {name: [(k, spec_of(v)) for k, v in list(e["properties"].items())[2:]]
            for name, e in schema["$defs"].items()}


def required(schema):
    return {name: set(e["required"]) - {"schema", "type"} for name, e in schema["$defs"].items()}


def schema_number(schema):
    return next(iter(schema["$defs"].values()))["properties"]["schema"]["const"]


RELEASE = re.compile(r"v(\d+)\.(\d+)\.(\d+)")


def pick_release(tags, exclude):
    """The highest vX.Y.Z tag by number, leaving out exclude."""
    found = [(tuple(int(n) for n in m.groups()), tag) for tag in tags
             if tag not in exclude for m in [RELEASE.fullmatch(tag)] if m]
    if not found:
        raise LookupError("no vX.Y.Z tag: fetch tags (CI checkout needs fetch-depth: 0)")
    return max(found)[1]


def tagged_keys(source):
    """The KEYS literal from a release's test_jsonl_contract.py, or None. Never runs the file."""
    for node in ast.parse(source).body:
        if isinstance(node, ast.Assign) and any(
                isinstance(target, ast.Name) and target.id == "KEYS" for target in node.targets):
            try:
                keys = ast.literal_eval(node.value)
            except ValueError:
                return None
            # The table predates the band kind: its band keys were plain str.
            return {name: [(k, "band" + spec[3:] if k == "band" and spec.rstrip("?") == "str"
                            else spec) for k, spec in event] for name, event in keys.items()}
    return None


def fits(value, spec):
    if spec.endswith("?"):
        if value is None:
            return True
        spec = spec[:-1]
    if spec == "band":
        return value in BAND
    if spec == "num":
        return type(value) in (int, float)
    return type(value) is {"int": int, "str": str, "bool": bool}[spec]


def reader_problems(event, schema):
    if not isinstance(event, dict):
        return ["not an object: %r" % (event,)]
    name, defs = event.get("type"), schema["$defs"]
    if not isinstance(name, str) or name not in defs:
        return ["unknown event type %r" % (name,)]
    props = defs[name]["properties"]
    out = []
    if type(event.get("schema")) is not int or event["schema"] != props["schema"]["const"]:
        out.append("%s.schema: %r isn't %d" % (name, event.get("schema"), props["schema"]["const"]))
    out += ["%s.%s: unknown key" % (name, k) for k in event if k not in props]
    out += ["%s.%s: missing" % (name, k) for k in defs[name]["required"] if k not in event]
    out += ["%s.%s: %r isn't %s" % (name, k, event[k], spec_of(v))
            for k, v in list(props.items())[2:] if k in event and not fits(event[k], spec_of(v))]
    known = [k for k in event if k in props]
    if known != [k for k in props if k in event]:
        out.append("%s: keys %s out of order" % (name, known))
    return out


def all_required(keys):
    """Required sets for a key table whose every key is required."""
    return {name: {k for k, _ in event} for name, event in keys.items()}


def table_problems(old, old_required, new, added_required=False):
    """What in schema new breaks a reader of the old key table.

    A key added after the old ones may be required only when added_required is set.
    """
    table, req, out = key_table(new), required(new), []
    for name, keys in old.items():
        if name not in table:
            out.append("%s: event type removed" % name)
            continue
        cur = table[name]
        names = [k for k, _ in cur]
        for i, (key, spec) in enumerate(keys):
            if i >= len(cur) or cur[i][0] != key:
                out.append("%s.%s: %s" % (name, key, "removed" if key not in names else
                                          "moved from position %d to %d" % (i, names.index(key))))
                break
            if spec != cur[i][1]:
                out.append("%s.%s: was %s, now %s" % (name, key, spec, cur[i][1]))
            if (key in old_required[name]) != (key in req[name]):
                out.append("%s.%s: %s" % (name, key, "no longer required"
                                          if key in old_required[name] else "now required"))
        else:
            if not added_required:
                out += ["%s.%s: an added key can't be required" % (name, k)
                        for k, _ in cur[len(keys):] if k in req[name]]
    return out


def frozen_problems(old, new):
    """What in schema new breaks a reader of the older schema old."""
    return table_problems(key_table(old), required(old), new, True)


def parse_line(line):
    return json.loads(line, object_pairs_hook=unique_keys, parse_constant=not_json)


def non_finite(e):
    """The keys of event e whose value is an infinite or NaN number."""
    return [k for k, v in e.items() if type(v) is float and not math.isfinite(v)]


def parse_capture(name, lines):
    """A capture's events, parsed strictly: a bad line raises with its file and line."""
    events = []
    for n, line in enumerate(lines, 1):
        try:
            event = parse_line(line)
        except ValueError as e:
            raise ValueError("%s:%d: %s" % (name, n, e)) from None
        bad = non_finite(event) if isinstance(event, dict) else []
        if bad:
            raise ValueError("%s:%d: %s isn't a finite number" % (name, n, ", ".join(bad)))
        events.append(event)
    return events


def compared(lines, number):
    """Whether a capture is checked against schema number: it carries it, or no number at all."""
    numbers = set()
    for line in lines:
        try:
            event = parse_line(line)
        except ValueError:
            continue
        if isinstance(event, dict) and type(event.get("schema")) is int:
            numbers.add(event["schema"])
    return not numbers or number in numbers


def release_problems(tag, tag_schema, tag_keys, captures, current, order):
    """(skip reason, problems) for the current schema against a release."""
    if tag_schema is not None:
        base, base_required, number = key_table(tag_schema), required(tag_schema), \
            schema_number(tag_schema)
    elif tag_keys is not None:
        base, base_required, number = tag_keys, all_required(tag_keys), 1
    else:
        return None, ["%s has no schema or key table to compare with" % tag]
    now = schema_number(current)
    if now > number:
        return "schema raised from %d to %d since %s" % (number, now, tag), []
    if now < number:
        return None, ["schema lowered from %d to %d since %s" % (number, now, tag)]
    out = table_problems(base, base_required, current)
    for name, lines in captures.items():
        if not compared(lines, now):
            continue
        events = []
        for n, line in enumerate(lines, 1):
            try:
                event = parse_line(line)
            except ValueError as e:
                out.append("%s:%d: %s" % (name, n, e))
                events.append(None)
                continue
            out += ["%s:%d: %s" % (name, n, p) for p in reader_problems(event, current)]
            events.append(event)
        out += order_problems({name: events}, order)
    return None, out


SEPARATOR_CELL = re.compile(r"\s*:?-+:?\s*")
NAME_CELL = re.compile(r"\s*`([^`]+)`\s*")
KEY_ITEM = re.compile(r"\s*`([^`]+)`(\s*\u2205)?[^`]*")


def cells(line):
    """A table line's cells, split on unescaped pipes. GFM allows leaving out the outer ones."""
    s = line.strip()
    if s.startswith("|"):
        s = s[1:]
    if s.endswith("|") and not s.endswith("\\|"):
        s = s[:-1]
    return re.split(r"(?<!\\)\|", s)


def row_keys(name, cell):
    """[(key, nullable)] from one row's keys cell, leaving out its prose."""
    # Parenthesized descriptions and the sentence after a row's last key name other keys.
    while re.search(r"\([^()]*\)", cell):
        cell = re.sub(r"\([^()]*\)", "", cell)
    keys = []
    for item in cell.split(". ")[0].split(","):
        m = KEY_ITEM.fullmatch(item)
        if m:
            keys.append((m.group(1), m.group(2) is not None))
        # Backtick-free text after a key continues its description, so it can't hide a key.
        elif "`" in item or (not keys and item.strip()):
            raise ValueError("JSON-OUTPUT.md: %s: %r isn't one key and its description"
                             % (name, item.strip()))
    return keys


def doc_table(markdown):
    """Event type to [(key, nullable)] from JSON-OUTPUT.md's ## Events table, in row order."""
    m = re.search(r"^## Events\n(.*?)(?=^## |\Z)", markdown, re.M | re.S)
    if not m:
        raise ValueError("JSON-OUTPUT.md: no ## Events section")
    lines = m.group(1).split("\n")
    start = next((n for n, line in enumerate(lines)
                  if "|" in line and [c.strip() for c in cells(line)] == ["type", "keys"]), None)
    sep = cells(lines[start + 1]) if start is not None and start + 1 < len(lines) else []
    if len(sep) != 2 or not all(SEPARATOR_CELL.fullmatch(c) for c in sep):
        raise ValueError("JSON-OUTPUT.md: no | type | keys | table under ## Events")
    table = {}
    # A table runs to the next blank line.
    for line in lines[start + 2:]:
        if not line.strip():
            break
        row = cells(line)
        name = NAME_CELL.fullmatch(row[0]) if len(row) == 2 and "|" in line else None
        if not name:
            raise ValueError("JSON-OUTPUT.md: not a | `type` | keys | row: %s" % line)
        if name.group(1) in table:
            raise ValueError("JSON-OUTPUT.md: two rows for %s" % name.group(1))
        table[name.group(1)] = row_keys(name.group(1), row[1])
    if not table:
        raise ValueError("JSON-OUTPUT.md: the ## Events table has no rows")
    return table



def order_problems(captures, order):
    """Events within one cycle that break the given type order, in each capture's events."""
    out = []
    for name, events in captures.items():
        last = None
        for n, e in enumerate(events, 1):
            kind = e.get("type") if isinstance(e, dict) else None
            if not isinstance(kind, str) or kind not in order:
                continue
            if last and last[0] == e.get("cycle") and kind != last[1] \
                    and order[kind] <= order[last[1]]:
                out.append("%s:%d: %s after %s in cycle %s" % (name, n, kind, last[1], last[0]))
            last = (e.get("cycle"), kind)
    return out
