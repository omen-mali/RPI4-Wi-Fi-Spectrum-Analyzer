#!/usr/bin/env python3
"""Re-score a -j capture's cycles with the analyzer's own scoring (wsa_rescore).

Usage: rescore.py [--country CC] --tool PATH capture.jsonl

scripts/rescore.sh builds the tool and runs this. Each whole cycle's ap and link lines go to
the tool. The report holds, per scored cycle, each channel's score from the capture beside the
tool's score, parts and wide score, each band's best channel and the 5 GHz pick (width, assumed,
radar_5, then the best radar channel) from both, then the skipped and flagged cycles with their
reasons.

Whole: scan, link and analysis present, ap lines numbering ap_count, and no dropped line between
the scan and the analysis. Other cycles are skipped, and so is one with a duplicated channel
line. A missing channel line is a difference in schema 2. Flagged, still scored: truncated, and
in a schema 1 capture an ap without a width (schema 1 has no width cache). A schema 2
capture's widths are used as emitted, and the capture's own, same_radio and same_router are
never read. Event types and keys the schema doesn't know are ignored, as docs/JSON-OUTPUT.md asks
of a reader.

The country is the start line's. --country gives it for a capture without one.

Exit status 1 when the capture or the tool fails, when no cycle is whole, and when a whole cycle
of a schema 2 capture doesn't reproduce exactly. A schema 1 capture's scores are model 1's, so
they are expected to differ.
"""

import argparse
import os
import subprocess
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tests",
                                "scripts"))
from jsonl_schema import load_number, parse_capture, reader_problems

SCORE_SPAN = 30  # score_model.h: a load's denominator
BANDS = ("2.4", "5")
RULES = {"-": None, "radar": "radar", "not_1_6_11": "not_1_6_11"}
WIDTHS = ("20", "40", "80", "160")
CH_FIELDS = ("ch", "score_tenths", "rule", "same_radios", "cover_radios", "overlap_radios",
             "same_n", "cover_n", "overlap_n", "wide_tenths")
PARTS = ("same_radios", "cover_radios", "overlap_radios")
LOADS = (("same_load", "same_n"), ("cover_load", "cover_n"), ("overlap_load", "overlap_n"))


def load(name, lines):
    """A capture's events, each read as its lines' schema reads it, without the event types and
    keys that schema doesn't know. Raises ValueError."""
    events = parse_capture(name, lines)
    for n, e in enumerate(events, 1):
        if not isinstance(e, dict):
            raise ValueError("%s:%d: not an object" % (name, n))
        if type(e.get("schema")) is not int:
            raise ValueError("%s:%d: schema %r isn't an integer" % (name, n, e.get("schema")))
        if not isinstance(e.get("type"), str):
            raise ValueError("%s:%d: type %r isn't a string" % (name, n, e.get("type")))
    numbers = {e["schema"] for e in events}
    if len(numbers) > 1:
        raise ValueError("%s: lines carry more than one schema: %s" % (name, sorted(numbers)))
    schema = load_number(numbers.pop()) if numbers else {"$defs": {}}
    known = []
    for n, e in enumerate(events, 1):
        t = e["type"]
        if t not in schema["$defs"]:
            continue
        e = {k: v for k, v in e.items() if k in schema["$defs"][t]["properties"]}
        problems = reader_problems(e, schema)
        if problems:
            raise ValueError("%s:%d: %s" % (name, n, "; ".join(problems)))
        known.append(e)
    if not known:
        raise ValueError("%s: no events" % name)
    return known


def country(events, given):
    """The start line's country, else given. Raises ValueError on neither, or on both differing."""
    start = events[0] if events and events[0]["type"] == "start" else None
    own = start["country"].upper() if start and start["country"] else None
    given = given.upper() if given else None
    if own and given and own != given:
        raise ValueError("the capture's start says country %s, --country says %s" % (own, given))
    if not (own or given):
        raise ValueError("the capture has no start line with a country: give it with --country")
    return own or given


