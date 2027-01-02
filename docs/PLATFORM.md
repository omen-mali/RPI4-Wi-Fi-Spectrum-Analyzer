# Platform notes

Surprises in the QNX image itself are in [QNX-TARGET.md](QNX-TARGET.md), and how the analyzer uses
these facts is in [DESIGN.md](DESIGN.md).

## Hardware

- The Raspberry Pi 4 Model B has a BCM2711 SoC. QNX calls its architecture `aarch64le`.
- Its Wi-Fi is a Cypress (Broadcom) CYW43455 on SDIO, with 2.4 and 5 GHz but no 6 GHz. QNX names it
  `bcm0` ([QNX-TARGET.md](QNX-TARGET.md#networking)).

## wpa_supplicant and libwpactrl

- wpa_supplicant has one control socket per interface, named after it, in its `ctrl_interface`
  directory: `/var/run/wpa_supplicant/bcm0` on the Quick Start image.
- QNX's `wpa_ctrl-2.11.h` adds `wpa_ctrl_set_cmd_timeout()`, which upstream hostap lacks. It sets the
  request timeout for every connection, 1-120 s, default 10 s.
- `wpa_ctrl_request()` returns 0, -1 on an error, or -2 on a timeout. A reply can still arrive after
  the timeout, and the next request on that connection reads it as its own.
- `wpa_ctrl_pending()` returns 1 when an event is queued, 0 when not, and -1 once the monitor is
  broken. wpa_supplicant silently detaches a monitor whose socket buffer overflows, and only a new
  connection recovers. `wpa_ctrl_get_fd()` gives the socket to `poll()`.
- Events carry a priority prefix: `<3>CTRL-EVENT-SCAN-RESULTS` when a scan is done,
  `<3>CTRL-EVENT-SCAN-FAILED` when the driver failed it. Unrelated events, such as state changes or
  BSSs added and removed, arrive on the same monitor.
- `SCAN` answers `OK`, or `FAIL-BUSY` while a scan is already running, whose results still come.
- `SCAN_RESULTS` is a header line, then one tab-separated row per AP: BSSID, frequency in MHz, signal
  in dBm, flags, SSID. A hidden network's SSID is empty, and others are escaped text
  ([JSON-OUTPUT.md](JSON-OUTPUT.md#events) says how).
- `STATUS` gives `key=value` lines. `wpa_state` reaches `COMPLETED` once association and
  authentication are done, and the analyzer counts that, with a `bssid`, as connected. A working
  interface that isn't connected shows another state, such as `DISCONNECTED`, `INACTIVE`, `SCANNING`
  or `4WAY_HANDSHAKE`. The longest state is `INTERFACE_DISABLED`.

How long a reply can be is in [QNX-TARGET.md](QNX-TARGET.md#wpa_supplicant), and what the driver
leaves out of `SIGNAL_POLL` in [JSON-OUTPUT.md](JSON-OUTPUT.md#events).

## QNX scheduling

- Priorities run from 1 to 255, and 0 is the idle thread. QNX's own interrupt threads run at the top:
  the clock's at 254 and the inter-processor interrupt thread at 255. By default an unprivileged
  process is capped at 63, and `pthread_create()` above the cap fails with `EPERM`. Root can raise the
  cap with `procmgr_ability()` and `PROCMGR_AID_PRIORITY`.
- A new thread inherits its creator's policy and priority unless its attributes say
  `PTHREAD_EXPLICIT_SCHED`.
- `PTHREAD_STACK_MIN` is 4 KB on QNX 8.
- `pthread_setname_np()` names a thread in `pidin`'s output.

## Wi-Fi channels

- 2.4 GHz channels 1-13 are centred at 2407 + 5 × n MHz, and channel 14, for Japan only, at 2484 MHz.
  Neighbouring channels overlap (`score_edge_loss()` in `score_model.c` says how far),
  and only 1, 6 and 11 are clear of each other.
- 5 GHz channels are centred at 5000 + 5 × n MHz and 20 MHz apart, so 20 MHz channels don't
  overlap, though the score lets a strong radio reach the next one
  ([SCORING.md](SCORING.md#2-a-radios-strength-on-a-channel)). The ranges are UNII-1 (36-48),
  UNII-2 (52-64), UNII-2e (100-144) and UNII-3 (149-165). The analyzer also knows UNII-4 (169-177)
  and allows it in no country.
- 52-144 are DFS channels: an AP on one must move off when it detects radar
  ([how the pick treats them](SCORING.md#6-the-pick)).
