"""Tests for scripts/ci-local.sh's gates.

Each test runs the real ci-local.sh in a throwaway git repository whose
commit looks pushed (refs/remotes/origin/main points at it). Stubs stand in
for everything outside it: qnx-build.sh, deploy.sh and measure-timing.sh in
the copy, and gh and ssh on PATH. The stubs check how they're called and log
it, so a test can check the exit code, the statuses GitHub was asked to post
and the report left in build/ci/<sha>/.

Every run gets its own process group, which a cleanup kills whatever the
test's outcome, so a regressed watchdog can't leave stubs running.
"""

import os
import shutil
import signal
import subprocess
import tempfile
import time
import unittest

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
FIXTURE = os.path.join(ROOT, "tests", "fixtures", "timing", "smoke.txt")
# 16 whole cycles: the fixture log has 18 completed scans.
WHOLE_RUN = ['{"schema": 1, "type": "start"}']
for _n in range(16):
    WHOLE_RUN += [f'{{"schema": 1, "type": "{t}", "cycle": {_n}{extra}}}'
                  for t, extra in (("scan", ', "ap_count": 1'), ("ap", ', "width": 80, "center": 5210'), ("link", ""),
                                   ("channel", ""), ("analysis", ""))]
WHOLE_RUN.append('{"schema": 1, "type": "shutdown", "exit_code": 0}')
STOP_OK = "[2026-11-20 19:35:24.000] [INFO] [main.c:507] === Wi-Fi Spectrum Analyzer stopped (exit_code=0) ===\n"

# The real scripts ci-local.sh runs or sources. The rest are stubs below.
COPIED = ["ci-local.sh", "local-env.sh", "ci-thresholds.env", "smoke-check.py", "analyze-timing.py"]
# Variables from a developer's shell that would change what the run does:
# the project's settings, the stubs' controls, git's, and bash's own hooks.
SCRUBBED_PREFIXES = ("WSA_", "CI_", "STUB_", "GIT_", "BASH_FUNC_")
SCRUBBED = {"MEASURE_LOCAL_DIR", "CDPATH", "BASH_ENV", "ENV", "SHELLOPTS", "BASHOPTS"}
# The watchdog's limits in the copy: the run may take --seconds + OVERHEAD,
# and KILL follows TERM after GRACE seconds.
OVERHEAD = 1
GRACE = 2