def cycles(events):
    """Every cycle in line order: {"cycle", "events", "skipped", "flagged"}, reasons as text."""
    groups, drops = {}, []
    for i, e in enumerate(events):
        if e["type"] == "dropped":
            drops.append(i)
        elif "cycle" in e:
            groups.setdefault(e["cycle"], []).append((i, e))
    return [judge(n, group, drops) for n, group in groups.items()]


def judge(n, group, drops):
    events = [e for _, e in group]
    out = {"cycle": n, "events": events, "skipped": [], "flagged": []}
    failed = [e for e in events if e["type"] == "scan_failed"]
    if failed:
        out["skipped"].append("scan failed: %s" % failed[0]["reason"])
        return out
    at = {}
    for t in ("scan", "link", "analysis"):
        lines = [i for i, e in group if e["type"] == t]
        if len(lines) != 1:
            out["skipped"].append("no %s" % t if not lines else "%d %s lines" % (len(lines), t))
        else:
            at[t] = lines[0]
    aps = [e for e in events if e["type"] == "ap"]
    scan = next((e for e in events if e["type"] == "scan"), None)
    if "scan" in at and len(aps) != scan["ap_count"]:
        out["skipped"].append("%d ap lines, ap_count %d" % (len(aps), scan["ap_count"]))
    channels = [e["ch"] for e in events if e["type"] == "channel"]
    out["skipped"] += ["%d channel lines for ch %d" % (channels.count(ch), ch)
                       for ch in sorted(set(channels)) if channels.count(ch) > 1]
    if "scan" in at and "analysis" in at and any(at["scan"] < d < at["analysis"] for d in drops):
        out["skipped"].append("dropped line inside")
    if out["skipped"]:
        return out
    if scan["truncated"]:
        out["flagged"].append("truncated")
    unread = sum(a.get("width") is None for a in aps)
    if events[0]["schema"] == 1 and unread:
        out["flagged"].append("unread width (%d of %d ap lines)" % (unread, len(aps)))
    return out


def token(value, what):
    text = str(value)
    if not text or any(c.isspace() for c in text):
        raise ValueError("%s %r can't be passed to the tool" % (what, value))
    return text


def ap_width(a, cycle):
    """An ap's width and centre, 0 when unknown. Schema 2 always emits both keys."""
    width, center = a.get("width"), a.get("center")
    if a["schema"] == 2 and not ("width" in a and "center" in a):
        raise ValueError("cycle %d: ap %s has no width or center key" % (cycle, a["bssid"]))
    if (width is None) != (center is None):
        raise ValueError("cycle %d: ap %s has a width or a center without the other"
                         % (cycle, a["bssid"]))
    return width or 0, center or 0


def tool_input(c):
    """The tool's stdin for whole cycle c."""
    link = next(e for e in c["events"] if e["type"] == "link")
    if link["connected"]:
        if link["bssid"] is None:
            raise ValueError("cycle %d: connected link without a bssid" % c["cycle"])
        lines = ["link %s %d" % (token(link["bssid"], "bssid"), link["freq"] or 0)]
    else:
        lines = ["link -"]
    for a in c["events"]:
        if a["type"] == "ap":
            lines.append("ap %s %d %d %d %d" % (token(a["bssid"], "bssid"), a["freq"], a["dbm"],
                                                *ap_width(a, c["cycle"])))
    return "".join(line + "\n" for line in lines)


def number(text, line):
    try:
        return int(text)
    except ValueError:
        raise RuntimeError("wsa_rescore printed %r" % line) from None


def pair(f, line):
    return None if f == ["-", "-"] else (number(f[0], line), number(f[1], line))


