# Design notes

Why the analyzer, its tests and its CI are built the way they are. The [README](../README.md) says
what they do and how to run them, the [CHANGELOG](../CHANGELOG.md) what changed in each release,
[SCORING.md](SCORING.md) how a channel is scored and [picked](SCORING.md#6-the-pick), and why,
[QNX-TARGET.md](QNX-TARGET.md) what the QNX image they run on does, and [PLATFORM.md](PLATFORM.md)
the hardware, QNX and Wi-Fi background the code relies on.

## Runtime

- **Fixed-rate schedule.** Scans start on absolute `CLOCK_MONOTONIC` deadlines, and a cycle that runs
  late skips the missed slots and logs an overrun instead of bursting to catch up. v0.2.0 slept 5 s
  after each scan, so its period was scan time plus sleep: on the Pi it drifted 3.3 s over 59 cycles
  idle and 10.2 s under load.
- **Event-driven scan completion.** The scanner waits in `poll()` on the monitor socket for
  `CTRL-EVENT-SCAN-RESULTS`. Polling at 100 ms hid the firmware's scan time behind its quantization.
- **High-resolution wake is opt-in (`-T`).** The system tick is 1 ms and can't be changed at run
  time, so `clock_nanosleep` wakes up to about 1 ms late. `TimerTimeout` with a tolerance wakes within
  about 24 µs but needs root's high-resolution-timer ability. Whether it should be the default is #14.
- **Asynchronous logger.** The synchronous logger stalled the scanner 6-12 ms on SD-card writes even
  when the wake itself was under 10 µs late. Log calls now copy into a bounded ring under a
  priority-inheriting mutex, and a writer thread does the I/O. When the ring is full, lines are
  dropped and counted, because a real-time thread must never wait on storage. JSON events (`-j`)
  share the ring and writer, so a stalled reader of stdout can't block one either.
- **Regulatory domain in two places.** The app filters channels with its own tables (`-c`), but the
  radio's domain comes only from wpa_supplicant's `country=`. The app can't fix the radio, so it
  reads `GET country` at startup and warns when the two differ.
- **Two connections to wpa_supplicant.** Requests go on one, and events arrive on the other, which is
  attached as a monitor. Before each `SCAN` the scanner drains stale events, so an earlier scan's
  completion can't end the wait. A request that timed out gets a fresh connection, because its late
  reply would be read as the next answer, and a broken monitor is re-attached
  ([libwpactrl's behaviour](PLATFORM.md#wpa_supplicant-and-libwpactrl)).
- **AP widths and load.** The scanner asks for each AP's elements after `SCAN_RESULTS`
  (`BSS <bssid> MASK=0x402`), at most once per AP and cycle. Requests start only within
  `WIDTH_QUERY_BUDGET_MS` (1 s) of the first, and the first failure or refusal, or a failed link
  query, ends them for the cycle, because a stalled wpa_supplicant costs a 10 s timeout per request.
  The cycle still publishes. An AP whose width the cycle didn't read takes the last width and
  centre read for its BSSID and frequency (`width_cache.h`), so a channel's score doesn't jump when
  the requests stop early. A reading serves at most `WIDTH_CACHE_SCANS` (6) later scans with
  results. The load is never cached. What the keys and their nulls mean is in
  [JSON-OUTPUT.md](JSON-OUTPUT.md).
- **No allocation in the scan loop.** The scanner and analyzer contexts are allocated once. The loop
  uses fixed buffers, parses replies in place and logs into a static ring, because `malloc()` can
  block. The exception is recovery: `wpa_ctrl_open()` allocates its handle when the scanner opens a
  new connection after a timeout or a broken monitor.

## Threads

- **Four threads, by priority.** The scanner (`SCHED_FIFO` 15) runs the schedule and talks to
  wpa_supplicant. The logger's writer (RR 11) does all output. The analyzer (RR 10) scores each
  scan. `main()` only starts them and waits for a signal. The image starts wpa_supplicant at 10r,
  where CPU load slows its replies. At 14r they match idle. Making that chain permanent is #4.
- **Explicit scheduling.** The scanner and analyzer get their own policy and priority, through
  `PTHREAD_EXPLICIT_SCHED` ([why](PLATFORM.md#qnx-scheduling)), and a 64 KB stack. Their priorities
  are below the unprivileged cap, so they don't need the ability `main()` requests. The logger's
  writer uses its own policy and priority with the default stack, and falls back to default
  attributes when it can't get its priority, so logging still works without real-time privileges.
- **Startup order.** `main()` blocks SIGINT and SIGTERM before creating any thread, so every thread
  inherits the mask, then starts the logger, so every later step can log. The scanner logs
  wpa_supplicant's `STATUS` when it connects, so a down interface shows at startup, and a failure at
  any step undoes the steps before it.
- **Signals.** `main()` collects SIGINT and SIGTERM with `sigwait()`, so there's no signal handler
  and none of its restrictions. Both are reset to their default action after blocking, because a
  shell starts a background job with SIGINT ignored, and QNX's `sigwait()` never returns an ignored
  signal. With `-j`, SIGPIPE is ignored, so a closed reader fails a write instead of killing a root
  process mid-cycle, and the error handler stops the analyzer by sending itself SIGTERM.
- **Handing a scan over.** The scanner parses into a staging buffer without the lock, copies the
  result into the shared `scan_buffer_t` under a `PTHREAD_PRIO_INHERIT` mutex, and signals a
  condition variable. That keeps the critical section, and any priority boost, short. The analyzer
  copies the buffer under the lock and works on its copy. A new timestamp marks a new scan, so a scan
  with no APs still counts, and a failed cycle publishes its reason instead of results. If the
  analyzer misses a publish, it still reports every skipped slot, from the running overrun total.
- **Stopping.** `main()` cancels and joins the scanner, then the analyzer, then shuts the modules down
  in reverse order and the logger last, so it writes every queued line, the final `shutdown` event
  included unless that's lost ([JSON-OUTPUT.md](JSON-OUTPUT.md#guarantees)). Apart from waits for the
  buffer and log mutexes, the threads block only at cancellation points: `poll()`, the schedule's
  sleep, the requests' `select()` and `pthread_cond_wait()`. The log mutex wait is short, except in
  the logger's synchronous fallback, where it covers another thread's stderr write. Replacing the
  control connection holds cancellation off, so a cancel can't leave a half-closed handle for shutdown
  to close again. Re-attaching the monitor doesn't, so a cancel there still can. The analyzer,
  cancelled in `pthread_cond_wait()`, holds the buffer mutex again, so a cleanup handler releases it
  before `main()` destroys it.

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
- **`pi/smoke` isn't required to merge** ([README](../README.md#qnx-build-and-pi-smoke-run-ci-localsh)),
  so a merge doesn't wait for the Pi to be plugged in. A run that couldn't be judged posts `error`
  instead of `failure`, so an unreachable Pi doesn't look like a broken app.
- **Only a fresh capture is judged.** Each Pi run gets its own directory (`WSA_RUN_ID`), the previous
  local capture is removed first, and the remote exit status is kept in an rc file, so a stale or
  partial log can't pass.
- **Smoke criteria live in `smoke-check.py`**, with tests: enough completed scans for the period the
  app logged (`floor(N * 1000 / P) - 2`), wake latency from logged samples rather than a proxy, a
  clean shutdown banner, at least one AP, a whole `-j` capture, enough `ap` events with a width, and
  no width request stopped for a reason other than the budget. Budget stops are exempt: in a crowded
  place they are the cap working. The limits are in `ci-thresholds.env`.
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

## Deferred

- Frequency, channel and band from the same tables (#19). It changes on-target behaviour, so it needs a
  timing run compared against the v1.0.0 baseline (#8).
- The fake libwpactrl's event queue (#18).
