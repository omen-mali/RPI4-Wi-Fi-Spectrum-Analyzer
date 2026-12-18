"""Tests for the timing scripts' argument handling.

measure-remote.sh runs on the Pi as root's launcher: its tests run the real
script under sh with a stub sudo that records every command it's given
instead of running it, so they check the app's exact arguments. The host
side, wsa_app_settings() in local-env.sh, measure-timing.sh and deploy.sh,
runs with stub ssh and scp that record every call and play the Pi only for
the run the capture command named, so a refused value can be shown to stop
before anything reaches the Pi, and a fetch of any other run fails.

Every run uses an empty settings file (WSA_LOCAL_ENV), so a developer's own
local.env can't change what the tests see.
"""

import os
import re
import shutil
import subprocess
import tempfile
import unittest

from test_ci_local import clean_env, write

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCRIPTS = os.path.join(ROOT, "scripts")
FIXTURE = os.path.join(ROOT, "tests", "fixtures", "timing", "smoke.txt")
RESTORE = "sudo -n slay -Q -f -P 10r wpa_supplicant-2.11"
SHELLS = {"sh", "bash", "ksh", "/bin/sh", "/bin/bash", "/bin/ksh"}

# sudo records every call (one argument per line after a "--" line, written
# in one go so concurrent calls can't interleave).
SUDO = """#!/bin/sh
rec="--"
for a in "$@"; do rec="$rec
$a"; done
printf '%s\\n' "$rec" >>"$STUB_LOG/sudo.txt"
case "$2" in
  */wifi-analyzer)
    [ -z "$STUB_APP_OUT" ] || echo "$STUB_APP_OUT"
    echo app-log >&2 ;;
esac
"""
# sleep: instant, and failing for the sudo keep-alive's "while sleep 60", so
# that loop ends at once instead of holding the test's output pipe.
SLEEP = """#!/bin/sh
[ "$1" = 60 ] && exit 1
exit 0
"""
NOOP = "#!/bin/sh\nexit 0\n"
# ssh records every call. It plays the Pi only for the run the capture
# command named (WSA_RUN_ID=<id>): "cat ~/measure/<id>.rc" prints
# STUB_REMOTE_RC (or fails with STUB_RC_READ_FAIL), and "cd ~/'measure/<id>'
# && tar cf - ." sends STUB_PI_RUN (then fails with STUB_TAR_FAIL). A status
# read or fetch for anything else fails.
SSH = """#!/bin/sh
printf '%s\\n' "$*" >>"$STUB_LOG/ssh.txt"
case "$*" in
  *measure-remote.sh*)
    printf '%s' "$*" | sed -n 's/.*WSA_RUN_ID=\\([^ ]*\\) .*/\\1/p' >"$STUB_LOG/run-id" ;;
  *"tar cf -"*)
    id=$(cat "$STUB_LOG/run-id" 2>/dev/null)
    case "$*" in *"cd ~/'measure/$id' && tar cf - ."*) ;; *) exit 1 ;; esac
    tar cf - -C "$STUB_PI_RUN" .
    [ -z "$STUB_TAR_FAIL" ] || exit "$STUB_TAR_FAIL" ;;
  *"rm -f"*) [ -z "$STUB_RM_FAIL" ] ;;
  *".rc"*)
    id=$(cat "$STUB_LOG/run-id" 2>/dev/null)
    case "$*" in *"cat ~/measure/$id.rc"*) ;; *) exit 1 ;; esac
    [ -z "$STUB_RC_READ_FAIL" ] || exit 255
    echo "${STUB_REMOTE_RC-0}" ;;
esac
"""
SCP = """#!/bin/sh
printf '%s\\n' "$*" >>"$STUB_LOG/scp.txt"
"""


