import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCRIPT = os.path.join(ROOT, "scripts", "smoke-check.py")
FIXTURE = os.path.join(ROOT, "tests", "fixtures", "timing", "smoke.txt")

STOP_OK = "[2026-11-20 19:35:24.000] [INFO] [main.c:507] === Wi-Fi Spectrum Analyzer stopped (exit_code=0) ===\n"
STOP_BAD = "[2026-11-20 19:35:24.000] [INFO] [main.c:507] === Wi-Fi Spectrum Analyzer stopped (exit_code=1) ===\n"
ERROR_LINE = "[2026-11-20 19:35:23.900] [ERROR] [wifi_scanner.c:624] Failed to retrieve scan results\n"

# The fixture: 180 s, 18 completed scans, 10000 ms period logged, wake latency p99 0.012 ms, 17 APs at most.
def limits(seconds=180, p99_max_ms=2.0, min_aps=1):
    """smoke-check.py's limit arguments. The defaults pass on the fixture."""
    return ["--seconds", str(seconds), "--p99-max-ms", str(p99_max_ms), "--min-aps", str(min_aps)]


PASSING = limits()
WIDTH_LIMITS = ["--min-widths", "1", "--width-fails-max", "0"]
WIDE = {"width": 80, "center": 5210}


def log_record(level, message):
    return f"[2026-11-20 19:35:10.000] [{level}] [wifi_scanner.c:529] {message}\n"


def stop_line(reason, asked=3, count=9):
    return log_record("WARN", f"Width requests stopped after {asked} of {count} APs: {reason}")


PI_CAPTURE = os.path.join(ROOT, "tests", "fixtures", "jsonl", "pi-capture.jsonl")


def event(kind, **fields):
    return json.dumps({"schema": 1, "type": kind, **fields})


def cycle_events(n, aps=2, **ap_fields):
    return ([event("scan", cycle=n, ap_count=aps)]
            + [event("ap", cycle=n, bssid="b%d" % i, **ap_fields) for i in range(aps)]
            + [event("link", cycle=n), event("channel", cycle=n, ch=1),
                                  event("channel", cycle=n, ch=6), event("analysis", cycle=n)])


def whole_run(cycles=16, exit_code=0, **ap_fields):
    """The default is the minimum for the fixture log's 18 completed scans."""
    lines = [event("start")]
    for n in range(1, cycles + 1):
        lines += cycle_events(2 * n, **ap_fields)
    return lines + [event("shutdown", exit_code=exit_code)]


class SmokeCheckTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.dir)

    def log(self, *extra):
        """The fixture with extra lines appended."""
        path = os.path.join(self.dir, "smoke.log")
        shutil.copyfile(FIXTURE, path)
        with open(path, "a") as f:
            f.writelines(extra)
        return path

    def log_with_period(self, period_ms):
        """The fixture with its logged period changed to period_ms, plus STOP_OK."""
        path = os.path.join(self.dir, "smoke.log")
        with open(FIXTURE) as src, open(path, "w") as dst:
            dst.write(src.read().replace("period=10000 ms", "period=%d ms" % period_ms))
            dst.write(STOP_OK)
        return path

    def log_without(self, text, keep=0):
        """The fixture minus lines containing text (all but the first keep), plus STOP_OK."""
        path = os.path.join(self.dir, "smoke.log")
        with open(FIXTURE) as src, open(path, "w") as dst:
            for line in src:
                if text in line:
                    if keep <= 0:
                        continue
                    keep -= 1
                dst.write(line)
            dst.write(STOP_OK)
        return path

    def check(self, path, *args):
        """Run smoke-check.py on path with args."""
        p = subprocess.run([sys.executable, SCRIPT, *args, path],
                           capture_output=True, text=True)
        return p.returncode, p.stdout.strip()

    def test_pass_prints_summary(self):
        rc, out = self.check(self.log(STOP_OK), *PASSING)
        self.assertEqual(rc, 0, out)
        self.assertEqual(out, "PASS scans=18, p99=0.012ms, aps=17")

    def test_error_line_fails(self):
        rc, out = self.check(self.log(ERROR_LINE, STOP_OK), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL 1 ERROR line(s)")

    def test_too_few_cycles_fails(self):
        # 600 s at 10 s needs at least 60 - 2 = 58 completed scans.
        rc, out = self.check(self.log(STOP_OK), *limits(seconds=600))
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL scans=18, need >= 58")

    def test_cycle_floor_allows_two_missing(self):
        # 200 s needs 20 - 2 = 18: exactly what the fixture has.
        rc, out = self.check(self.log(STOP_OK), *limits(seconds=200))
        self.assertEqual(rc, 0, out)

    def test_wake_latency_over_threshold_fails(self):
        rc, out = self.check(self.log(STOP_OK), *limits(p99_max_ms=0.01))
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL wake latency p99=0.012ms, max 0.01ms")

    def test_too_few_aps_fails(self):
        rc, out = self.check(self.log(STOP_OK), *limits(min_aps=18))
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL aps=17, need >= 18")

    def test_missing_clean_stop_fails(self):
        rc, out = self.check(self.log(), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL no clean shutdown (=== Wi-Fi Spectrum Analyzer stopped (exit_code=0) ===)")

    def test_nonzero_exit_code_fails(self):
        rc, out = self.check(self.log(STOP_BAD), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL no clean shutdown (=== Wi-Fi Spectrum Analyzer stopped (exit_code=0) ===)")

    def test_first_failing_criterion_is_reported(self):
        # An ERROR line and a missing stop: the ERROR check comes first.
        rc, out = self.check(self.log(ERROR_LINE), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL 1 ERROR line(s)")

    def test_no_logged_period_fails(self):
        rc, out = self.check(self.log_without("fixed-rate, period="), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL no fixed-rate period in the log")

    def test_requested_but_uncompleted_scans_fail(self):
        # Every SCAN is still sent, but only 5 of 18 scans publish results.
        rc, out = self.check(self.log_without("Scan complete:", keep=5), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL scans=5, need >= 16")

    def test_no_wake_samples_fails(self):
        # Without logged lateness, wake latency would be the relative-sleep proxy.
        rc, out = self.check(self.log_without("Wake lateness"), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL no wake lateness samples")

    def test_scan_floor_uses_the_logged_period(self):
        # 180 s at a logged 5000 ms needs 36 - 2 = 34, and the fixture has 18.
        rc, out = self.check(self.log_with_period(5000), *PASSING)
        self.assertEqual(rc, 1)
        self.assertEqual(out, "FAIL scans=18, need >= 34")

    def test_scan_floor_rounds_down(self):
        # 180 s at 8700 ms: floor(20.69) - 2 = 18, exactly what the fixture has.
        rc, out = self.check(self.log_with_period(8700), *PASSING)
        self.assertEqual(rc, 0, out)

    def test_stop_banner_without_log_prefix_fails(self):
        bare = "=== Wi-Fi Spectrum Analyzer stopped (exit_code=0) ===\n"
        rc, out = self.check(self.log(bare), *PASSING)
        self.assertEqual(rc, 1)
        self.assertTrue(out.startswith("FAIL no clean shutdown"), out)

    def test_stop_text_inside_another_message_fails(self):
        echoed = ("[2026-11-20 19:35:23.000] [DEBUG] [wifi_scanner.c:389] Monitor event: "
                  '<3>CTRL-EVENT-SSID-TEMP-DISABLED id=0 ssid="stopped (exit_code=0)"\n')
        rc, out = self.check(self.log(echoed), *PASSING)
        self.assertEqual(rc, 1)
        self.assertTrue(out.startswith("FAIL no clean shutdown"), out)

    def test_json_out_written_whatever_the_verdict(self):
        analyzer = os.path.join(ROOT, "scripts", "analyze-timing.py")
        for extra, want_rc in (((), 1), ((STOP_OK,), 0)):
            log = self.log(*extra)
            out_json = os.path.join(self.dir, "smoke-%d.json" % want_rc)
            rc, out = self.check(log, *PASSING, "--json-out", out_json)
            self.assertEqual(rc, want_rc, out)
            with open(out_json) as f:
                got = json.load(f)
            want = json.loads(subprocess.run([sys.executable, analyzer, "--json", log],
                                             check=True, capture_output=True, text=True).stdout)
            self.assertEqual(got, want)

    def jsonl(self, lines):
        """The capture's path."""
        path = os.path.join(self.dir, "smoke.jsonl")
        with open(path, "w") as f:
            f.write("".join(line + "\n" for line in lines))
        return path

    def check_raw_jsonl(self, data):
        """smoke-check.py on a passing log and a -j capture of exactly these bytes."""
        path = os.path.join(self.dir, "raw.jsonl")
        with open(path, "wb") as f:
            f.write(data)
        return self.check(self.log(STOP_OK), *PASSING, "--jsonl", path)

    def check_jsonl(self, lines):
        """smoke-check.py on a passing log and the -j capture lines, or on a missing file if lines is None."""
        path = self.jsonl(lines) if lines is not None else os.path.join(self.dir, "absent.jsonl")
        return self.check(self.log(STOP_OK), *PASSING, "--jsonl", path)

    def test_jsonl_pass(self):
        rc, out = self.check_jsonl(whole_run())
        self.assertEqual(rc, 0, out)
        self.assertEqual(out, "PASS scans=18, p99=0.012ms, aps=17")

    def test_jsonl_pi_capture_passes(self):
        # Many channel lines per cycle, and a log with as many scans as the capture has cycles.
        log = self.log_without("Scan complete:", keep=6)
        rc, out = self.check(log, *limits(seconds=60), "--jsonl", PI_CAPTURE)
        self.assertEqual(rc, 0, out)

    def test_jsonl_missing_fails(self):
        rc, out = self.check_jsonl(None)
        self.assertEqual((rc, out), (1, "FAIL no jsonl (absent.jsonl)"))

    def test_jsonl_bad_line_fails(self):
        lines = whole_run()
        lines.insert(3, "not json")
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl line 4 isn't a JSON object"))
        lines[3] = "[1]"
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl line 4 isn't a JSON object"))

    def test_jsonl_invalid_utf8_fails_with_a_verdict(self):
        data = ("\n".join(whole_run()) + "\n").encode() + b'{"type": "x\xff"}\n'
        rc, out = self.check_raw_jsonl(data)
        self.assertEqual(rc, 1)
        self.assertTrue(out.startswith("FAIL jsonl line"), out)

    def test_jsonl_non_string_type_fails_with_a_verdict(self):
        lines = whole_run()
        lines[3] = event([])
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl line 4 has no event type"))

    def test_jsonl_without_start_fails(self):
        self.assertEqual(self.check_jsonl(whole_run()[1:]), (1, "FAIL jsonl doesn't begin with start"))

    def test_jsonl_without_shutdown_fails(self):
        self.assertEqual(self.check_jsonl(whole_run()[:-1]), (1, "FAIL jsonl doesn't end with shutdown"))

    def test_jsonl_nonzero_exit_code_fails(self):
        self.assertEqual(self.check_jsonl(whole_run(exit_code=1)), (1, "FAIL jsonl shutdown exit_code=1"))

    def test_jsonl_boolean_exit_code_fails(self):
        lines = whole_run()
        lines[-1] = event("shutdown", exit_code=False)
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl shutdown exit_code=False"))

    def test_jsonl_without_a_cycle_fails(self):
        self.assertEqual(self.check_jsonl(whole_run(cycles=0)), (1, "FAIL jsonl has no cycle"))

    def test_jsonl_dropped_fails(self):
        lines = whole_run()
        lines.insert(-1, event("dropped", count=3))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl has a dropped event"))

    def test_jsonl_missing_link_fails(self):
        lines = [l for l in whole_run() if '"type": "link"' not in l or '"cycle": 4' in l]
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 isn't whole"))

    def test_jsonl_ap_count_mismatch_fails(self):
        lines = whole_run()
        lines[1] = event("scan", cycle=2, ap_count=3)
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 isn't whole"))

    def test_jsonl_boolean_ap_count_fails(self):
        lines = whole_run()
        lines[1] = event("scan", cycle=2, ap_count=True)
        del lines[3]
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 isn't whole"))

    def assert_cycle_2_not_whole(self, edit):
        """edit changes the lines of cycle 2 (lines 1 to 7, slot 2) of a passing capture."""
        lines = whole_run()
        edit(lines)
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 isn't whole"))

    def test_jsonl_cycle_without_analysis_fails(self):
        self.assert_cycle_2_not_whole(lambda l: l.pop(7))

    def test_jsonl_cycle_with_a_link_among_the_channels_fails(self):
        self.assert_cycle_2_not_whole(lambda l: l.__setitem__(5, event("link", cycle=2)))

    def test_jsonl_cycle_with_an_ap_after_the_link_fails(self):
        def edit(l):
            l[3], l[4] = l[4], l[3]
        self.assert_cycle_2_not_whole(edit)

    def test_jsonl_cycle_without_channels_fails(self):
        self.assert_cycle_2_not_whole(lambda l: l.__delitem__(slice(5, 7)))

    def test_jsonl_cycle_cut_after_the_link_fails(self):
        self.assert_cycle_2_not_whole(lambda l: l.__delitem__(slice(5, 8)))

    def test_jsonl_line_with_another_cycle_number_fails(self):
        self.assert_cycle_2_not_whole(lambda l: l.__setitem__(3, event("ap", cycle=6, bssid="b1")))

    def test_jsonl_line_without_a_cycle_number_fails(self):
        self.assert_cycle_2_not_whole(lambda l: l.__setitem__(4, event("link")))

    def test_jsonl_boolean_cycle_number_fails(self):
        # True == 1, so a bool needs its own check.
        for at, line in ((3, event("ap", cycle=True, bssid="b1")), (4, event("link", cycle=True)),
                         (5, event("channel", cycle=True, ch=1)), (7, event("analysis", cycle=True))):
            lines = whole_run()
            lines[1] = event("scan", cycle=1, ap_count=2)
            lines[2:4] = [event("ap", cycle=1, bssid="b0"), event("ap", cycle=1, bssid="b1")]
            lines[4:8] = [event("link", cycle=1), event("channel", cycle=1, ch=1),
                          event("channel", cycle=1, ch=6), event("analysis", cycle=1)]
            lines[at] = line
            self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 1 isn't whole"), at)

    def test_jsonl_scan_failed_without_an_integer_cycle_fails(self):
        for fields in ({}, {"cycle": None}, {"cycle": "3"}, {"cycle": True}):
            lines = whole_run()
            lines.insert(8, event("scan_failed", reason="x", **fields))
            self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl scan_failed has no integer cycle"), fields)

    def test_jsonl_empty_path_fails_as_missing(self):
        rc, out = self.check(self.log(STOP_OK), *PASSING, "--jsonl", "")
        self.assertEqual((rc, out), (1, "FAIL no jsonl ()"))

    def test_jsonl_failed_slot_cant_be_reused_by_a_later_scan(self):
        lines = whole_run()
        lines.insert(8, event("scan_failed", cycle=4, reason="x"))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 4 doesn't follow cycle 4"))

    def test_jsonl_failed_scan_doesnt_count_as_a_cycle(self):
        lines = whole_run(cycles=15)
        lines.insert(-1, event("scan_failed", cycle=100, reason="x"))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycles=15, need >= 16"))

    def test_jsonl_odd_values_give_one_printable_line(self):
        lines = whole_run()
        lines[-1] = '{"type": "shutdown", "exit_code": "\\ud800\\n\\t"}'
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl shutdown exit_code='\\ud800\\n\\t'"))
        lines = whole_run()
        lines[1] = '{"type": "scan", "cycle": "a\\nb", "ap_count": 2}'
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 'a\\nb' isn't whole"))

    def test_jsonl_invalid_utf8_inside_an_event_fails(self):
        lines = whole_run()
        data = ("\n".join(lines[:3]) + "\n").encode() + b'{"type": "ap", "ssid": "\xed\xa0\x80"}\n'
        rc, out = self.check_raw_jsonl(data)
        self.assertEqual((rc, out), (1, "FAIL jsonl line 4 isn't a JSON object"))

    def test_jsonl_nan_fails(self):
        for constant in ("NaN", "Infinity", "-Infinity"):
            lines = whole_run()
            lines[5] = '{"type": "channel", "cycle": 2, "score": %s}' % constant
            self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl line 6 isn't a JSON object"), constant)

    def test_jsonl_huge_ap_count_fails_with_a_verdict(self):
        lines = whole_run()
        lines[1] = event("scan", cycle=2, ap_count=2 ** 64 - 1)
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 isn't whole"))

    def test_jsonl_overrun_after_overrun_fails(self):
        lines = whole_run()
        lines[8:8] = [event("overrun", skipped=1, total=1), event("overrun", skipped=1, total=2)]
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl overrun isn't followed by a scan"))

    @unittest.skipIf(os.geteuid() == 0, "root reads a mode 0 file")
    def test_jsonl_unreadable_fails_with_a_verdict(self):
        path = self.jsonl(whole_run())
        os.chmod(path, 0)
        rc, out = self.check(self.log(STOP_OK), *PASSING, "--jsonl", path)
        self.assertEqual((rc, out), (1, "FAIL jsonl unreadable (smoke.jsonl)"))

    def test_jsonl_deeply_nested_line_fails_with_a_verdict(self):
        data = ("\n".join(whole_run()) + "\n").encode() + b"[" * 100000 + b"]" * 100000 + b"\n"
        rc, out = self.check_raw_jsonl(data)
        self.assertEqual((rc, out), (1, "FAIL jsonl line %d isn't a JSON object" % (len(whole_run()) + 1)))

    def test_jsonl_event_before_the_first_scan_fails(self):
        lines = whole_run()
        lines.insert(1, event("ap", cycle=2, bssid="b0"))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl has an event outside a cycle"))

    def test_jsonl_event_after_analysis_fails(self):
        lines = whole_run()
        lines.insert(8, event("channel", cycle=2, ch=6))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl has an event outside a cycle"))

    def test_jsonl_scan_failed_or_overrun_inside_a_cycle_fails(self):
        for extra in (event("scan_failed", cycle=3, reason="x"), event("overrun", skipped=1, total=1)):
            for at in (3, 5, 6):
                lines = whole_run()
                lines.insert(at, extra)
                self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 isn't whole"), (extra, at))

    def test_jsonl_overrun_before_shutdown_fails(self):
        lines = whole_run()
        lines.insert(-1, event("overrun", skipped=1, total=1))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl overrun isn't followed by a scan"))

    def test_jsonl_scan_failed_between_cycles_passes(self):
        lines = whole_run()
        lines[8:8] = [event("scan_failed", cycle=3, reason="x"), event("overrun", skipped=1, total=1)]
        rc, out = self.check_jsonl(lines)
        self.assertEqual(rc, 0, out)

    def test_jsonl_unknown_event_types_are_skipped(self):
        lines = whole_run()
        lines[3:3] = [event("future", cycle=2)]
        lines[1:1] = [event("future")]
        rc, out = self.check_jsonl(lines)
        self.assertEqual(rc, 0, out)

    def test_jsonl_repeated_or_decreasing_cycle_numbers_fail(self):
        for second in (2, 1):
            lines = whole_run()
            lines[8:15] = cycle_events(second)
            self.assertEqual(self.check_jsonl(lines),
                             (1, f"FAIL jsonl cycle {second} doesn't follow cycle 2"), second)

    def test_jsonl_scan_failed_reusing_a_slot_fails(self):
        lines = whole_run()
        lines.insert(8, event("scan_failed", cycle=2, reason="x"))
        self.assertEqual(self.check_jsonl(lines), (1, "FAIL jsonl cycle 2 doesn't follow cycle 2"))

    def test_jsonl_fewer_cycles_than_completed_scans_fails(self):
        # The fixture log has 18 completed scans, so at least 16 cycles are needed.
        self.assertEqual(self.check_jsonl(whole_run(cycles=15)), (1, "FAIL jsonl cycles=15, need >= 16"))

    def check_widths(self, lines, *log_extra, limits=WIDTH_LIMITS):
        """smoke-check.py on the fixture log plus log_extra, and the capture lines."""
        return self.check(self.log(*log_extra, STOP_OK), *PASSING, "--jsonl", self.jsonl(lines), *limits)

    def test_width_failure_fails(self):
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("request failed"))
        self.assertEqual((rc, out), (1, "FAIL 1 width request stop(s) other than budget, max 0"))

    def test_width_refusal_fails(self):
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("request refused"))
        self.assertEqual((rc, out), (1, "FAIL 1 width request stop(s) other than budget, max 0"))

    def test_link_failure_stop_fails(self):
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("link query failed", 0))
        self.assertEqual((rc, out), (1, "FAIL 1 width request stop(s) other than budget, max 0"))

    def test_unknown_stop_reason_fails(self):
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("something new"))
        self.assertEqual((rc, out), (1, "FAIL 1 width request stop(s) other than budget, max 0"))

    def test_budget_stop_passes_and_is_reported(self):
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("budget"), stop_line("budget", 5))
        self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=32, budget_stops=2"))

    def test_width_fails_within_max_pass(self):
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("request failed"), stop_line("budget"),
                                    limits=["--min-widths", "1", "--width-fails-max", "1"])
        self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=32, budget_stops=1"))
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("request failed"), stop_line("request refused"),
                                    limits=["--min-widths", "1", "--width-fails-max", "1"])
        self.assertEqual((rc, out), (1, "FAIL 2 width request stop(s) other than budget, max 1"))

    def test_stop_phrase_in_status_reply_ignored(self):
        # A multi-line STATUS reply is logged as one record plus continuation lines.
        reply = (log_record("DEBUG", "STATUS reply: bssid=02:00:00:00:00:10")
                 + "ssid=Width requests stopped after 3 of 9 APs: request failed\n"
                 + "Width requests stopped after 3 of 9 APs: request failed\n")
        rc, out = self.check_widths(whole_run(**WIDE), reply)
        self.assertEqual(rc, 0, out)

    def test_stop_phrase_in_debug_event_ignored(self):
        event_line = log_record("DEBUG", "Monitor event: <3>CTRL-EVENT-X Width requests stopped after 3 of 9 APs: request failed")
        debug_line = log_record("DEBUG", "Width requests stopped after 3 of 9 APs: request failed")
        embedded = log_record("WARN", "Odd: Width requests stopped after 3 of 9 APs: request failed")
        rc, out = self.check_widths(whole_run(**WIDE), event_line, debug_line, embedded)
        self.assertEqual(rc, 0, out)

    def test_no_widths_fails(self):
        rc, out = self.check_widths(whole_run())
        self.assertEqual((rc, out), (1, "FAIL widths=0, need >= 1"))

    def test_width_without_center_not_counted(self):
        for fields in ({"width": 80}, {"width": 80, "center": None}, {"width": 80, "center": "5210"},
                       {"width": 80, "center": True}, {"width": 30, "center": 5210},
                       {"width": True, "center": 5210}, {"width": 80.0, "center": 5210},
                       {"width": None, "center": None}):
            rc, out = self.check_widths(whole_run(**fields))
            self.assertEqual((rc, out), (1, "FAIL widths=0, need >= 1"), fields)

    def test_min_widths_counts_ap_events(self):
        lines = whole_run()
        lines[2] = event("ap", cycle=2, bssid="b0", **WIDE)
        rc, out = self.check_widths(lines, limits=["--min-widths", "1", "--width-fails-max", "0"])
        self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=1, budget_stops=0"))
        rc, out = self.check_widths(lines, limits=["--min-widths", "2", "--width-fails-max", "0"])
        self.assertEqual((rc, out), (1, "FAIL widths=1, need >= 2"))

    def test_min_widths_alone_ignores_stops(self):
        only = ["--min-widths", "1"]
        rc, out = self.check_widths(whole_run(), limits=only)
        self.assertEqual((rc, out), (1, "FAIL widths=0, need >= 1"))
        rc, out = self.check_widths(whole_run(**WIDE), stop_line("request refused"), limits=only)
        self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=32, budget_stops=0"))

    def test_width_fails_max_alone_ignores_widths(self):
        only = ["--width-fails-max", "0"]
        rc, out = self.check_widths(whole_run(), stop_line("request refused"), limits=only)
        self.assertEqual((rc, out), (1, "FAIL 1 width request stop(s) other than budget, max 0"))
        rc, out = self.check_widths(whole_run(), stop_line("budget"), limits=only)
        self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=0, budget_stops=1"))

    def test_stop_criterion_is_reported_before_widths(self):
        rc, out = self.check_widths(whole_run(), stop_line("request refused"))
        self.assertEqual((rc, out), (1, "FAIL 1 width request stop(s) other than budget, max 0"))

    def test_each_width_counts(self):
        for width in (20, 40, 80, 160):
            lines = whole_run()
            lines[2] = event("ap", cycle=2, bssid="b0", width=width, center=5210)
            rc, out = self.check_widths(lines)
            self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=1, budget_stops=0"), width)

    def test_width_on_another_event_type_not_counted(self):
        lines = whole_run()
        lines[4] = event("link", cycle=2, **WIDE)
        rc, out = self.check_widths(lines)
        self.assertEqual((rc, out), (1, "FAIL widths=0, need >= 1"))

    def test_pass_line_reports_widths(self):
        rc, out = self.check_widths(whole_run(width=20, center=2437))
        self.assertEqual((rc, out), (0, "PASS scans=18, p99=0.012ms, aps=17, widths=32, budget_stops=0"))

    def test_width_options_need_jsonl(self):
        for option in (["--min-widths", "1"], ["--width-fails-max", "0"], WIDTH_LIMITS):
            rc, out = self.check(self.log(STOP_OK), *PASSING, *option)
            self.assertEqual(rc, 2, option)

    def test_no_jsonl_option_keeps_five_criteria(self):
        rc, out = self.check(self.log(STOP_OK), *PASSING)
        self.assertEqual(rc, 0, out)

    def test_missing_log_fails(self):
        rc, out = self.check(os.path.join(self.dir, "absent.log"), *PASSING)
        self.assertEqual(rc, 1)
        self.assertTrue(out.startswith("FAIL no log"), out)


if __name__ == "__main__":
    unittest.main()
