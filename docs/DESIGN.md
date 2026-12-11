# Design notes

Why the analyzer, its tests and its CI are built the way they are. What they do and how to run them
is in the [README](../README.md), what changed in each release is in the [CHANGELOG](../CHANGELOG.md),
facts about the QNX image they run on are in [QNX-TARGET.md](QNX-TARGET.md).

## Runtime

- **Fixed-rate schedule.** Scans start on absolute `CLOCK_MONOTONIC` deadlines, and a cycle that runs
  late skips the missed slots and logs an overrun instead of bursting to catch up. v0.2.0 slept 5 s
  after each scan, so its period was scan time plus sleep: on the Pi it drifted 3.3 s over 59 cycles
  idle and 10.2 s under load.
- **Event-driven scan completion.** The scanner waits in `poll()` on the monitor socket for
  `CTRL-EVENT-SCAN-RESULTS`. Polling at 100 ms hid the firmware's scan time behind its quantization.
- **High-resolution wake is opt-in (`-T`).** The system tick is 1 ms and can't be changed at run
  time, so `clock_nanosleep` wakes up to about 1 ms late. `TimerTimeout` with a tolerance wakes within
  about 20 µs but needs root's high-resolution-timer ability. Whether it should be the default is
  #14.
- **Asynchronous logger.** The synchronous logger stalled the scanner 6-12 ms on SD-card writes even
  when the wake itself was under 10 µs late. Log calls now copy into a bounded ring under a
  priority-inheriting mutex, and a writer thread does the I/O. When the ring is full, lines are
  dropped and counted, because a real-time thread must never wait on storage. JSON events (`-j`)
  share the ring and writer, so a stalled reader of stdout can't block one either.
- **Priorities.** Scanner `SCHED_FIFO` 15, logger writer RR 11, analyzer RR 10. The image starts
  wpa_supplicant at 10r, where CPU load slows its replies; at 14r they match idle. Making that
  chain permanent is #4.
- **Shared data under `PTHREAD_PRIO_INHERIT` mutexes.** Scan results are parsed in place into a
  staging buffer and copied in under the lock, which keeps the critical section short and the scan
  path free of allocation.
- **Regulatory domain in two places.** The app filters channels with its own tables (`-c`), but the
  radio's domain comes only from wpa_supplicant's `country=`. The app can't fix the radio, so it
  reads `GET country` at startup and warns when the two differ.

## Testing

- **One portable core.** Everything except `main.c` builds as `wsa_core` for Linux, and QNX-only calls
  sit behind `#ifdef __QNX__` with POSIX fallbacks. That seam needed no platform layer.
  `test_main` runs `main.c` whole, in child processes.
- **Pure functions instead of a fake clock.** The slot maths is `schedule_advance()`, which tests call
  with chosen timestamps, so the target code has no test hooks.
- **libwpactrl is faked at link time.** `tests/fakes/fake_wpa_ctrl.c` replays recorded replies and
  events from fixtures, because hosts have neither wpa_supplicant nor the radio. Its two-queue event
  design is fragile at shutdown: #18.
- **Fixtures are anonymized** (`scripts/anonymize.py`), because the repo is public and a real BSSID
  can be geolocated.
- **Where each sanitizer runs.** macOS has no `clock_nanosleep`, so `host-test.sh` runs the host build
  in the Linux container there. ThreadSanitizer aborts under Rosetta, so TSan runs only in hosted CI,
  which first narrows `vm.mmap_rnd_bits` to 28 for clang 18. ASan builds pass
  `-fno-sanitize-recover=undefined`, so a UBSan finding fails the test.
- **Tests print to stdout**, because the logger tests take over stderr and would hide failures. The
  logger order test allows drops, since a burst can fill the ring by design.

## CI and releases

- **Hosted CI plus one local command.** The QNX SDP is licensed and x86-64 only, and the Pi sits on a
  home network, so neither fits a hosted runner. A self-hosted runner on the Mac would only run while
  it's awake and would need fork gating on a public repo. `scripts/ci-local.sh` builds and runs the
  smoke test when started and posts the results as commit statuses. It's written so a runner on a
  dedicated machine could call it unchanged later.
- **What blocks a merge.** `main` requires `host` and `qnx/build`. `pi/smoke` is reported but not
  required, so a merge doesn't wait for the Pi to be plugged in.
- **`failure` versus `error`.** `failure` means the app misbehaved. `error` means the run couldn't be
  judged: the Pi was unreachable, the run timed out, or the capture came back incomplete.
- **Only a fresh capture is judged.** Each Pi run gets its own directory (`WSA_RUN_ID`), the previous
  local capture is removed first, and the remote exit status is kept in an rc file, so a stale or
  partial log can't pass.
- **Smoke criteria live in `smoke-check.py`**, with tests: enough completed scans for the period the
  app logged (`floor(N * 1000 / P) - 2`), wake latency from logged samples rather than a proxy, a
  clean shutdown banner and at least one AP. The limits are in `ci-thresholds.env`.
- **The Pi run has a watchdog.** macOS has no `timeout(1)`, and a hung SSH session would otherwise
  block with no status. The limit is `--seconds` plus `CI_PI_OVERHEAD` (240 s for upload, sudo,
  startup and fetch). `measure-timing.sh` restores wpa_supplicant's priority from an EXIT trap, so a
  watchdog stop or Ctrl-C still puts it back.
- **Statuses describe HEAD exactly.** `ci-local.sh` refuses uncommitted changes, and untracked files
  under the build inputs, ignored or not, because a stray header on the include path would be built
  without being in the commit.
- **Nothing setup-specific is committed.** The Pi, the country, the interface and the SDP paths come
  from a git-ignored `local.env` or the file `WSA_LOCAL_ENV` names. Values that reach the Pi are
  validated and passed to the app as separate arguments, never through a shell string run as root.
- **clang-tidy blocks on every enabled check.** Two analyzer checks are off: Annex K buffer functions
  (neither glibc nor QNX has them) and a `va_list` false positive after `va_start`.
- **Releases.** The tag must equal `project(VERSION)`, checked by the hosted `version` job and again by
  `--release` against the build it publishes. Only a binary that passed `pi/smoke` is published. The
  QNX non-commercial licence allows handing out binaries only as demonstrations under its EULA, so
  each release carries the EULA and a notice beside the changelog notes.

## Deferred

- Frequency, channel and band from the same tables (#19). It changes on-target behaviour, so it needs a
  timing run compared against the v1.0.0 baseline (#8).
- The fake libwpactrl's event queue (#18).
