#!/usr/bin/env python3
"""Pass/fail verdict for a Pi smoke-run log (used by scripts/ci-local.sh).

Usage: smoke-check.py --seconds N --p99-max-ms X --min-aps K [--json-out PATH]
       [--jsonl PATH [--min-widths K] [--width-fails-max M]] <smoke.log>

The criteria don't depend on the RF environment. Checked in this order,
and the first that fails is reported:
  1. no ERROR lines
  2. at least floor(N * 1000 / P) - 2 completed scans ("Scan complete"),
     where P is the period the app logged ("fixed-rate, period=P ms")
  3. logged wake lateness samples, with p99 <= X ms
  4. at least K APs in some scan (the radio and supplicant are up)
  5. a clean shutdown: main.c's "=== ... stopped (exit_code=0) ===" banner
  6. with --jsonl, the -j capture: every line a JSON object, "start" first,
     "shutdown" with exit_code 0 last, no "dropped" event, every cycle whole
     (scan, its ap lines, link, channel lines, analysis), cycle numbers
     increasing, at least completed scans - 2 cycles. Unknown event types are skipped.
  7. with --width-fails-max M, at most M "Width requests stopped" warnings
     whose reason isn't "budget" (a stop for the budget is the design working)
  8. with --min-widths K, at least K ap events with a width of 20, 40, 80 or
     160 MHz and an integer center
  Both need --jsonl.

Prints one line, "PASS scans=..., p99=...ms, aps=..." (exit 0), with
", widths=N, budget_stops=N" added when either width option is given, or
"FAIL <criterion>" (exit 1). --json-out also writes the log's summary, in
the schema of analyze-timing.py --json, whatever the verdict.
"""

import argparse
import importlib.util
import json
import os
import re
import sys


