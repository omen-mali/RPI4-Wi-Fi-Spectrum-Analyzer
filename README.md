# Wi-Fi Spectrum Analyzer -- QNX RTOS on Raspberry Pi 4

A real-time Wi-Fi analyzer for the Raspberry Pi 4 running QNX Neutrino RTOS. It scans the 2.4 GHz and
5 GHz bands and recommends the channel in each with the least interference.

## Architecture

```
main.c                     Startup, signal handling, thread orchestration
  |
  +-- wifi_scanner.c       Polls wpa_supplicant for scan data (SCHED_FIFO thread)
  |     |
  |     +-- wpa_ctrl API   libwpactrl-2.11 (SCAN, SCAN_RESULTS, STATUS, SIGNAL_POLL, BSS)
  |
  +-- channel_analyzer.c   Scores channels, picks optimal (SCHED_RR thread)
  |     |
  |     +-- score_model.c  Radios -> each channel's load -> score
  |     |
  |     +-- regdomain.c    Country (-c, default CA) -> legal channels
  |
  +-- thread_manager.c     POSIX thread creation with RT scheduling attributes
  |
  +-- events.c             JSON event lines for -j
  |
  +-- logger.c             Asynchronous ring buffer for logs and events (writer thread)
  |
  +-- config.h             All constants, data structures, tunables
```

The scanner hands each scan to the analyzer through a shared `scan_buffer_t`, guarded by a
priority-inheriting mutex and a condition variable.

Why it's built this way (schedule, logger, priorities, tests and CI) is in [docs/DESIGN.md](docs/DESIGN.md).
How a channel is scored and picked is in [docs/SCORING.md](docs/SCORING.md).

## Prerequisites

### Host Machine (Development)

- **QNX SDP 8.0**, from the [QNX Software Center](https://www.qnx.com/download/)
  - Install **QNX® SDP 8.0 Networking - WPA2/WPA3/IEEE 802.1X Supplicant 2.11 for use with io-sock**
- **CMake 3.20+**
- A host that can run the x86-64 Linux SDP tools:
  - **macOS (Apple silicon):** Apple `container` or Docker Desktop/OrbStack. See [Building](#building).
  - **Linux x86-64:** native.
  - **Windows:** install **QNX SDP Host Tools (Linux 64-bit)** and build in WSL.

### Target (Raspberry Pi 4)

- Raspberry Pi 4 (2GB+ RAM)
- 16 GB+ microSD card flashed with the **QNX 8.0 Quick Start Target Image for RPi4**
  (QNX Software Center: *Reference Images*, `com.qnx.qnx800.quickstart.rpi4`, developed against 8.0.5)
- Ethernet or Wi-Fi for SSH. Scanning uses the onboard Wi-Fi radio, `bcm0`
- Optional: 3.3 V USB-to-TTL serial cable for the console

The Quick Start image already starts `io-sock` (with the `genet` Ethernet and
`qwdi_dhd_sdio-2_11-rpi4` Wi-Fi drivers), `dhcpcd`, `wpa_supplicant-2.11`, and `sshd`.
You don't need to start the network stack by hand.

## Building

The build needs the SDP package *"Networking - WPA2/WPA3/IEEE 802.1X Supplicant 2.11 for use with
io-sock"*. It installs a **versioned** header, `$QNX_TARGET/usr/include/wpa_ctrl-2.11.h` (there's no
plain `wpa_ctrl.h`), and `$QNX_TARGET/aarch64le/usr/lib/libwpactrl-2.11.so`. CMake fails with a clear
message if either is missing. The repo doesn't vendor a copy, so the QNX header is always used.

### macOS (Apple silicon): container build (recommended)

The QNX SDP 8.0 host tools exist only for x86-64 Linux and Windows. On a Mac, run them in a
`linux/amd64` container under Rosetta. The SDP (`~/qnx800`) and license (`~/.qnx`) are
bind-mounted, not copied into the image.

```bash
scripts/qnx-build.sh          # builds the image on first run, then cross-compiles into build/qnx
scripts/qnx-build.sh shell    # shell with qcc/QNX_TARGET set, for poking around
scripts/qnx-build.sh clean    # wipe build/qnx and rebuild
```

The script prefers Apple's [`container`](https://github.com/apple/container) CLI (macOS 26+,
`container system start`) and falls back to Docker Desktop or OrbStack. Force one with
`CONTAINER_RUNTIME=docker`. The image (`docker/Containerfile`) is just Ubuntu 24.04 plus
CMake and Ninja.