QNX_BUILD = """#!/bin/sh
[ "$*" = clean ] || { echo "qnx-build.sh called with '$*'"; exit 9; }
mkdir -p build/qnx && printf binary >build/qnx/wifi_spectrum_analyzer
echo "CMAKE_PROJECT_VERSION:STATIC=${STUB_VERSION:-0.2.0}" >build/qnx/CMakeCache.txt
"""
DEPLOY = """#!/bin/sh
echo "$#:$*" >>"$STUB_LOG/deploy-args.txt"
echo deployed
"""
# STUB_CAPTURE picks the capture's behaviour:
#   pass      a complete smoke log and smoke.jsonl
#   nojsonl   a complete smoke log without smoke.jsonl
#   failing   a log without the clean-stop banner, so smoke-check says FAIL
#   fail      a complete log, then exit 4 (the log must not be judged)
#   rawleft   a complete log and smoke.jsonl, then exit 3 (the Pi's *.jsonl couldn't be deleted)
#   early     exit 130 at once without writing anything (not a timeout)
#   hang      like measure-timing.sh: a TERM trap and a foreground child, so
#             the trap only runs once the child is gone
#   finishes  like hang, but its trap exits 3: it finished on its own after
#             the deadline, so it's a failed run, not a timeout
#   stubborn  survives TERM, and keeps a long-lived foreground child that
#             only the KILL stage removes
# Its output goes to a file, so a surviving child can't hold the test's pipe.
# Events are logged to events.txt as "<name> <wall-clock seconds>".
MEASURE = """#!/usr/bin/env bash
exec >>"$STUB_LOG/capture-out.txt" 2>&1
now() { python3 -c 'import time; print("%.3f" % time.time())'; }
event() { echo "$1 $(now)" >>"$STUB_LOG/events.txt"; }
IFS='|'; echo "$#:$*" >>"$STUB_LOG/capture-args.txt"; unset IFS
case "$MEASURE_LOCAL_DIR" in
  "$STUB_REPO"/*) ;;
  *) echo "MEASURE_LOCAL_DIR '$MEASURE_LOCAL_DIR' is outside the test repo"; exit 99 ;;
esac
write_log() {
    mkdir -p "$MEASURE_LOCAL_DIR"
    { cat "$STUB_FIXTURE"; printf '%s' "$1"; } >"$MEASURE_LOCAL_DIR/smoke.log"
}
write_jsonl() { cp "$STUB_JSONL" "$MEASURE_LOCAL_DIR/smoke.jsonl"; }
event start
case "${STUB_CAPTURE:-pass}" in
  pass) write_log "$STUB_STOP"; write_jsonl ;;
  nojsonl) write_log "$STUB_STOP" ;;
  failing) write_log ""; write_jsonl ;;
  fail) write_log "$STUB_STOP"; write_jsonl; exit 4 ;;
  rawleft) write_log "$STUB_STOP"; write_jsonl; exit 3 ;;
  early) exit 130 ;;
  hang)
    trap 'event TERM; exit 143' TERM
    sleep 1000
    event carried-on ;;
  finishes)
    trap 'event TERM; exit 4' TERM
    sleep 1000 ;;
  stubborn)
    trap 'event TERM' TERM
    while :; do sleep 1000; done ;;
esac
"""
# gh: logged in, finds the repo, and accepts a well-formed status post
# (POST, every field as an -f pair) unless its state is STUB_GH_REJECT. Each
# post is logged as tab-separated endpoint, context, state and description.
# Release commands are logged to releases.txt, and the release exists when
# STUB_RELEASE_EXISTS is set.
GH = """#!/bin/sh
case "$1" in
  auth) exit 0 ;;
  repo) echo owner/repo; exit 0 ;;
  release)
    echo "$*" >>"$STUB_LOG/releases.txt"
    [ "$2" != view ] || [ -n "$STUB_RELEASE_EXISTS" ]
    exit ;;
  api) ;;
  *) exit 1 ;;
esac
shift
method=""; endpoint=""; state=""; context=""; desc=""; prev=""
for a in "$@"; do
  case "$prev:$a" in
    -X:*) method="$a" ;;
    -f:state=*) state="${a#state=}" ;;
    -f:context=*) context="${a#context=}" ;;
    -f:description=*) desc="${a#description=}" ;;
    -f:*) echo "unexpected field $a" >&2; exit 2 ;;
    *:repos/*) endpoint="$a" ;;
    *:-X|*:-f) ;;
    *) echo "unexpected argument $a" >&2; exit 2 ;;
  esac
  prev="$a"
done
[ "$method" = POST ] && [ -n "$endpoint" ] && [ -n "$state" ] && [ -n "$context" ] \\
    || { echo "malformed status post: $*" >&2; exit 2; }
printf '%s\\t%s\\t%s\\t%s\\n' "$endpoint" "$context" "$state" "$desc" >>"$STUB_LOG/posts.txt"
[ "$state" != "${STUB_GH_REJECT:-none}" ]
"""
# ssh: the reachability probe is "ssh <options> u@h true"; anything else, or
# STUB_SSH_FAIL, fails.
SSH = """#!/bin/sh
for last in "$@"; do :; done
[ "$last" = true ] || exit 255
eval "target=\\${$(($# - 1))}"
echo "$target" >>"$STUB_LOG/ssh-targets.txt"
[ -z "$STUB_SSH_FAIL" ]
"""


def write(path, text, mode=0o755):
    """Write text to path and set its mode."""
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, mode)


def clean_env():
    """The caller's environment without the SCRUBBED variables, and with git's
    global and system config switched off."""
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(SCRUBBED_PREFIXES) and k not in SCRUBBED}
    env["GIT_CONFIG_GLOBAL"] = os.devnull
    env["GIT_CONFIG_NOSYSTEM"] = "1"
    return env