def parse_output(text):
    """The tool's stdout as {"channels": [...], "best": {band: (ch, tenths) or None},
    "pick": {"width", "assumed", "radar", "radar_best": (ch, tenths) or None}}."""
    channels, best, pick = [], {}, None
    for line in text.splitlines():
        f = line.split(" ")
        if f[0] == "ch" and len(f) == 11 and f[3] in RULES:
            c = {k: number(v, line) for k, v in zip(CH_FIELDS, f[1:])
                 if k not in ("rule", "wide_tenths")}
            c["rule"] = RULES[f[3]]
            c["wide_tenths"] = None if f[10] == "-" else number(f[10], line)
            channels.append(c)
        elif f[0] == "best" and len(f) == 4 and f[1] in BANDS and f[1] not in best:
            best[f[1]] = pair(f[2:], line)
        elif f[0] == "pick" and len(f) == 6 and pick is None and f[1] in WIDTHS \
                and f[2] in ("0", "1") and f[3] in ("0", "1"):
            pick = {"width": number(f[1], line), "assumed": f[2] == "1", "radar": f[3] == "1",
                    "radar_best": pair(f[4:], line)}
        else:
            raise RuntimeError("wsa_rescore printed %r" % line)
    if set(best) != set(BANDS):
        raise RuntimeError("wsa_rescore printed no best line for each band")
    if pick is None:
        raise RuntimeError("wsa_rescore printed no pick line")
    return {"channels": channels, "best": best, "pick": pick}