class ScriptTest(unittest.TestCase):
    """A temp HOME, stub directory, log directory and empty settings file."""

    def setUp(self):
        self.dir = os.path.realpath(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.home = os.path.join(self.dir, "home")
        self.stubs = os.path.join(self.dir, "stubs")
        self.logs = os.path.join(self.dir, "logs")
        for d in (self.home, self.stubs, self.logs):
            os.makedirs(d)
        self.settings_file = os.path.join(self.dir, "local.env")
        write(self.settings_file, "", 0o644)

    def stub(self, name, text):
        """Put an executable stub called name first on PATH."""
        write(os.path.join(self.stubs, name), text)

    def run_script(self, argv, **env_extra):
        """Run argv with the stubs first on PATH, HOME in the temp dir and the
        empty settings file, and return (exit code, combined output)."""
        env = clean_env()
        env.update({"PATH": self.stubs + os.pathsep + env["PATH"], "HOME": self.home,
                    "STUB_LOG": self.logs, "WSA_LOCAL_ENV": self.settings_file})
        env.update(env_extra)
        p = subprocess.run(argv, cwd=ROOT, env=env, stdin=subprocess.DEVNULL,
                           capture_output=True, text=True, timeout=60)
        return p.returncode, p.stdout + p.stderr

    def read_lines(self, name):
        """The lines of a stub log, or [] if the stub never wrote it."""
        path = os.path.join(self.logs, name)
        if not os.path.exists(path):
            return []
        with open(path) as f:
            return f.read().splitlines()


class MeasureRemoteTest(ScriptTest):
    def setUp(self):
        super().setUp()
        self.stub("sudo", SUDO)
        self.stub("sleep", SLEEP)
        for name in ("pidin", "slay"):
            self.stub(name, NOOP)
        self.app = os.path.join(self.home, "bin", "wifi-analyzer")
        os.makedirs(os.path.dirname(self.app))
        write(self.app, NOOP)
        self.run_dir = os.path.join(self.home, "measure", "test")

    def sudo_calls(self):
        """Every command sudo was given, as argument lists."""
        calls = []
        for line in self.read_lines("sudo.txt"):
            if line == "--":
                calls.append([])
            else:
                calls[-1].append(line)
        return calls

    def app_launches(self, profile="smoke", ncpu="0", seconds="10", **env):
        """Run measure-remote.sh, and return the argument lists the app was given,
        one per phase. Every launch must be "sudo -n <app> ...", and no sudo
        call may run a shell."""
        rc, out = self.run_script(["sh", "-c", 'umask 022; exec sh "$@"', "_",
                                   os.path.join(SCRIPTS, "measure-remote.sh"), seconds, ncpu, profile],
                                  WSA_RUN_ID="test", **env)
        self.assertEqual(rc, 0, out)
        launches = []
        for call in self.sudo_calls():
            command = call[1:] if call[:1] == ["-n"] else call
            self.assertNotIn(command[0] if command else "", SHELLS, call)
            if self.app in call:
                self.assertEqual(call[:2], ["-n", self.app], call)
                launches.append(call[2:])
        return launches

    def test_defaults_give_the_interface_and_no_country(self):
        self.assertEqual(self.app_launches(), [["-i", "bcm0", "-j"]])

    def test_empty_country_adds_no_country_argument(self):
        self.assertEqual(self.app_launches(WSA_COUNTRY=""), [["-i", "bcm0", "-j"]])

    def test_values_reach_the_app_as_single_words(self):
        marker = os.path.join(self.dir, "ran")
        launches = self.app_launches(WSA_IFACE=f"x; touch {marker}", WSA_COUNTRY="U S *")
        self.assertEqual(launches, [["-i", f"x; touch {marker}", "-c", "U S *", "-j"]])
        self.assertFalse(os.path.exists(marker))

    def test_default_profile_runs_two_phases_without_extra_arguments(self):
        self.assertEqual(self.app_launches("default"), [["-i", "bcm0"]] * 2)

    def test_phase_arguments_follow_the_interface_and_country(self):
        launches = self.app_launches("followup", WSA_IFACE="wlan0", WSA_COUNTRY="CA")
        self.assertEqual(launches, [["-i", "wlan0", "-c", "CA", "-T", "1000"]] * 3)

    def test_followup_without_a_country(self):
        self.assertEqual(self.app_launches("followup"), [["-i", "bcm0", "-T", "1000"]] * 3)

    def test_smoke_profile_runs_with_j(self):
        self.assertEqual(self.app_launches("smoke"), [["-i", "bcm0", "-j"]])

    def test_json_profile_runs_two_j_phases(self):
        self.assertEqual(self.app_launches("json", WSA_COUNTRY="CA"), [["-i", "bcm0", "-c", "CA", "-j"]] * 2)
        phases = sorted(f for f in os.listdir(self.run_dir) if f.endswith(".log") and "pidin" not in f)
        self.assertEqual(phases, ["json-idle.log", "json-load.log"])

    def test_json_load_runs_under_load_and_json_idle_does_not(self):
        # A load worker is "sh -c 'while ...'": the stub records what the run folder holds when
        # one starts, and exits at once.
        self.stub("sh", """#!/bin/sh
case "$2" in
  *"while :"*)
    { echo start; ls "$HOME/measure/test"; } >>"$STUB_LOG/load.txt"
    : >"$STUB_LOG/load.done"
    exit 0 ;;
esac
exec /bin/sh "$@"
""")
        # The worker runs in the background, and the script gives it "sleep 2" to start. That
        # sleep waits here for the worker's record, or the phase's log could be created first.
        # 11 s phases keep the script's other sleeps (8 and 3) apart from it.
        self.stub("sleep", """#!/bin/sh
[ "$1" = 60 ] && exit 1
[ "$1" = 2 ] || exit 0
n=0
until [ -e "$STUB_LOG/load.done" ]; do
  [ $n -lt 200 ] || exit 0
  /bin/sleep 0.05
  n=$((n + 1))
done
echo synced >>"$STUB_LOG/sleep.txt"
""")
        self.app_launches("json", ncpu="1", seconds="11")
        self.assertEqual(self.read_lines("sleep.txt"), ["synced"])
        started = self.read_lines("load.txt")
        self.assertEqual(started.count("start"), 1, started)
        self.assertIn("json-idle.log", started)
        self.assertNotIn("json-load.log", started)

    def test_stdout_goes_to_the_jsonl_file(self):
        self.app_launches("smoke", STUB_APP_OUT="app-json")
        with open(os.path.join(self.run_dir, "smoke.jsonl")) as f:
            self.assertEqual(f.read(), "app-json\n")
        with open(os.path.join(self.run_dir, "smoke.log")) as f:
            self.assertEqual(f.read(), "app-log\n")

    def test_empty_jsonl_is_removed(self):
        self.app_launches("default")
        self.assertEqual(sorted(f for f in os.listdir(self.run_dir) if f.endswith(".jsonl")), [])
        self.assertTrue(os.path.exists(os.path.join(self.run_dir, "baseline.log")))

    def test_run_folder_is_private(self):
        self.app_launches("smoke", STUB_APP_OUT="app-json")
        self.assertEqual(os.stat(self.run_dir).st_mode & 0o777, 0o700)
        self.assertEqual(os.stat(os.path.join(self.run_dir, "smoke.jsonl")).st_mode & 0o077, 0)

    def test_existing_run_folder_and_jsonl_are_made_private(self):
        os.makedirs(self.run_dir, mode=0o755)
        os.chmod(self.run_dir, 0o755)
        stale = os.path.join(self.run_dir, "smoke.jsonl")
        write(stale, "old\n", 0o644)
        self.app_launches("smoke", STUB_APP_OUT="app-json")
        self.assertEqual(os.stat(self.run_dir).st_mode & 0o777, 0o700)
        self.assertEqual(os.stat(stale).st_mode & 0o077, 0)


class AppSettingsTest(ScriptTest):
    def settings(self, **env):
        """Run wsa_app_settings with env, and return (exit code, output). A
        non-zero return from the function itself shows as exit code 7."""
        script = '. scripts/local-env.sh; wsa_app_settings || exit 7; echo "$WSA_IFACE|$WSA_COUNTRY"'
        return self.run_script(["bash", "-c", 'REPO="$1"; ' + script, "_", ROOT], **env)

    def test_accepted_values(self):
        cases = (({}, "bcm0|"), ({"WSA_IFACE": "", "WSA_COUNTRY": ""}, "bcm0|"),
                 ({"WSA_IFACE": "wlan0.1", "WSA_COUNTRY": "ca"}, "wlan0.1|ca"),
                 ({"WSA_IFACE": "bcm_0-a", "WSA_COUNTRY": "00"}, "bcm_0-a|00"),
                 ({"WSA_IFACE": "a" * 15, "WSA_COUNTRY": "ZZ"}, "a" * 15 + "|ZZ"))
        for env, want in cases:
            rc, out = self.settings(**env)
            self.assertEqual((rc, out.strip()), (0, want), env)

    def test_refused_values(self):
        for env in ({"WSA_IFACE": "bcm0;id"}, {"WSA_IFACE": "a/b"}, {"WSA_IFACE": "a b"},
                    {"WSA_IFACE": "a" * 16}, {"WSA_COUNTRY": "C1"}, {"WSA_COUNTRY": "12"},
                    {"WSA_COUNTRY": "usa"}, {"WSA_COUNTRY": "U"}, {"WSA_COUNTRY": "U;"}):
            rc, out = self.settings(**env)
            self.assertEqual(rc, 2, env)
            self.assertIn("error:", out)


class HostScriptsTest(ScriptTest):
    def setUp(self):
        super().setUp()
        self.stub("ssh", SSH)
        self.stub("scp", SCP)
        self.pi_run = os.path.join(self.dir, "pi-run")
        os.makedirs(self.pi_run)
        shutil.copy(FIXTURE, os.path.join(self.pi_run, "smoke.log"))
        self.local = os.path.join(self.dir, "local")

    def measure(self, *args, **env):
        env.setdefault("STUB_PI_RUN", self.pi_run)
        env.setdefault("MEASURE_LOCAL_DIR", self.local)
        return self.run_script(["bash", os.path.join(SCRIPTS, "measure-timing.sh"), "u@h", *args], **env)

    def nothing_sent(self):
        """No ssh or scp call was made."""
        return self.read_lines("ssh.txt") + self.read_lines("scp.txt") == []

    def assert_restored(self):
        """The last ssh call put wpa_supplicant's priority back, on the Pi."""
        last = self.read_lines("ssh.txt")[-1]
        self.assertIn(RESTORE, last)
        self.assertIn(" u@h ", f" {last} ")

    def test_refused_values_never_reach_the_pi(self):
        cases = ((("08", "4", "smoke"), {}), (("1;x", "4", "smoke"), {}), (("60", "4x", "smoke"), {}),
                 (("60", "04", "smoke"), {}), (("60", "4", "bogus;x"), {}),
                 (("60", "4", "smoke"), {"WSA_IFACE": "a;b"}), (("60", "4", "smoke"), {"WSA_COUNTRY": "C1"}))
        for args, env in cases:
            rc, out = self.measure(*args, **env)
            self.assertEqual(rc, 2, (args, env, out))
            self.assertTrue(self.nothing_sent(), (args, env))

    def test_deploy_refuses_a_bad_value_before_copying(self):
        for env in ({"WSA_IFACE": "x;y"}, {"WSA_COUNTRY": "C1"}):
            rc, out = self.run_script(["bash", os.path.join(SCRIPTS, "deploy.sh"), "u@h"], **env)
            self.assertEqual(rc, 2, (env, out))
            self.assertTrue(self.nothing_sent(), env)

    def test_capture_command_upload_and_fetch(self):
        rc, out = self.measure("90", "2", "followup", WSA_IFACE="wlan0", WSA_COUNTRY="CA")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.read_lines("scp.txt")[-1].split()[-2:],
                         [os.path.join(SCRIPTS, "measure-remote.sh"), "u@h:bin/measure-remote.sh"])
        capture = [c for c in self.read_lines("ssh.txt") if "measure-remote.sh" in c]
        self.assertEqual(len(capture), 1, capture)
        self.assertRegex(capture[0], r"^-t .* u@h \(WSA_IFACE=wlan0 WSA_COUNTRY=CA "
                                     r"WSA_RUN_ID=[0-9]{8}-[0-9]{6}-[0-9]+ "
                                     r"sh ~/bin/measure-remote\.sh 90 2 followup; ")
        self.assertTrue(os.path.exists(os.path.join(self.local, "smoke.log")))
        with open(os.path.join(self.local, "summary.txt")) as f:
            summary = f.read()
        self.assertIn("cycle period", summary)
        self.assertIn("== " + os.path.join(self.local, "smoke.log"), summary)
        self.assert_restored()

    def remote_removals(self):
        """The ssh calls that delete the run's *.jsonl on the Pi."""
        return [c for c in self.read_lines("ssh.txt") if "rm -f" in c]

    def test_json_profile_is_sent_and_its_jsonl_deleted(self):
        rc, out = self.measure("60", "4", "json")
        self.assertEqual(rc, 0, out)
        self.assertIn("2 phases", out)
        capture = [c for c in self.read_lines("ssh.txt") if "measure-remote.sh" in c]
        self.assertRegex(capture[0], r"sh ~/bin/measure-remote\.sh 60 4 json; ")
        self.assertEqual(len(self.remote_removals()), 1)
        rc, out = self.measure("60", "4", "json", STUB_RM_FAIL="1")
        self.assertEqual(rc, 3, out)

    def test_remote_jsonl_removed_after_fetch(self):
        rc, out = self.measure("60", "4", "smoke")
        self.assertEqual(rc, 0, out)
        removals = self.remote_removals()
        run_id = self.read_lines("run-id")[0]
        self.assertEqual(removals, [f"-o ControlMaster=auto -o ControlPath={self.home}/.ssh/cm-%C "
                                    f"-o ControlPersist=30m u@h rm -f ~/'measure/{run_id}'/*.jsonl"])

    def test_remote_jsonl_kept_when_fetch_fails(self):
        rc, out = self.measure("60", "4", "smoke", STUB_TAR_FAIL="1")
        self.assertNotEqual(rc, 0, out)
        self.assertEqual(self.remote_removals(), [])
        self.assertIn("/*.jsonl is still on the Pi and holds every nearby network's name and address", out)

    def test_failed_capture_stays_status_1_even_if_the_delete_fails(self):
        rc, out = self.measure("60", "4", "smoke", STUB_REMOTE_RC="1", STUB_RM_FAIL="1")
        self.assertEqual(rc, 1, out)

    def test_profiles_without_j_neither_delete_nor_warn_about_jsonl(self):
        rc, out = self.measure("60", "4", "default", STUB_RM_FAIL="1")
        self.assertEqual(rc, 0, out)
        self.assertEqual(self.remote_removals(), [])
        rc, out = self.measure("60", "4", "followup", STUB_TAR_FAIL="1")
        self.assertNotEqual(rc, 0, out)
        self.assertNotIn("still on the Pi", out)

    def test_wpa_priority_is_restored_even_if_stderr_is_closed(self):
        rc, out = self.run_script(["bash", "-c", 'exec bash "$@" 2>&-', "_",
                                   os.path.join(SCRIPTS, "measure-timing.sh"), "u@h", "60", "4", "smoke"],
                                  STUB_PI_RUN=self.pi_run, MEASURE_LOCAL_DIR=self.local, STUB_TAR_FAIL="1")
        self.assertNotEqual(rc, 0, out)
        self.assert_restored()

    def test_failed_remote_delete_fails_after_the_summary(self):
        rc, out = self.measure("60", "4", "smoke", STUB_RM_FAIL="1")
        self.assertEqual(rc, 3, out)
        self.assertEqual(out.count("/*.jsonl is still on the Pi"), 1, out)
        self.assertTrue(os.path.exists(os.path.join(self.local, "summary.txt")))
        self.assert_restored()

    def test_failed_remote_delete_with_stderr_closed_still_gives_status_3(self):
        rc, out = self.run_script(["bash", "-c", 'exec bash "$@" 2>&-', "_",
                                   os.path.join(SCRIPTS, "measure-timing.sh"), "u@h", "60", "4", "smoke"],
                                  STUB_PI_RUN=self.pi_run, MEASURE_LOCAL_DIR=self.local, STUB_RM_FAIL="1")
        self.assertEqual(rc, 3, out)
        self.assertTrue(os.path.exists(os.path.join(self.local, "summary.txt")))

    def test_unknown_remote_status_deletes_but_keeps_the_warning(self):
        rc, out = self.measure("60", "4", "smoke", STUB_REMOTE_RC="")
        self.assertEqual(rc, 1, out)
        self.assertEqual(len(self.remote_removals()), 1)
        self.assertIn("/*.jsonl is still on the Pi", out)

    def test_failed_fetch_exits_1_whatever_the_status_and_deletes_nothing(self):
        for status in ("255", "3"):
            rc, out = self.measure("60", "4", "smoke", STUB_TAR_FAIL=status)
            self.assertEqual(rc, 1, (status, out))
            self.assertIn("fetching", out)
            self.assertEqual(self.remote_removals(), [])
            shutil.rmtree(self.local, True)
            os.remove(os.path.join(self.logs, "ssh.txt"))

    def test_failed_remote_capture_fails_after_fetching(self):
        rc, out = self.measure("60", "4", "smoke", STUB_REMOTE_RC="1")
        self.assertEqual(rc, 1, out)
        self.assertIn("remote capture exited with status 1", out)
        self.assertTrue(os.path.exists(os.path.join(self.local, "smoke.log")))
        self.assert_restored()

    def test_missing_remote_status_fails(self):
        for env in ({"STUB_REMOTE_RC": ""}, {"STUB_RC_READ_FAIL": "1"}):
            shutil.rmtree(self.local, True)
            rc, out = self.measure("60", "4", "smoke", **env)
            self.assertEqual(rc, 1, (env, out))
            self.assertIn("status unknown", out)
            self.assert_restored()

    def test_failed_transfer_fails_even_with_a_log(self):
        rc, out = self.measure("60", "4", "smoke", STUB_TAR_FAIL="1")
        self.assertNotEqual(rc, 0, out)
        self.assert_restored()

    def test_no_phase_logs_fails(self):
        os.remove(os.path.join(self.pi_run, "smoke.log"))
        rc, out = self.measure("60", "4", "smoke")
        self.assertEqual(rc, 1, out)
        self.assertIn("no phase logs came back", out)
        self.assert_restored()


if __name__ == "__main__":
    unittest.main()
