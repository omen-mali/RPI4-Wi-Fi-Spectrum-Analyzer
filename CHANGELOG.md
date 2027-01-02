# Changelog

All notable changes to this project are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow
[Semantic Versioning](https://semver.org/) as the README's
[Versioning](README.md#versioning) applies it (before 1.0.0, a minor bump could break things).
Each release's tag `vX.Y.Z` equals `project(VERSION)` in `CMakeLists.txt`.

## [Unreleased]

## [3.0.0] - 2027-01-01

### Added
- An AP on 5845, 5865 or 5885 MHz has `ch` 169, 173 or 177, where it had 0. No country allows
  these channels, so they are never recommended.
- `-j` `start` and `channel` events carry the parts of each score, and `analysis` the width and
  the radar channel of the 5 GHz recommendation, so a reader can rebuild both
  (`docs/JSON-OUTPUT.md`). `docs/jsonl.schema-1.json` keeps schema 1 for 2.x captures.
- `scripts/rescore.sh` re-scores a `-j` capture's cycles with the analyzer's scoring and prints
  them beside the capture's own scores, so a 2.x capture shows model 1 beside model 2.

### Changed
- **Breaking:** A channel's score counts each radio that reaches it by its signal there and by
  whether the radio is on the channel, covers it with a wider width or only overlaps it. Scores
  and recommended channels change, and no score is below 0. A score has no penalty: rules decide
  instead. 2.4 GHz channels other than 1, 6 and 11 aren't recommended. The 5 GHz recommendation
  is rated at the connected router's width (80 MHz when its width isn't seen, and narrower when no
  channel can host it): a channel is as good as the worst channel of its block. A DFS (radar)
  channel is recommended only when the router is on one or no other channel is left, and the best
  radar channel is reported beside it. `best_5_score` is now that block score (the channel's new
  `wide_score`), not the channel's own `score`. `-j` is schema 2.
- The AP width requests are sent in every run, not only with `-j` or `-J` (and go on after `-J`'s
  output fails), so a plain run spends that time too, up to about 1 s per cycle. When a cycle reads
  no width for an AP, its last width and centre from at most 6 scans before are used, so a score
  doesn't jump when the requests stop early. In `-j` such values fill `ap`'s `width` and `center`,
  and no key marks them.

## [2.1.1] - 2026-12-18

### Fixed
- An AP on a frequency that isn't a channel centre (say 2413 MHz) no longer lowers the scores of
  nearby 2.4 GHz channels, and its `ap` line has `ch` 0.

## [2.1.0] - 2026-12-18

### Added
- `docs/jsonl.schema.json` describes the `-j` events as JSON Schema.
- `measure-timing.sh` has a `json` profile: `json-idle` and `json-load`, both with `-j`.
- `ap` events end with `width`, `center`, `stations` and `utilization`, read from each AP's
  elements (`docs/JSON-OUTPUT.md`). Captures from older releases lack them.
- `smoke-check.py --min-widths K --width-fails-max M` (both need `--jsonl`) fails a run with fewer than
  K `ap` events with a width over the run, or more than M width request stops for a reason other than
  the time budget. `ci-local.sh` passes the limits in `scripts/ci-thresholds.env`.

### Changed
- The Pi smoke run uses `-j`, and `smoke-check.py --jsonl` fails it on a broken capture. The Pi's
  run folder is private, and its `*.jsonl` are deleted after a successful fetch.

## [2.0.0] - 2026-12-13

### Added
- `-j` writes JSON events to stdout for UIs and scripts (`docs/JSON-OUTPUT.md`), including a
  `scan_failed` event with the reason when a cycle gets no results. `-J` does the same, but if that
  output fails it warns and keeps scanning without it.
- `scripts/anonymize.py jsonl` anonymizes `-j` captures. Every mode now keeps which addresses
  share a 16-address block, so anonymized captures still show which networks share a router.

### Changed
- **Breaking:** The AP the Pi is connected to, and networks that appear to share its router (a guest
  network, the router's other band), are left out of each channel's AP count and score, so the same
  scan can recommend a different channel. No setup changes are needed.

### Fixed
- `slay -s SIGINT` stops an analyzer that a shell script started in the background, where SIGINT
  starts out ignored.
- A failed monitor re-attach no longer crashes the next scan cycle.
- A refused `SCAN_RESULTS` request counts as a failed scan, not as a scan that found no APs.
- After a request times out, its late reply is no longer read as the answer to the next request.

## [1.0.1] - 2026-12-06

### Fixed
- The QNX build is warning-free: the `LOG_*` macros no longer rely on GNU `##__VA_ARGS__`,
  and an unused DFS channel table is removed (#9).

## [1.0.0] - 2026-12-06

Adds host tests, hosted CI and a local QNX build and Pi smoke run, and makes the scanner fixed-rate
with an asynchronous logger. Breaking for 0.2.0 users:

- Scans start every `-p` milliseconds (default 10 s, SCAN to SCAN) instead of 5 s after the previous
  scan ended.
- The logger drops lines rather than block when its ring is full.
- `deploy.sh` and `measure-timing.sh` have no built-in Pi. Give it on the command line or as `WSA_PI`
  in `local.env`.

### Added
- The project is licensed under the Apache License 2.0 (`LICENSE`, `NOTICE`). The README's License
  section covers the QNX software it's built with and the terms for prebuilt release binaries.
- Host unit tests under CTest: the portable core (`wsa_core`, every source except `main.c`) builds
  for Linux and runs against a link-time fake of libwpactrl that replays recorded scan replies and
  events. `scripts/host-test.sh` runs them natively on Linux, or in the build container on macOS.
- Tests for the regulatory tables, scan parsing (including a reply cut at wpa_supplicant's 4096-byte
  cap), the channel analyzer, the fixed-rate schedule, the scanner's cycle (timeouts, `FAIL-BUSY`,
  monitor re-attach) and the logger (format, order, overflow accounting, shutdown flush, level filter).
- Hosted CI on GitHub Actions: gcc and clang builds, ASan+UBSan and TSan, cppcheck, clang-tidy,
  shellcheck, the Python tests and a tag/version check, summarized by one required `host` check.
  CodeQL and Dependabot run too.
- `scripts/ci-local.sh`: builds the QNX binary and runs a smoke test on the Pi, posting `qnx/build`
  and `pi/smoke` commit statuses. `--release` attaches the binary and the QNX demonstration EULA
  to a tagged GitHub Release, and `--dry-run` does it all without posting or publishing.
- `scripts/smoke-check.py` (smoke-run verdict), `scripts/anonymize.py` (anonymizes captures for
  fixtures) and `analyze-timing.py --json`.
- `local.env` (git-ignored, template `local.env.example`) for setup-specific settings: the Pi, the
  regulatory country and the SDP location.
- On-target timing capture (`scripts/measure-timing.sh`, which runs `measure-remote.sh` on the Pi)
  and log-based timing analysis (`scripts/analyze-timing.py`) (9011a8b).

### Changed
- Scanner: scans run on a fixed-rate schedule (absolute wake times, skipped slots counted on
  overrun), scan completion is event-driven, and the wake timer can be high-resolution (f7d2956).
- Logger: an asynchronous ring buffer with a dedicated writer thread. When the ring is full, new
  lines are dropped and counted rather than making the real-time threads wait (62137dc).
- Scan parsing, the schedule maths and one analysis pass are separate, testable units
  (`scan_parse.c`, `schedule.c`, `channel_analyzer_analyze()`).
- `deploy.sh` and `measure-timing.sh` take the Pi from the command line or `WSA_PI` instead of a
  built-in host, and the timing runs pass the country from `WSA_COUNTRY`.

### Fixed
- An AP on a frequency outside the channel tables (for example 4.9 GHz) no longer adds overlap
  penalties to channels 1-4, which could change the recommended 2.4 GHz channel.

## [0.2.0] - 2026-11-20

Brings the code in line with the QNX 8.0.5 Quick Start image for the RPi4 (io-sock and the
`qwdi_dhd_sdio-2_11-rpi4` Wi-Fi driver), and fixes the bugs found bringing it up on hardware (debc381).

### Added
- Regulatory-domain filtering (`regdomain.c`): only channels legal in the selected country are
  scored and recommended. Built-in tables for CA (the default), US and 00 (world), selected via
  `-c <CC>`.
- At startup, the app reads wpa_supplicant's country and warns if it's unset or differs.
- A warning when a `SCAN_RESULTS` reply nears wpa_supplicant's 4096-byte cap, past which the AP list
  is cut off.
- `scripts/qnx-build.sh` and `docker/Containerfile`: a linux/amd64 SDP build environment for Apple
  `container` or Docker. `scripts/deploy.sh`: copies the binary, `libwpactrl-2.11.so.1` and a
  launcher to the Pi.

### Changed
- The default interface is `bcm0`, io-sock's name for the radio (`wlan0` doesn't exist there), overridden with `-i`.
- Builds against the SDP's `<wpa_ctrl-2.11.h>` and libwpactrl-2.11, found explicitly by CMake, with
  a static archive preferred.
- `project(VERSION)` is the single version source, used by the startup log line and `-h`.
- Clearer `wpa_ctrl_open()` errors, with hints for a missing socket or missing root.
- The README is rewritten for the Quick Start image.

### Fixed
- The analyzer thread waits for a new scan instead of re-analyzing the same one in a busy loop.
- Scan results are parsed in place, with no allocation per scan (the old parser leaked) and with
  empty fields kept, so hidden SSIDs no longer crash the parse. They're parsed into a staging buffer
  and copied in under the lock, which keeps the critical section short.

### Removed
- The vendored `include/wpa_ctrl.h` (hostap 2017), which shadowed the SDP's header.

[Unreleased]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v3.0.0...HEAD
[3.0.0]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v2.1.1...v3.0.0
[2.1.1]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v2.1.0...v2.1.1
[2.1.0]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v2.0.0...v2.1.0
[2.0.0]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v1.0.1...v2.0.0
[1.0.1]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v1.0.0...v1.0.1
[1.0.0]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/compare/v0.2.0...v1.0.0
[0.2.0]: https://github.com/omen-mali/RPI4-Wi-Fi-Spectrum-Analyzer/releases/tag/v0.2.0