def run_tool(tool, cc, text):
    r = subprocess.run([tool, cc], input=text, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("wsa_rescore %s failed (exit %d): %s"
                           % (cc, r.returncode, r.stderr.strip()))
    return parse_output(r.stdout)


def tenths_text(t):
    return "%d.%d" % (t // 10, t % 10)


def tenths_value(t):
    return None if t is None else t / 10


def load_text(n):
    """A load numerator over SCORE_SPAN to four decimals, as src/events.c rounds it."""
    t = (n * 10000 + SCORE_SPAN // 2) // SCORE_SPAN
    return "%d.%04d" % (t // 10000, t % 10000)


def channel_matches(e, x):
    """Whether capture channel line e has the tool's values x, as the numbers it prints."""
    return (e["score"] == x["score_tenths"] / 10 and e["pick_rule"] == x["rule"]
            and all(e[k] == x[k] for k in PARTS)
            and all(e[k] == float(load_text(x[n])) for k, n in LOADS)
            and e["wide_score"] == tenths_value(x["wide_tenths"]))


def tool_text(c):
    return (tenths_text(c["score_tenths"]), c["rule"], *(c[k] for k in PARTS),
            *(load_text(c[n]) for _, n in LOADS),
            "-" if c["wide_tenths"] is None else tenths_text(c["wide_tenths"]))


def best_text(best):
    return "- -" if best is None else "%d %s" % (best[0], tenths_text(best[1]))


def as_capture(best):
    """The tool's (ch, tenths) or None as the capture's (ch, score)."""
    return (None, None) if best is None else (best[0], best[1] / 10)


def capture_best(analysis, band):
    key = "24" if band == "2.4" else "5"
    return analysis["best_%s_ch" % key], analysis["best_%s_score" % key]


def pair_text(ch, score):
    return "- -" if ch is None else "%d %.1f" % (ch, score)


def capture_best_text(analysis, band):
    return pair_text(*capture_best(analysis, band))


def best_matches(analysis, band, best):
    return capture_best(analysis, band) == as_capture(best)


def capture_radar(analysis):
    return analysis["best_5_radar_ch"], analysis["best_5_radar_score"]


def capture_pick_text(analysis):
    if "width_5" not in analysis:
        return "-"
    return "%d %d %d %s" % (analysis["width_5"], analysis["width_5_assumed"], analysis["radar_5"],
                            pair_text(*capture_radar(analysis)))


def tool_pick_text(pick):
    return "%d %d %d %s" % (pick["width"], pick["assumed"], pick["radar"],
                            best_text(pick["radar_best"]))


def pick_differences(analysis, pick):
    out = [k for k, v in (("width_5", pick["width"]), ("width_5_assumed", pick["assumed"]),
                          ("radar_5", pick["radar"])) if analysis[k] != v]
    if capture_radar(analysis) != as_capture(pick["radar_best"]):
        out.append("best 5 radar")
    return out


def differences(c, rescored):
    """What in schema 2 cycle c the tool doesn't reproduce."""
    own = {e["ch"]: e for e in c["events"] if e["type"] == "channel"}
    got = {x["ch"]: x for x in rescored["channels"]}
    out = ["ch %d: no channel line" % ch for ch in got if ch not in own]
    out += ["ch %d: not re-scored" % ch for ch in own if ch not in got]
    for ch in got:
        if ch in own and not channel_matches(own[ch], got[ch]):
            out.append("ch %d" % ch)
    analysis = next(e for e in c["events"] if e["type"] == "analysis")
    out += ["best %s" % band for band in BANDS
            if not best_matches(analysis, band, rescored["best"][band])]
    return out + pick_differences(analysis, rescored["pick"])


def rescore(tool, events, cc):
    """cycles(events), each whole one with "rescored" (the tool's output) and "differences"."""
    out = []
    for c in cycles(events):
        c = dict(c, rescored=None, differences=[])
        if not c["skipped"]:
            try:
                c["rescored"] = run_tool(tool, cc, tool_input(c))
            except RuntimeError as e:
                raise RuntimeError("cycle %d: %s" % (c["cycle"], e)) from None
            if events[0]["schema"] == 2:
                c["differences"] = differences(c, c["rescored"])
        out.append(c)
    return out


HEADER = ("ch", "capture", "rescored", "rule", "same_radios", "cover_radios", "overlap_radios",
          "same_load", "cover_load", "overlap_load", "wide")
ROW = "%4s %8s %8s %-10s %11s %12s %14s %9s %10s %12s %6s"


def report(name, events, cc, results):
    schema = events[0]["schema"]
    out = ["%s: schema %d, country %s" % (name, schema, cc)]
    for c in results:
        if c["rescored"] is None:
            continue
        own = {e["ch"]: e for e in c["events"] if e["type"] == "channel"}
        out += ["", "cycle %d" % c["cycle"], ROW % HEADER]
        for x in c["rescored"]["channels"]:
            score = "%.1f" % own[x["ch"]]["score"] if x["ch"] in own else "-"
            t = tool_text(x)
            out.append(ROW % (x["ch"], score, t[0], t[1] or "-", *t[2:]))
        out += ["%4s %8s %8s" % (ch, "%.1f" % own[ch]["score"], "-")
                for ch in own if ch not in {x["ch"] for x in c["rescored"]["channels"]}]
        analysis = next(e for e in c["events"] if e["type"] == "analysis")
        for band in BANDS:
            out.append("best %-4s capture %s  rescored %s" % (
                band, capture_best_text(analysis, band), best_text(c["rescored"]["best"][band])))
        out.append("pick 5    capture %s  rescored %s" % (
            capture_pick_text(analysis), tool_pick_text(c["rescored"]["pick"])))
        if schema == 2:
            out.append("cycle %d: %s" % (c["cycle"], "differs: " + ", ".join(c["differences"])
                                         if c["differences"] else "reproduced"))
    for title, key in (("skipped", "skipped"), ("flagged", "flagged")):
        listed = [c for c in results if c[key]]
        out += ["", "%s: %d" % (title, len(listed))]
        out += ["  cycle %d: %s" % (c["cycle"], ", ".join(c[key])) for c in listed]
    return "\n".join(out)


def main(argv=None):
    p = argparse.ArgumentParser(description="Re-score a -j capture with wsa_rescore.")
    p.add_argument("--country", help="country code, for a capture without a start line")
    p.add_argument("--tool", required=True, help="the wsa_rescore binary")
    p.add_argument("capture", help="a -j capture (.jsonl)")
    args = p.parse_args(argv)
    name = os.path.basename(args.capture)
    try:
        with open(args.capture, encoding="utf-8") as f:
            events = load(name, f)
        cc = country(events, args.country)
        results = rescore(args.tool, events, cc)
    except (OSError, ValueError, RuntimeError) as e:
        print("rescore.py: error: %s" % e, file=sys.stderr)
        return 1
    print(report(name, events, cc, results))
    if not any(c["rescored"] for c in results):
        print("rescore.py: no whole cycle found", file=sys.stderr)
        return 1
    failed = [c["cycle"] for c in results if c["differences"]]
    if failed:
        print("rescore.py: schema 2 cycles that don't reproduce: %s"
              % ", ".join(map(str, failed)), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