def load_analyzer():
    """Import analyze-timing.py, whose hyphenated name rules out a plain import."""
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "analyze-timing.py")
    spec = importlib.util.spec_from_file_location("analyze_timing", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def verdict(s, seconds, p99_max_ms, min_aps, clean_stop):
    """(passed, message) for summary s of a smoke log, clean_stop names the banner."""
    if s["error"]:
        return False, f"{s['error']} ERROR line(s)"
    if not s["period_ms"]:
        return False, "no fixed-rate period in the log"
    need = int(seconds * 1000 // s["period_ms"]) - 2
    if s["completed"] < need:
        return False, f"scans={s['completed']}, need >= {need}"
    if not s["wake_samples"]:
        return False, "no wake lateness samples"
    p99 = s["metrics"]["wake latency"]["p99"]
    if p99 > p99_max_ms:
        return False, f"wake latency p99={p99:g}ms, max {p99_max_ms:g}ms"
    if s["max_aps"] < min_aps:
        return False, f"aps={s['max_aps']}, need >= {min_aps}"
    if not s["clean_stop"]:
        return False, f"no clean shutdown ({clean_stop})"
    return True, f"scans={s['completed']}, p99={p99:g}ms, aps={s['max_aps']}"


STOP = re.compile(r"Width requests stopped after (\d+) of (\d+) APs: (.*)")
WIDTHS = (20, 40, 80, 160)
KNOWN_EVENTS = {"start", "scan", "ap", "link", "channel", "analysis", "scan_failed", "overrun",
                "dropped", "shutdown"}


def is_int(v):
    return isinstance(v, int) and not isinstance(v, bool)


def show(v):
    """v for a verdict line: a validated integer as is, anything else escaped to one printable line."""
    return str(v) if is_int(v) else ascii(v)


def reject_constant(name):
    raise ValueError(name)


def whole_cycle(events):
    """Whether events, a scan and what followed it, are one whole cycle."""
    scan = events[0]
    n = scan.get("ap_count")
    if not is_int(n) or not 0 <= n <= len(events) or not is_int(scan.get("cycle")):
        return False
    types = [e["type"] for e in events]
    rest = types[n + 2:]
    return (types[:n + 2] == ["scan"] + ["ap"] * n + ["link"]
            and len(rest) >= 2 and rest[-1] == "analysis" and set(rest[:-1]) == {"channel"}
            and all(is_int(e.get("cycle")) and e["cycle"] == scan["cycle"] for e in events))


def width_stops(path, analyzer):
    """(stops other than budget, stops for the budget) among the WARN records of the log at path."""
    other = budget = 0
    for message in analyzer.parse(path)[1]["WARN"]:
        stop = STOP.fullmatch(message)
        if stop:
            if stop.group(3) == "budget":
                budget += 1
            else:
                other += 1
    return other, budget


def has_width(e):
    return e["type"] == "ap" and e.get("width") in WIDTHS and is_int(e["width"]) and is_int(e.get("center"))


def jsonl_problem(path, completed, events):
    """Why the -j capture at path fails criterion 6, or None if it passes.
    completed is the log's completed scans. Appends the capture's events to events."""
    if not os.path.isfile(path):
        return f"no jsonl ({os.path.basename(path)})"
    try:
        with open(path, "rb") as f:
            for i, line in enumerate(f, 1):
                try:
                    event = json.loads(line.decode("utf-8"), parse_constant=reject_constant)
                except (ValueError, RecursionError):
                    event = None
                if not isinstance(event, dict):
                    return f"jsonl line {i} isn't a JSON object"
                if not isinstance(event.get("type"), str):
                    return f"jsonl line {i} has no event type"
                events.append(event)
    except OSError:
        return f"jsonl unreadable ({os.path.basename(path)})"
    if not events or events[0]["type"] != "start":
        return "jsonl doesn't begin with start"
    if events[-1]["type"] != "shutdown":
        return "jsonl doesn't end with shutdown"
    code = events[-1].get("exit_code")
    if not is_int(code) or code != 0:
        return f"jsonl shutdown exit_code={show(code)}"
    if any(e["type"] == "dropped" for e in events):
        return "jsonl has a dropped event"
    cycles = []
    is_open = overrun = False
    slot = None
    for e in events[1:-1]:
        kind = e["type"]
        if kind not in KNOWN_EVENTS:
            continue
        if not is_open and kind == "overrun":
            if overrun:
                return "jsonl overrun isn't followed by a scan"
            overrun = True
            continue
        if kind == "scan" or (not is_open and kind == "scan_failed"):
            overrun = False
            if is_int(e.get("cycle")):
                if slot is not None and e["cycle"] <= slot:
                    return f"jsonl cycle {e['cycle']} doesn't follow cycle {slot}"
                slot = e["cycle"]
            elif kind == "scan_failed":
                return "jsonl scan_failed has no integer cycle"
            if kind == "scan_failed":
                continue
            cycles.append([])
            is_open = True
        if not cycles or not is_open:
            return "jsonl has an event outside a cycle"
        cycles[-1].append(e)
        if kind == "analysis":
            is_open = False
    if overrun:
        return "jsonl overrun isn't followed by a scan"
    if not cycles:
        return "jsonl has no cycle"
    for c in cycles:
        if not whole_cycle(c):
            return f"jsonl cycle {show(c[0].get('cycle'))} isn't whole"
    if len(cycles) < completed - 2:
        return f"jsonl cycles={len(cycles)}, need >= {completed - 2}"
    return None


def width_verdict(a, log, analyzer, events, message):
    """(passed, message) after criteria 7 and 8, message being the passing line so far."""
    other, budget = width_stops(log, analyzer)
    widths = sum(has_width(e) for e in events)
    if a.width_fails_max is not None and other > a.width_fails_max:
        return False, f"{other} width request stop(s) other than budget, max {a.width_fails_max}"
    if a.min_widths is not None and widths < a.min_widths:
        return False, f"widths={widths}, need >= {a.min_widths}"
    return True, f"{message}, widths={widths}, budget_stops={budget}"


def main(argv):
    """Parse the arguments, print the verdict line and return the exit code."""
    ap = argparse.ArgumentParser(description="Pass/fail verdict for a Pi smoke-run log.")
    ap.add_argument("--seconds", type=int, required=True, help="run length")
    ap.add_argument("--p99-max-ms", type=float, required=True, help="wake latency p99 limit")
    ap.add_argument("--min-aps", type=int, required=True, help="fewest APs one scan must see")
    ap.add_argument("--json-out", help="also write the log's summary here")
    ap.add_argument("--jsonl", help="also check the -j capture here")
    ap.add_argument("--min-widths", type=int, help="fewest ap events with a width (needs --jsonl)")
    ap.add_argument("--width-fails-max", type=int,
                    help="most width request stops other than budget (needs --jsonl)")
    ap.add_argument("log")
    a = ap.parse_args(argv)
    if a.jsonl is None and (a.min_widths is not None or a.width_fails_max is not None):
        ap.error("--min-widths and --width-fails-max need --jsonl")
    if not os.path.isfile(a.log):
        passed, message = False, f"no log ({os.path.basename(a.log)})"
    else:
        analyzer = load_analyzer()
        s = analyzer.summary(a.log)
        if a.json_out:
            with open(a.json_out, "w") as f:
                json.dump({a.log: s}, f, indent=2)
                f.write("\n")
        passed, message = verdict(s, a.seconds, a.p99_max_ms, a.min_aps, analyzer.CLEAN_STOP)
        if passed and a.jsonl is not None:
            events = []
            problem = jsonl_problem(a.jsonl, s["completed"], events)
            if problem:
                passed, message = False, problem
            elif a.min_widths is not None or a.width_fails_max is not None:
                passed, message = width_verdict(a, a.log, analyzer, events, message)
    print(("PASS " if passed else "FAIL ") + message)
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
