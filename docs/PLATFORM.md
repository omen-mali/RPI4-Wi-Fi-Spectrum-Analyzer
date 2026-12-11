# Platform notes

Background the analyzer's code relies on but doesn't spell out: the Pi 4's Wi-Fi hardware,
wpa_supplicant's control interface on QNX, QNX scheduling, and Wi-Fi channels. Surprises in the QNX
image itself are in [QNX-TARGET.md](QNX-TARGET.md), and why the analyzer is built the way it is in
[DESIGN.md](DESIGN.md).

## Hardware

- The Raspberry Pi 4 Model B has a BCM2711 SoC. QNX calls its architecture `aarch64le`.
- Its Wi-Fi is a Cypress (Broadcom) CYW43455 on SDIO, with 2.4 and 5 GHz but no 6 GHz. On QNX 8,
  io-sock drives it with `devs-qwdi_dhd_sdio-2_11-rpi4.so`, which names the interface `bcm0`. The
  Ethernet interface is `genet0`.
- A full scan of both bands takes about 4.6 s, or about 5.1 s without `country=` set, because the
  radio then scans passively on more channels.

## wpa_supplicant and libwpactrl

- wpa_supplicant has one control socket per interface, named after it, in its `ctrl_interface`
  directory: `/var/run/wpa_supplicant/bcm0` on the Quick Start image.
- The SDP installs the header as `wpa_ctrl-2.11.h`, next to `wpa_ctrl-2.10.h`, with no plain
  `wpa_ctrl.h`. It has to match `libwpactrl-2.11`. QNX's version adds `wpa_ctrl_set_cmd_timeout()`,
  which upstream hostap lacks: it sets the request timeout for every connection, 1-120 s, default
  10 s.
- The scanner opens two connections. One sends requests. The other is attached as a monitor and only
  receives events.
- `wpa_ctrl_request()` returns 0, -1 on an error, or -2 on a timeout. A reply can still arrive after
  the timeout, and the next request on that connection would read it as its own, so the scanner
  opens a new connection instead.
- `wpa_ctrl_pending()` returns 1 when an event is queued, 0 when not, and -1 once the monitor is
  broken. wpa_supplicant silently detaches a monitor whose socket buffer overflows, and only a new
  connection recovers. `wpa_ctrl_get_fd()` gives the socket to `poll()`.
- Events carry a priority prefix: `<3>CTRL-EVENT-SCAN-RESULTS` when a scan is done,
  `<3>CTRL-EVENT-SCAN-FAILED` when the driver failed it. Unrelated events, such as state changes or
  BSSs added and removed, arrive on the same monitor.
- `SCAN` answers `OK`, or `FAIL-BUSY` while a scan is already running, whose results still come.
- `SCAN_RESULTS` is a header line, then one tab-separated row per AP: BSSID, frequency in MHz, signal
  in dBm, flags, SSID. A hidden network's SSID is empty. wpa_supplicant writes an SSID byte it can't
  print as `\xNN`.
- `STATUS` gives `key=value` lines. `wpa_state` is `COMPLETED` while associated, and `DISCONNECTED`
  or `INACTIVE` on a working interface that isn't. The longest state is `INTERFACE_DISABLED`.
- `SIGNAL_POLL` gives `RSSI` and `LINKSPEED`, but the QNX Broadcom driver doesn't support it.

How long a reply can be is in [QNX-TARGET.md](QNX-TARGET.md#wpa_supplicant).

## QNX scheduling

- The highest-priority ready thread always runs. The policy only matters between threads of equal
  priority: `SCHED_FIFO` runs until it blocks, `SCHED_RR` takes turns in time slices.
- Priorities run from 1 to 255, and 0 is the idle thread. An unprivileged process is capped at 63.
  Root can raise the cap with `procmgr_ability()` and `PROCMGR_AID_PRIORITY`. Above the cap,
  `pthread_create()` fails with `EPERM`.
- A new thread inherits its creator's policy and priority unless its attributes say
  `PTHREAD_EXPLICIT_SCHED`.
- `PTHREAD_STACK_MIN` is 4 KB on QNX 8. The scanner and analyzer get 64 KB each.
- `pthread_setname_np()` names a thread in `pidin`'s output.
- For the high-resolution wake (`-T`), `TimerTimeout()` with `TIMER_TOLERANCE` sets the thread's
  tolerance, then `_NTO_TIMEOUT_NANOSLEEP` sleeps to an absolute deadline. The timer hardware is
  programmed for the deadline itself instead of the next tick.

## Wi-Fi channels

- 2.4 GHz channels 1-13 are centred at 2407 + 5 × n MHz, and channel 14, for Japan only, at 2484 MHz.
  They're 5 MHz apart but about 22 MHz wide, so channel n overlaps n-4 to n+4, and only 1, 6 and 11
  are clear of each other.
- 5 GHz channels are centred at 5000 + 5 × n MHz and 20 MHz apart, so 20 MHz channels don't overlap.
  The ranges are UNII-1 (36-48), UNII-2 (52-64), UNII-2e (100-144) and UNII-3 (149-165).
- 52-144 are DFS channels: an AP on one must move off when it detects radar. The score gives a small
  bonus outside them.
- The regulatory tables come from the Linux wireless-regdb. A 20 MHz channel is allowed if its centre
  ±10 MHz fits inside a permitted range. The world domain allows channels 12-13 and all of 5 GHz only
  with passive scanning (NO-IR).
- The scoring weights in `channel_analyzer.c` are starting values. They haven't been tuned against
  measurements.