def group_alive(pgid):
    """Whether any process is left in process group pgid."""
    try:
        os.killpg(pgid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


class CiLocalTest(unittest.TestCase):
    def setUp(self):
        # Resolved, so it matches the path ci-local.sh derives with pwd (macOS: /private/var).
        self.dir = os.path.realpath(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.repo = os.path.join(self.dir, "repo")
        self.stubs = os.path.join(self.dir, "stubs")
        self.logs = os.path.join(self.dir, "logs")
        for d in (os.path.join(self.repo, "scripts"), self.stubs, self.logs):
            os.makedirs(d)
        for name in COPIED:
            shutil.copy2(os.path.join(ROOT, "scripts", name), os.path.join(self.repo, "scripts", name))
        write(os.path.join(self.repo, "scripts", "qnx-build.sh"), QNX_BUILD)
        write(os.path.join(self.repo, "scripts", "deploy.sh"), DEPLOY)
        write(os.path.join(self.repo, "scripts", "measure-timing.sh"), MEASURE)
        self.edit_line("scripts/ci-thresholds.env", "CI_PI_OVERHEAD=240", f"CI_PI_OVERHEAD={OVERHEAD}")
        self.edit_line("scripts/ci-local.sh", "TIMEOUT_GRACE=30", f"TIMEOUT_GRACE={GRACE}")
        write(os.path.join(self.repo, "CHANGELOG.md"), "## [9.9.9]\n\n- Later\n\n## [0.2.0]\n\n- First\n", 0o644)
        self.eula = os.path.join(self.dir, "eula.txt")
        write(self.eula, "EULA\n", 0o644)
        self.jsonl = os.path.join(self.dir, "smoke.jsonl")
        write(self.jsonl, "".join(line + "\n" for line in WHOLE_RUN), 0o644)
        write(os.path.join(self.stubs, "gh"), GH)
        write(os.path.join(self.stubs, "ssh"), SSH)
        self.git("init", "-q")
        self.commit("-A", "test")
        self.pgids = []
        self.addCleanup(self.kill_groups)

    def git(self, *args):
        """Run git in the test repo without the caller's config, and return its stdout."""
        return subprocess.run(["git", "-C", self.repo, *args], check=True, capture_output=True,
                              text=True, env=clean_env()).stdout.strip()

    def edit_line(self, rel, old, new):
        """Replace the line old with new in the copied rel, which must have it exactly once."""
        path = os.path.join(self.repo, rel)
        with open(path) as f:
            lines = f.read().splitlines(keepends=True)
        hits = [i for i, line in enumerate(lines) if line.rstrip("\n") == old]
        self.assertEqual(len(hits), 1, f"{rel} should have the line {old!r} once")
        lines[hits[0]] = new + "\n"
        with open(path, "w") as f:
            f.writelines(lines)

    def commit(self, add, message):
        """Stage with `git add add`, commit and "push" (origin/main is HEAD), and point sha and out at it."""
        self.git("add", add)
        self.git("-c", "user.name=t", "-c", "user.email=t@example.com", "-c", "commit.gpgsign=false",
                 "commit", "-qm", message)
        self.git("update-ref", "refs/remotes/origin/main", "HEAD")
        self.sha = self.git("rev-parse", "HEAD")
        self.out = os.path.join(self.repo, "build", "ci", self.sha)

    def commit_edits(self):
        """Commit what edit_line changed since the last commit, which ci-local.sh needs. Tracked
        files only, so a first run's build output stays out."""
        self.commit("-u", "edit")

    def kill_groups(self):
        """KILL whatever is left of every run's process group."""
        for pgid in self.pgids:
            try:
                os.killpg(pgid, signal.SIGKILL)
            except (ProcessLookupError, PermissionError):
                pass

    def run_ci(self, *args, timeout=60, **stub_env):
        """Run ci-local.sh with args in its own process group, and return
        (exit code, output, wall-clock time it ended)."""
        env = clean_env()
        env.update({
            "PATH": self.stubs + os.pathsep + env["PATH"],
            "STUB_LOG": self.logs,
            "STUB_REPO": self.repo,
            "STUB_FIXTURE": FIXTURE,
            "STUB_STOP": STOP_OK,
            "STUB_JSONL": self.jsonl,
        })
        env.update(stub_env)
        p = subprocess.Popen(["bash", "scripts/ci-local.sh", *args], cwd=self.repo, env=env,
                             stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True, start_new_session=True)
        self.pgids.append(p.pid)
        try:
            out, _ = p.communicate(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.kill_groups()
            out, _ = p.communicate()
            self.fail(f"ci-local.sh ran over {timeout}s:\n{out}")
        return p.returncode, out, time.time()

    def tag_pushed(self, tag):
        """Tag HEAD and push the tag to a bare origin, so ls-remote finds it."""
        origin = os.path.join(self.dir, "origin.git")
        subprocess.run(["git", "init", "-q", "--bare", origin], check=True, env=clean_env())
        self.git("remote", "add", "origin", origin)
        self.git("tag", tag)
        self.git("push", "-q", "origin", tag)

    def read_lines(self, name):
        """The lines of a stub log, or [] if the stub never wrote it."""
        path = os.path.join(self.logs, name)
        if not os.path.exists(path):
            return []
        with open(path) as f:
            return f.read().splitlines()

    def events(self):
        """The capture's events as {name: wall-clock seconds}."""
        return {name: float(t) for name, t in (line.split() for line in self.read_lines("events.txt"))}

    def posts(self):
        """The (context, state) pairs gh was asked to post, in order. Every
        post must be addressed to this repo's statuses for HEAD."""
        rows = [line.split("\t") for line in self.read_lines("posts.txt")]
        for endpoint, *_ in rows:
            self.assertEqual(endpoint, f"repos/owner/repo/statuses/{self.sha}")
        return [(context, state) for _, context, state, _ in rows]

    def last_post(self):
        """The (context, state, description) of the last post gh was asked to make."""
        self.posts()
        return tuple(self.read_lines("posts.txt")[-1].split("\t")[1:])

    def statuses(self):
        """statuses.txt as (context, state, description) rows."""
        with open(os.path.join(self.out, "statuses.txt")) as f:
            return [tuple(line.rstrip("\n").split("\t")) for line in f]

    def verdict(self):
        """The first line of smoke-verdict.txt."""
        with open(os.path.join(self.out, "smoke-verdict.txt")) as f:
            return f.readline().rstrip("\n")

    def assert_nothing_left(self):
        """No process of the last run is still alive (waits up to 2 s)."""
        deadline = time.monotonic() + 2
        while group_alive(self.pgids[-1]):
            if time.monotonic() > deadline:
                self.fail("processes from the run outlived it")
            time.sleep(0.05)

    def assert_timed_out(self, seconds):
        """The run posted pi/smoke error for a timeout at seconds + OVERHEAD,
        and the capture got TERM no sooner than that after it started."""
        context, state, desc = self.last_post()
        self.assertEqual((context, state), ("pi/smoke", "error"))
        self.assertIn(f"timed out after {seconds + OVERHEAD}s", desc)
        ev = self.events()
        self.assertGreaterEqual(ev["TERM"] - ev["start"], seconds + OVERHEAD - 0.5)

    def seed_old_verdict(self):
        """Leave an earlier run's passing report in build/ci/<sha>/."""
        os.makedirs(os.path.join(self.out, "pi"))
        for name in ("smoke-verdict.txt", "smoke.json", "deploy.txt", "pi/smoke.log", "pi/old-phase.log"):
            write(os.path.join(self.out, name), "PASS from an earlier run\n", 0o644)

    def test_passing_run_posts_success(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.posts(), [("qnx/build", "pending"), ("qnx/build", "success"),
                                        ("pi/smoke", "pending"), ("pi/smoke", "success")])
        self.assertEqual(self.read_lines("ssh-targets.txt"), ["u@h"])
        self.assertEqual(self.read_lines("deploy-args.txt"), ["1:u@h"])
        self.assertEqual(self.read_lines("capture-args.txt"), ["4:u@h|180|0|smoke"])
        self.assertEqual(self.statuses()[-1][:2], ("pi/smoke", "success"))
        self.assertTrue(self.verdict().startswith("PASS scans=18"), self.verdict())
        self.assertTrue(os.path.exists(os.path.join(self.out, "smoke.json")))

    def test_smoke_check_gets_the_jsonl(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_CAPTURE="nojsonl")
        self.assertEqual(rc, 1, out)
        self.assertEqual(self.verdict(), "FAIL no jsonl (smoke.jsonl)")

    def test_width_thresholds_reach_smoke_check(self):
        self.edit_line("scripts/ci-thresholds.env", "CI_MIN_WIDTHS=1", "CI_MIN_WIDTHS=17")
        self.commit_edits()
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180")
        self.assertEqual(rc, 1, out)
        self.assertEqual(self.verdict(), "FAIL widths=16, need >= 17")

    def test_width_fails_max_reaches_smoke_check(self):
        stop = ("[2026-11-20 19:35:10.000] [WARN] [wifi_scanner.c:529] "
                "Width requests stopped after 3 of 9 APs: request failed\n")
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_STOP=stop + STOP_OK)
        self.assertEqual(rc, 1, out)
        self.assertEqual(self.verdict(), "FAIL 1 width request stop(s) other than budget, max 0")
        self.edit_line("scripts/ci-thresholds.env", "CI_WIDTH_FAILS_MAX=0", "CI_WIDTH_FAILS_MAX=1")
        self.commit_edits()
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_STOP=stop + STOP_OK)
        self.assertEqual(rc, 0, out)

    def test_failing_verdict_posts_failure(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_CAPTURE="failing")
        self.assertEqual(rc, 1, out)
        context, state, desc = self.last_post()
        self.assertEqual((context, state), ("pi/smoke", "failure"))
        self.assertIn("no clean shutdown", desc)
        self.assertTrue(self.verdict().startswith("FAIL no clean shutdown"), self.verdict())

    def test_failed_capture_posts_error_without_judging_its_log(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_CAPTURE="fail")
        self.assertEqual(rc, 1, out)
        context, state, desc = self.last_post()
        self.assertEqual((context, state), ("pi/smoke", "error"))
        self.assertIn("Pi run failed (exit 4)", desc)
        self.assertFalse(os.path.exists(os.path.join(self.out, "smoke-verdict.txt")))

    def test_undeleted_jsonl_posts_the_verdict_then_fails(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_CAPTURE="rawleft")
        self.assertEqual(rc, 1, out)
        self.assertEqual(self.last_post()[:2], ("pi/smoke", "success"))
        self.assertIn("raw -j capture is still on the Pi", out)

    def test_undeleted_jsonl_blocks_a_release(self):
        self.tag_pushed("v0.2.0")
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", "--release", STUB_CAPTURE="rawleft",
                                 WSA_QNX_DEMO_EULA=self.eula)
        self.assertEqual(rc, 1, out)
        self.assertIn("--release: the raw -j capture is still on the Pi, not publishing", out)
        self.assertEqual(self.read_lines("releases.txt"), [])

    def test_capture_ending_by_itself_isnt_a_timeout(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "10", STUB_CAPTURE="early")
        self.assertEqual(rc, 1, out)
        self.assertEqual(self.last_post()[:2], ("pi/smoke", "error"))
        self.assertIn("Pi run failed (exit 130)", self.last_post()[2])

    def test_capture_finishing_after_the_deadline_isnt_a_timeout(self):
        # The marker is written, but the capture ends with its own status (4),
        # not from the signal: it's reported as a failed run.
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "10", STUB_CAPTURE="finishes")
        self.assertEqual(rc, 1, out)
        self.assertEqual(self.last_post()[:2], ("pi/smoke", "error"))
        self.assertIn("Pi run failed (exit 4)", self.last_post()[2])
        self.assertIn("TERM", self.events())
        self.assert_nothing_left()

    def test_hung_capture_gets_term_and_times_out(self):
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "10", STUB_CAPTURE="hang")
        self.assertEqual(rc, 1, out)
        self.assert_timed_out(10)
        self.assertNotIn("carried-on", self.events())   # exited from its trap
        self.assert_nothing_left()

    def test_capture_ignoring_term_is_killed_after_the_grace(self):
        rc, out, ended = self.run_ci("--pi", "u@h", "--seconds", "10", STUB_CAPTURE="stubborn")
        self.assertEqual(rc, 1, out)
        self.assert_timed_out(10)
        # TERM came first, and KILL (which ends the run) no sooner than GRACE after it.
        self.assertGreaterEqual(ended - self.events()["TERM"], GRACE - 0.2)
        self.assert_nothing_left()                       # its long-lived child too

    def test_rejected_final_post_isnt_reported_as_interrupted(self):
        rc, out, _ = self.run_ci("--no-pi", STUB_GH_REJECT="success")
        self.assertEqual(rc, 1, out)
        self.assertIn("1 status(es) not posted", out)
        self.assertEqual(self.posts(), [("qnx/build", "pending"), ("qnx/build", "success")])
        self.assertEqual(self.statuses()[-1][:2], ("qnx/build", "success"))
        self.assertTrue(self.statuses()[-1][2].endswith("(not posted)"))

    def test_unreachable_pi_is_an_error_not_a_failure(self):
        rc, out, _ = self.run_ci("--pi", "u@h", STUB_SSH_FAIL="1")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.last_post(), ("pi/smoke", "error", "Pi unreachable"))
        self.assertEqual(self.read_lines("deploy-args.txt"), [])

    def test_unpushed_commit_is_refused_except_in_a_dry_run(self):
        self.git("update-ref", "-d", "refs/remotes/origin/main")
        rc, out, _ = self.run_ci("--no-pi")
        self.assertEqual(rc, 1)
        self.assertIn("push this commit first", out)
        self.assertEqual(self.posts(), [])
        rc, out, _ = self.run_ci("--dry-run", "--no-pi")
        self.assertEqual(rc, 0, out)
        self.assertIn("warning (dry run): push this commit first", out)

    def test_build_only_rerun_clears_the_previous_verdict(self):
        self.seed_old_verdict()
        rc, out, _ = self.run_ci("--no-pi")
        self.assertEqual(rc, 0, out)
        for name in ("smoke-verdict.txt", "smoke.json", "deploy.txt", "pi"):
            self.assertFalse(os.path.exists(os.path.join(self.out, name)), name)

    def test_failed_pi_rerun_clears_the_previous_verdict(self):
        self.seed_old_verdict()
        rc, out, _ = self.run_ci("--pi", "u@h", "--seconds", "180", STUB_CAPTURE="early")
        self.assertEqual(rc, 1, out)
        for name in ("smoke-verdict.txt", "smoke.json", "pi/smoke.log", "pi/old-phase.log"):
            self.assertFalse(os.path.exists(os.path.join(self.out, name)), name)

    def test_dry_run_posts_nothing(self):
        rc, out, _ = self.run_ci("--dry-run", "--pi", "u@h", "--seconds", "180")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.posts(), [])
        self.assertIn("[dry run, not posted] pi/smoke: success", out)

    def test_release_of_a_tag_other_than_the_built_version_is_refused(self):
        self.git("tag", "v9.9.9")
        rc, out, _ = self.run_ci("--dry-run", "--no-pi", "--release", WSA_QNX_DEMO_EULA=self.eula)
        self.assertEqual(rc, 1, out)
        self.assertIn("tag v9.9.9 but the build is version 0.2.0", out)
        self.assertFalse(os.path.exists(os.path.join(self.out, "wifi_spectrum_analyzer-v9.9.9-qnx800-aarch64le")))
        rc, out, _ = self.run_ci("--dry-run", "--no-pi", "--release", WSA_QNX_DEMO_EULA=self.eula,
                                 STUB_VERSION="9.9.9")
        self.assertEqual(rc, 0, out)
        self.assertTrue(os.path.exists(os.path.join(self.out, "wifi_spectrum_analyzer-v9.9.9-qnx800-aarch64le")))

    def test_release_that_exists_gets_the_notes_then_the_assets(self):
        self.tag_pushed("v0.2.0")
        rc, out, _ = self.run_ci("--no-pi", "--release", WSA_QNX_DEMO_EULA=self.eula, STUB_RELEASE_EXISTS="1")
        self.assertEqual(rc, 0, out)
        notes = os.path.join(self.out, "release-notes.md")
        asset = os.path.join(self.out, "wifi_spectrum_analyzer-v0.2.0-qnx800-aarch64le")
        eula = os.path.join(self.out, "QNX-DEMO-EULA.txt")
        self.assertEqual(self.read_lines("releases.txt"), [
            "release view v0.2.0",
            f"release edit v0.2.0 --notes-file {notes}",
            f"release upload v0.2.0 {asset} {eula} --clobber"])
        with open(notes) as f:
            self.assertTrue(f.read().startswith("\n- First\n"))

    def test_untracked_file_is_refused_only_among_build_inputs(self):
        write(os.path.join(self.repo, "notes.txt"), "scratch\n", 0o644)
        rc, out, _ = self.run_ci("--no-pi")
        self.assertEqual(rc, 0, out)
        os.remove(os.path.join(self.logs, "posts.txt"))
        with open(os.path.join(self.repo, ".git", "info", "exclude"), "a") as f:
            f.write("x.h\n")                                  # ignored still counts
        for rel in ("CMakeLists.txt", "PreLoad.cmake", "cmake/x.cmake", "src/x.h",
                    "include/sub/x.h", "docker/x"):
            with self.subTest(rel):
                path = os.path.join(self.repo, rel)
                os.makedirs(os.path.dirname(path), exist_ok=True)
                write(path, "", 0o644)
                rc, out, _ = self.run_ci("--no-pi")
                os.remove(path)
                self.assertEqual(rc, 1)
                self.assertIn(f"untracked build input {rel}:", out)
                self.assertEqual(self.posts(), [])

    def test_seconds_with_a_leading_zero_is_refused(self):
        rc, out, _ = self.run_ci("--no-pi", "--seconds", "018")
        self.assertEqual(rc, 1)
        self.assertIn("without a leading zero", out)
        self.assertEqual(self.posts(), [])


if __name__ == "__main__":
    unittest.main()