### Linux x86-64 host (native)

```bash
source ~/qnx800/qnxsdp-env.sh
cmake -S . -B build/qnx -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/qnx_aarch64.toolchain.cmake
cmake --build build/qnx
```

The output binary is `build/qnx/wifi_spectrum_analyzer`.

### libwpactrl on the target

The QNX 8.0.5 Quick Start image doesn't include `libwpactrl`. CMake links a static
`libwpactrl-2.11.a` if the SDP has one. Otherwise it links the `.so` (with a warning), and
`scripts/deploy.sh` copies `libwpactrl-2.11.so.1` to `~/lib` on the Pi along with a launcher that
sets `LD_LIBRARY_PATH`.

## Deploying to the Raspberry Pi

### 1. Prepare the SD Card

Flash the Quick Start image (`.img`) to the whole card with Raspberry Pi Imager or balenaEtcher.
The card gets a FAT boot partition (`QNX_RPI4`) plus QNX6 system and data partitions.

Then edit these files on the boot partition before first boot. At boot, `network` and
`wpa_supplicant.conf` are copied into `/data/var/etc/settings/`, but only when the `/boot` copy is
newer (see [docs/QNX-TARGET.md](docs/QNX-TARGET.md#boot-files-are-copied-only-when-newer)).

| File | Purpose |
| --- | --- |
| `config.txt` | Pi firmware config. Keep `enable_uart=1` and `force_turbo=1` (and `core_freq=500`): the serial console runs on the mini UART, whose baud rate depends on the core clock. Don't add `dtoverlay=disable-bt`/`miniuart-bt` or overclock settings. |
| `network` | `HOSTNAME=...`, `IP_ADDR=dhcp`, `TIME_SERVERS=...` |
| `wpa_supplicant.conf` | Must keep `ctrl_interface=/var/run/wpa_supplicant`. Add `country=CA` (or your country) so the radio uses your regulatory domain instead of the passive world domain, plus a `network={ ssid=... psk=... }` block to join Wi-Fi. |

Eject the card cleanly, especially on macOS: an unclean eject can truncate files on the FAT partition.

### 2. Connect

- **SSH:** `ssh qnxuser@<hostname>.local` or `ssh qnxuser@<PI_IP>`. The default password is
  `qnxuser`. Change it with `passwd`. `.local` names need mDNS, which a phone hotspot may not pass
  ([finding the Pi](docs/QNX-TARGET.md#networking)).
- **Serial console:** 3.3 V USB-TTL cable, adapter RX to pin 8 (GPIO14), adapter TX to pin 10 (GPIO15),
  GND to pin 6, VCC not connected. 115200 8N1, e.g. `screen /dev/tty.usbserial-XXXX 115200`.
  The console is a root shell on `/dev/ser1`.

Check the Wi-Fi side:

```bash
ifconfig bcm0                    # the onboard Wi-Fi interface (not wlan0)
ls -l /var/run/wpa_supplicant/   # should contain the bcm0 control socket
```

### 3. Transfer the Binary

```bash
scripts/deploy.sh qnxuser@<PI_IP>          # or omit it and set WSA_PI in local.env
```

Settings that belong to your setup (the Pi's address, the regulatory country, the SDP location) are
read from `local.env` at the repo root, which git ignores, or from the file `WSA_LOCAL_ENV` names.
Copy `local.env.example` to start one.

This installs `~/bin/wifi_spectrum_analyzer`, a `~/bin/wifi-analyzer` launcher, and (for a dynamic
build) `~/lib/libwpactrl-2.11.so.1`. Avoid `/tmp`: on this image it's `/data/tmp` and gets cleaned at boot.

### 4. Run the Application

The wpa_supplicant control socket is root-only, and SCHED_FIFO/`procmgr_ability()` need root,
so run it with `sudo` (or from the serial root console):

```bash
sudo ~/bin/wifi-analyzer                 # bcm0, country CA (the defaults)
sudo ~/bin/wifi-analyzer -c US           # other regulatory domain
sudo ~/bin/wifi-analyzer -i <iface>      # other interface
```

| Option | Default | Meaning |
| --- | --- | --- |
| `-i <iface>` | `bcm0` | Interface whose socket `/var/run/wpa_supplicant/<iface>` is used |
| `-c <CC>` | `CA` (`WIFI_COUNTRY_DEFAULT` in `config.h`) | Regulatory domain: only channels legal there are recommended. Built-in tables: `CA`, `US`, `00` (world). Unknown codes fall back to `00`. |
| `-p <ms>` | `10000` (`SCAN_PERIOD_MS`) | Fixed scan period, SCAN to SCAN (1000-600000). Scans start on an absolute CLOCK_MONOTONIC schedule, so scan duration doesn't affect the rate. A cycle that runs past its deadline skips the missed slot(s) and logs an overrun. |
| `-T <ns>` | `0` (`WAKE_TOLERANCE_NS_DEFAULT`) | Wake timer for the schedule. `0`: `clock_nanosleep`, aligned to the 1 ms system tick (wakes up to ~1 ms late). `1`-`999999`: QNX high-resolution timer with that tolerance (measured 7-24 µs late with `-T 1000`). Needs root. The tick itself can't be changed at run time on QNX 8. |
| `-j` | off | Also write JSON events to stdout, one object per line ([docs/JSON-OUTPUT.md](docs/JSON-OUTPUT.md)). Exits with an error if they can't be written. |
| `-J` | off | As `-j`, but if JSON output fails or its reader goes away, logs a warning and keeps scanning without it. |

Canada, for example, excludes 2.4 GHz channels 12-14 and 5 GHz channels 120-128 (weather radar).
At startup the app reads wpa_supplicant's `country` and warns if it's unset or differs from `-c`.
The radio's own regulatory domain comes only from `country=` in `/boot/wpa_supplicant.conf`.

The application logs to stderr. Press `Ctrl+C` to stop. With `-j`, it also stops when the reader
of its JSON output closes the pipe.

### Troubleshooting

| Log message | Likely cause |
| --- | --- |
| `wpa_ctrl_open(...) failed ... No such file or directory` | Wrong interface name, or wpa_supplicant isn't running on it. Check `ls /var/run/wpa_supplicant/`. |
| `wpa_ctrl_open(...) failed ... Permission denied` | Not running as root. |
| `SCAN_RESULTS reply is ... near wpa_supplicant's 4096-byte cap` | The reply nearly filled the analyzer's 4096-byte buffer (about 50-60 APs), so the AP list is probably cut short (#12). |
| `wpa_ctrl_request('SCAN_RESULTS') timed out` on every cycle | Too many APs nearby for QNX's socket limit ([threshold and workaround](docs/QNX-TARGET.md#wpa_supplicant)). |
| `could not load library libwpactrl-2.11.so.1` | Linked dynamically and the `.so` isn't on the target, or the binary was started directly instead of through `~/bin/wifi-analyzer`. Rerun `scripts/deploy.sh`. |
| `Scan cycle overran its N ms period` | A scan took longer than `-p`. A full 2.4 + 5 GHz scan takes about 4.6 s (about 5.1 s without `country=`), so keep the period well above that, with at least 1 s more for the AP width requests. |
| `wpa_supplicant has no country set` | Add `country=CA` to `/boot/wpa_supplicant.conf` and reboot. If it's already there, the live copy is stale: `sudo touch /boot/wpa_supplicant.conf`, then reboot ([why](docs/QNX-TARGET.md#boot-files-are-copied-only-when-newer)). |

## Testing and CI

### Host unit tests

The sources also build for Linux, where CTest runs them against a link-time fake of libwpactrl
(`tests/fakes/`) that replays recorded `SCAN_RESULTS` replies and scan events from `tests/fixtures/`.
Nothing needs the Pi or the QNX SDP.

```bash
scripts/host-test.sh                 # gcc, no sanitizer
scripts/host-test.sh clang asan      # [gcc|clang] [asan|tsan|none]
python3 -m unittest discover -s tests/scripts   # the Python scripts, and the shell scripts against stubs
```

On Linux the build runs natively and needs cmake, ninja, the compiler and python3. On macOS the
script re-runs itself in the linux/amd64 build image (`docker/Containerfile`, without the SDP). `tsan`
needs native x86-64 Linux, so on a Mac leave it to the hosted CI ([why](docs/DESIGN.md#testing)).
Each compiler and sanitizer pair builds in `build/host-<cc>-<san>/`.

### Re-scoring a capture

```bash
scripts/rescore.sh tests/fixtures/jsonl/pi-widths.jsonl   # [--country CC] capture.jsonl
```

It runs each whole cycle of a `-j` capture through the analyzer's scoring (`tests/tools/rescore.c`)
and prints the capture's values beside the re-scored ones: each channel's score, its parts and its
`wide` score, each band's best channel, and a `pick` line (the 5 GHz width, whether it was assumed,
the radar state and the radar pick). A schema 1 capture shows model 1 beside model 2. The exit
status is 1 when no cycle is whole, or when a schema 2 capture doesn't reproduce itself. Like
`host-test.sh`, it runs in the build image on macOS.

### Hosted CI (GitHub Actions)

`.github/workflows/host.yml` runs on every push and on pull requests into `main` and `dev`:

| Job | What it checks |
| --- | --- |
| `build-test` | the host tests with gcc and with clang |
| `sanitizers` | clang with ASan+UBSan, and with TSan |
| `static` | cppcheck on `src/`, and clang-tidy (`.clang-tidy`) on the host-build sources |
| `scripts` | shellcheck on `scripts/*.sh`, and the Python tests (including `ci-local.sh`'s gates and the timing scripts' argument handling, run against stubs) |
| `version` | on `v*` tags only: the tag must equal `project(VERSION)` in `CMakeLists.txt` |
| `host` | passes only if all of the above did (the required check) |

`codeql.yml` runs CodeQL on pull requests into `main` and weekly, and Dependabot keeps the
SHA-pinned actions current. `sync-dev.yml` moves `dev` to `main` after every push to `main` when `dev`
has no changes that `main` lacks, including after `dev` was squash-merged. Otherwise it leaves `dev`
alone with a warning.

### QNX build and Pi smoke run (`ci-local.sh`)

Hosted runners can't build for QNX or reach the Pi ([why](docs/DESIGN.md#ci-and-releases)), so
`scripts/ci-local.sh` does both locally and posts the results as commit statuses via `gh`:

```bash
scripts/ci-local.sh                      # QNX build, then a 60 s smoke run on the Pi
scripts/ci-local.sh --no-pi              # QNX build only
scripts/ci-local.sh --pi qnxuser@<PI_IP> --seconds 120
```

It must run from a clean checkout of a commit that's on GitHub, and refuses otherwise. Setup-specific
settings come from `local.env` (see `local.env.example`), and the pass limits are in
`scripts/ci-thresholds.env`.

| Status | Success means | Error means |
| --- | --- | --- |
| `qnx/build` | `scripts/qnx-build.sh clean` built the binary (size and warning count in the description) | `ci-local.sh` was interrupted |
| `pi/smoke` | the app ran on the Pi with no ERROR lines, a clean shutdown, enough completed scans at the period it logged, logged wake latency with p99 under the limit, at least one AP, a whole `-j` capture, at least one AP with a channel width, and no width request stopped for a reason other than its time budget (`scripts/smoke-check.py`) | the Pi was unreachable, or the run timed out or didn't come back complete, which isn't a failed build |

The full report (build output, the Pi's logs, the verdict) goes to `build/ci/<sha>/`. Nothing under
`build/` is committed. A rerun on the same commit replaces the earlier Pi capture, so a verdict is
always about this run. The Pi run may take `--seconds` plus `CI_PI_OVERHEAD` (in
`scripts/ci-thresholds.env`) before it's stopped, and wpa_supplicant's priority is restored even then.

`ci-local.sh` exits with:

- `0` when every check passed, or when the Pi was unreachable without `--release`
- `1` when a check failed, the Pi run timed out or came back incomplete, a status couldn't be
  posted to GitHub, or the Pi's raw `-j` capture couldn't be deleted (the verdict is still posted,
  and no release is published)
- `130` when interrupted
- gh's own status when publishing a release fails

Merging into `main` requires `host` and `qnx/build`. `pi/smoke` is reported but not required.

### Versioning

Versions are `MAJOR.MINOR.PATCH` ([Semantic Versioning](https://semver.org/)). The number says what
upgrading asks of you, not how big the change was. What it protects:

- the app's options, defaults, regulatory tables and log line format
- the [`-j` event format](docs/JSON-OUTPUT.md#changes)
- what the [channel score](docs/SCORING.md#changes) measures, and the pick's rules
- the documented scripts: their names, options, `local.env` keys and release asset names
- what the target needs: QNX version, `/boot` settings, root abilities

| Bump | When | Examples |
| --- | --- | --- |
| Major: **X**.0.0 | An existing setup has to change, or the same command now gives results that mean something else: something above is removed or renamed, a default changes meaning, or the target needs something new. | 1.0.0: scans run on a fixed 10 s period instead of 5 s after the last one ended, and `deploy.sh` lost its built-in Pi |
| Minor: x.**Y**.0 | Something new or noticeably different that existing setups can ignore: an option, script, `local.env` key, table, log field or test/CI capability, a default that needs no action, or a deprecation. | making `-T` the default (#14) |
| Patch: x.y.**Z** | It now does what the docs already say, or nothing above changes: fixes, performance, build, docs, refactors, tests. | warning-free build (#9), the 4096-byte cap (#12) |

The version changes once, in the release commit. Until then, each PR adds its entry under
`[Unreleased]` in `CHANGELOG.md`, starting it with `**Breaking:**` if it's major. `Removed` entries
always are. Changes to CI, tests or docs that touch nothing above need no entry. At release, any
breaking entry makes it major, otherwise any `Added`, `Changed` or `Deprecated` entry makes it minor,
otherwise it's a patch.

### Releases

1. Set `project(VERSION)` in `CMakeLists.txt`. In `CHANGELOG.md`, turn `[Unreleased]` into a
   `## [X.Y.Z] - <date>` section, start a new empty `[Unreleased]` above it, and update the compare
   links at the bottom.
2. Once that's on `main`, tag it `vX.Y.Z` and push the tag.
3. Run `scripts/ci-local.sh --release`. It builds the binary for that tag and attaches it to the
   GitHub Release as `wifi_spectrum_analyzer-vX.Y.Z-qnx800-aarch64le`, with the changelog section as
   its notes and the QNX demonstration EULA beside it (see [License](#license)).

It publishes only a binary whose `pi/smoke` passed (or with `--no-pi`), and stops when the tag isn't
the version it built. A release that already exists gets its notes and assets replaced.

Add `--dry-run` to build and run everything without touching GitHub. The script prints what it would
post and leaves the release assets and notes in `build/ci/<sha>/`, and the commit and tag needn't be
pushed yet.

### Adding a test fixture

Fixtures are committed, so they must not contain real network names, BSSIDs, IP or MAC addresses.
Anonymize captures before adding them, and check a sample that looks made up against your own captures
instead of assuming it's synthetic:

```bash
# on the Pi:  wpa_cli -i bcm0 scan_results > scan.txt
scripts/anonymize.py scan scan.txt tests/fixtures/scan/<name>.txt
scripts/anonymize.py log  run.log  tests/fixtures/timing/<name>.txt
# -j output, e.g. sudo ~/bin/wifi-analyzer -j 2>/dev/null > cap.jsonl
scripts/anonymize.py jsonl cap.jsonl tests/fixtures/jsonl/<name>.jsonl
```

BSSIDs and MACs become `xx:00:00:xx:xx:xx` and SSIDs become `net-NN`, numbered in first-seen order,
and the same input always gives the same output. Within one file, addresses keep their 16-address
blocks, which the analyzer uses to find the connected router's networks, so a replayed `-j` capture
gives the same analysis. In a log, SSIDs quoted inside event lines are replaced too: `ssid="..."`,
`SSID "..."`, `SSID='...'` and `SSID '...'`, in any letter case and also after a word ending in
`ssid` (`previous-ssid='...'`). Other forms aren't recognized, so check the result by eye before
committing it.

## Project Structure

```
.
├── CMakeLists.txt                    Top-level build configuration
├── cmake/
│   └── qnx_aarch64.toolchain.cmake   Cross-compilation toolchain file
│
├── docker/
│   ├── Containerfile                 linux/amd64 QNX SDP build image (container/Docker)
│   └── qnx-entrypoint.sh             Sources qnxsdp-env.sh inside the container
│
├── .github/                          Hosted CI (host.yml, codeql.yml) and Dependabot
├── local.env.example                 Template for setup-specific settings (local.env)
├── CHANGELOG.md                      Changes per release
├── docs/
│   ├── DESIGN.md                     Why it's built this way
│   ├── JSON-OUTPUT.md                The -j event format (the contract with UIs)
│   ├── jsonl.schema-1.json           Schema 1, the -j format of 2.x, for older captures
│   ├── jsonl.schema.json             The -j format as JSON Schema
│   ├── PLATFORM.md                   Hardware, wpa_supplicant, QNX and Wi-Fi background
│   ├── QNX-TARGET.md                 Quirks of the QNX Quick Start image
│   └── SCORING.md                    How a channel is scored and picked
├── LICENSE                           Apache License 2.0
├── NOTICE                            Copyright notice
├── scripts/
│   ├── qnx-build.sh                  Cross-compile in the container
│   ├── deploy.sh                     Copy binary (+ libwpactrl) and launcher to the Pi
│   ├── host-test.sh                  Build and run the host unit tests
│   ├── build-container.sh            The build image setup host-test.sh and rescore.sh share
│   ├── ci-local.sh                   QNX build + Pi smoke run, posted as commit statuses
│   ├── ci-thresholds.env             Smoke-run pass limits
│   ├── local-env.sh                  Loads local.env, validates setup values
│   ├── measure-timing.sh             Timing capture on the Pi (runs measure-remote.sh there)
│   ├── measure-remote.sh             The capture itself, run on the Pi
│   ├── analyze-timing.py             Timing statistics from analyzer logs
│   ├── smoke-check.py                Pass/fail verdict for a smoke-run log
│   ├── rescore.sh                    Re-score a -j capture (builds the tool, runs rescore.py)
│   ├── rescore.py                    A capture's scores beside the analyzer's, per cycle
│   └── anonymize.py                  Anonymize captures before committing them as fixtures
│
├── include/
│   ├── config.h                      Constants, data types, tunables
│   ├── wifi_scanner.h                Scanner module API
│   ├── channel_analyzer.h            Analyzer module API
│   ├── score_model.h                 Score model: radios, loads, score
│   ├── channel_pick.h                Pick rules, each band's best channel
│   ├── ap_ies.h                      AP width and load from BSS elements
│   ├── width_cache.h                 Last AP widths, for scans that miss them
│   ├── events.h                      JSON event lines for -j
│   ├── regdomain.h                   Country -> legal channel tables
│   ├── channel_table.h               Channel-centre tables, frequency lookup
│   ├── scan_parse.h                  wpa_supplicant reply parsing, router matching
│   ├── schedule.h                    Fixed-rate schedule maths
│   ├── thread_manager.h              Thread lifecycle API
│   └── logger.h                      Logging API
│
├── src/
│   ├── main.c                        Entry point, CLI, orchestration
│   ├── wifi_scanner.c                wpa_ctrl-based Wi-Fi scanning
│   ├── channel_analyzer.c            Channel scoring and ranking
│   ├── score_model.c                 Radios, their load on a channel, the score
│   ├── channel_pick.c                Pick rules, each band's best channel
│   ├── ap_ies.c                      BSS reply elements to width, center, load
│   ├── width_cache.c                 Reuse of recent AP widths
│   ├── events.c                      JSON event lines for -j
│   ├── regdomain.c                   Built-in CA / US / world tables
│   ├── channel_table.c               Channel-centre tables, frequency lookup
│   ├── scan_parse.c                  Scan rows, STATUS and SIGNAL_POLL -> structs
│   ├── schedule.c                    Next wake time and skipped slots
│   ├── thread_manager.c              POSIX RT thread management
│   └── logger.c                      Asynchronous ring-buffer logging
│
├── tests/                            Host unit tests, the fake libwpactrl, the re-score tool, fixtures
└── README.md                         This file
```

## Best Practices Reference

| Practice                   | Where                              | Why                                        |
| -------------------------- | ---------------------------------- | ------------------------------------------ |
| No malloc in RT paths      | wifi_scanner.c, scan_parse.c, channel_analyzer.c | Deterministic timing (malloc can block) |
| PTHREAD_PRIO_INHERIT       | logger.c, main.c                   | Prevents priority inversion                |
| PTHREAD_EXPLICIT_SCHED     | thread_manager.c                   | Ensures threads get the attributes they are set with |
| clock_nanosleep(TIMER_ABSTIME) | wifi_scanner.c                 | Fixed-rate, drift-free scan schedule with overrun detection |
| poll() on wpa_ctrl fd      | wifi_scanner.c                     | Event-driven scan completion, no polling quantization |
| sigwait() pattern          | main.c                             | Safe signal handling in multithreaded apps |
| Reentrant in-place parsing | scan_parse.c (`next_field`)        | Thread-safe, no allocation, keeps empty fields (hidden SSIDs) |

## Extending the Project

- **Width recommendation**: Recommend a width, or a width and channel together, instead of matching the router's width (#46).
- **On-device display**: Show channel use live with QNX Screen or ncurses. For a UI elsewhere, read the `-j` events.
- **System log**: Send the log to QNX slogger2 instead of stderr, so it persists.
- **Network or IPC interface**: Serve results from a QNX resource manager or a small HTTP server.
- **More regulatory domains**: Add tables to `src/regdomain.c` (only CA, US and world are built in), or read them from wpa_supplicant at runtime.

## License

This repository's own code, scripts and docs are licensed under the [Apache License 2.0](LICENSE).
See [NOTICE](NOTICE) for the copyright line.

The software it's built with and runs on isn't in this repository nor is it covered by that license:

- **QNX Software Development Platform 8.0.** Building needs the SDP (compiler, headers and
  libraries), which is BlackBerry's software under its own license: a commercial license, or the
  free non-commercial license from the QNX Everywhere program. Get it from QNX.
- **Libraries the binary links.** QNX's C library and libsocket, and libwpactrl-2.11 from the SDP's
  wpa_supplicant package. libwpactrl comes from the open-source hostap project (BSD license). The
  build shipped in the SDP is delivered under the SDP's terms.
- **The target.** Running the app needs a QNX Neutrino 8.0 image for the Raspberry Pi 4 (the QNX
  Quick Start image), which has its own license.

Apache-2.0 lets anyone use, change and redistribute this code, including commercial use. Building or
running it still needs a QNX license that fits the use: the non-commercial license doesn't cover
commercial development or products.

**Prebuilt binaries.** Binaries attached to GitHub Releases are built with a non-commercial QNX
license. That license allows sharing them only as demonstrations for non-commercial evaluation,
with the recipient accepting its demonstration EULA, so each release carries that EULA as
`QNX-DEMO-EULA.txt`. They aren't meant for redistribution or commercial use. For that, build your own
under your own QNX license. To publish releases, set `WSA_QNX_DEMO_EULA` (see `local.env.example`) to
a text copy of the demonstration EULA, Exhibit B of the QNX Development License, Non-Commercial.
