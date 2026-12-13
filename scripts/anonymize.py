#!/usr/bin/env python3
"""Anonymize wpa_supplicant scan output, an analyzer log or -j events for committing.

Usage:
    anonymize.py scan  <in> <out>   SCAN_RESULTS text (header + tab-separated rows)
    anonymize.py log   <in> <out>   wifi-analyzer log (with the logged STATUS reply)
    anonymize.py jsonl <in> <out>   wifi-analyzer -j output

MACs become locally administered xx:00:00:xx:xx:xx addresses that keep the
16-address blocks the analyzer groups a router's networks by. SSIDs become
net-NN in first-seen order, and an empty SSID stays empty.

In scan mode the SSID column is replaced. In log mode the values of ssid=,
bssid=, address=, p2p_device_address= and uuid= are replaced, and ip_address=
lines are dropped. An SSID quoted inside another line, as ssid="...",
SSID "...", SSID='...' or SSID '...', becomes net-NN too, the same name as in
the STATUS reply. These forms match in any letter case and also after another
word ending in ssid (previous-ssid='...'). A name in any other form is left as
it is, so check the result by eye. Each line keeps its own ending (LF or CRLF).

In jsonl mode, at any depth, ssid values become net-NN, bssid and
excluded_bssid values are mapped whole, and MACs in other strings are mapped.
Each line is re-written compactly, keeping key order. A line that isn't a JSON
object stops it with exit status 1 and no output file.

The same input always gives the same output, numbered within that one file.
"""

import json
import re
import sys

MAC_RE = re.compile(r"\b[0-9a-f]{2}(?::[0-9a-f]{2}){5}\b", re.IGNORECASE)
KEY_RE = re.compile(r"^(ssid|bssid|address|p2p_device_address|uuid)=(.*)$")
# SSIDs inside other lines, quoted as wpa_supplicant prints them in events and
# messages, in any letter case: ssid="..." in CTRL-EVENT-SSID-*, SSID "...",
# and SSID='...' or SSID '...' when associating. Its encoder escapes '"' and
# '\\' with a backslash but leaves "'" alone, so a double-quoted name (group 1)
# ends at the first unescaped '"', and a single-quoted one (group 2) at the
# last "'" on the line (a line carries one SSID). One pattern, so names on a
# line are numbered left to right.
INLINE_SSID_RE = re.compile(
    r"""\bssid[ =](?:"((?:[^"\\]|\\.)*)"|'(.*)')""", re.IGNORECASE)


def first_seen(table, key):
    """The 1-based number of key in table, in first-seen order."""
    return table.setdefault(key, len(table) + 1)


class Mapper:
    """Stable first-seen mappings for MACs, SSIDs and UUIDs."""

    def __init__(self):
        self.blocks = {}
        self.firsts = {}
        self.ssids = {}
        self.uuids = {}

    def mac(self, value):
        """Map a MAC case-insensitively within its block: blocks of 16 (octets
        2-5 and the last octet's high nibble) are numbered in first-seen order,
        the low nibble is kept, and distinct first octets in a block map to 02,
        06, 0a, ... A value that isn't a MAC maps to 02:00:00:00:00:00."""
        if not MAC_RE.fullmatch(value):
            return "02:00:00:00:00:00"
        o = [int(x, 16) for x in value.split(":")]
        n = first_seen(self.blocks, (tuple(o[1:5]), o[5] >> 4))
        k = first_seen(self.firsts.setdefault(n, {}), o[0]) - 1
        if n >= 1 << 20 or k >= 64:
            raise Unmappable("too many addresses to keep apart")
        return "%02x:00:00:%02x:%02x:%02x" % (
            2 + 4 * k, n >> 12, (n >> 4) & 0xFF, (n & 0xF) << 4 | (o[5] & 0xF))

    def ssid(self, value):
        """net-NN for value. An empty (hidden) SSID stays empty."""
        return "net-%02d" % first_seen(self.ssids, value) if value else ""

    def uuid(self, value):
        """A zero UUID numbered for value."""
        return "00000000-0000-0000-0000-%012d" % first_seen(self.uuids, value)

    def macs_in(self, text):
        """text with every MAC-shaped token mapped."""
        return MAC_RE.sub(lambda m: self.mac(m.group(0)), text)


def split_lines(text):
    """text's lines as (line, ending) pairs, ending being "\\r\\n", "\\n" or
    "" (a last line without one). Each line keeps its own ending, so a dropped
    line takes only its own with it."""
    pairs = []
    for chunk in re.findall(r"[^\n]*\n|[^\n]+$", text):
        ending = "\r\n" if chunk.endswith("\r\n") else "\n" if chunk.endswith("\n") else ""
        pairs.append((chunk[:len(chunk) - len(ending)], ending))
    return pairs


def join_lines(pairs):
    """The inverse of split_lines()."""
    return "".join(line + ending for line, ending in pairs)


def anonymize_scan(text, mapper):
    """Anonymize SCAN_RESULTS text. The header line is kept as is."""
    lines = split_lines(text)
    out = lines[:1]
    for line, ending in lines[1:]:
        fields = line.split("\t")
        if len(fields) >= 5:
            fields[4] = mapper.ssid("\t".join(fields[4:]))
            fields = fields[:5]
        out.append((mapper.macs_in("\t".join(fields)), ending))
    return join_lines(out)


def inline_ssid(m, mapper):
    """An INLINE_SSID_RE match with its quoted name mapped."""
    g = 1 if m.group(1) is not None else 2
    return m.string[m.start():m.start(g)] + mapper.ssid(m.group(g)) + m.string[m.end(g):m.end()]


def anonymize_log(text, mapper):
    """Anonymize an analyzer log, including the STATUS reply it logs."""
    out = []
    for line, ending in split_lines(text):
        if line.startswith("ip_address="):
            continue
        m = KEY_RE.match(line)
        if m:
            key, value = m.groups()
            if key == "ssid":
                value = mapper.ssid(value)
            elif key == "uuid":
                value = mapper.uuid(value)
            else:
                value = mapper.mac(value)
            out.append(("%s=%s" % (key, value), ending))
            continue
        line = INLINE_SSID_RE.sub(lambda m: inline_ssid(m, mapper), line)
        out.append((mapper.macs_in(line), ending))
    return join_lines(out)


class Unmappable(Exception):
    pass


class NotJson(Unmappable):
    """A jsonl input line that isn't a JSON object."""


def anonymize_value(key, value, mapper):
    """Map identifiers recursively in a parsed JSON value."""
    if isinstance(value, dict):
        return {k: anonymize_value(k, v, mapper) for k, v in value.items()}
    if isinstance(value, list):
        return [anonymize_value(key, v, mapper) for v in value]
    if not isinstance(value, str):
        return value
    if key == "ssid":
        return mapper.ssid(value)
    if key in ("bssid", "excluded_bssid"):
        return mapper.mac(value)
    return mapper.macs_in(value)


def anonymize_jsonl(text, mapper):
    """Anonymize -j output, one JSON object per line."""
    out = []
    for i, (line, ending) in enumerate(split_lines(text), 1):
        try:
            obj = json.loads(line)
        except ValueError:
            raise NotJson("line %d: not JSON" % i) from None
        if not isinstance(obj, dict):
            raise NotJson("line %d: not JSON" % i)
        out.append((json.dumps(anonymize_value(None, obj, mapper), separators=(",", ":")), ending))
    return join_lines(out)


MODES = {"scan": anonymize_scan, "log": anonymize_log, "jsonl": anonymize_jsonl}


def main(argv):
    if len(argv) != 4 or argv[1] not in MODES:
        sys.stderr.write(__doc__)
        return 2
    mode, src, dst = argv[1:]
    with open(src, encoding="utf-8", errors="surrogateescape", newline="") as f:
        text = f.read()
    try:
        result = MODES[mode](text, Mapper())
    except Unmappable as e:
        sys.stderr.write("anonymize.py: %s\n" % e)
        return 1
    with open(dst, "w", encoding="utf-8", errors="surrogateescape", newline="") as f:
        f.write(result)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
