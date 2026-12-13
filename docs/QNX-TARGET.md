# QNX target notes

What the QNX 8.0 Quick Start image for the Raspberry Pi 4 (checked on 8.0.5) does that isn't obvious
from its documentation. Setup steps are in the [README](../README.md#deploying-to-the-raspberry-pi).

## Boot files are copied only when newer

At boot, `/system/bin/copy_settings.sh` copies `/boot/network` and `/boot/wpa_supplicant.conf` into
`/data/var/etc/settings/`, which is what the system actually reads, **only if the `/boot` file is
newer** (`-nt`). An edit whose FAT timestamp is older than the data-partition copy, for example one
made on a machine with a wrong clock, is ignored on every boot. From `network` it keeps only
`HOSTNAME`, `IP_ADDR` and `TIME_SERVERS`.

Symptom: the analyzer warns that wpa_supplicant has no country although `/boot/wpa_supplicant.conf`
has `country=`, and `GET country` returns `FAIL`. Check and fix:

```bash
sudo grep -E '^country' /data/var/etc/settings/wpa_supplicant.conf   # the live copy
sudo touch /boot/wpa_supplicant.conf                                  # then reboot
```

## Networking

- io-sock uses `genet` for Ethernet (`genet0`) and `devs-qwdi_dhd_sdio-2_11-rpi4.so` for Wi-Fi
  (`bcm0`, not `wlan0`).
- The image's startup sets the hostname to `qnxpi` after network init, which may override `HOSTNAME`
  from `/boot/network` (#13).
- `<hostname>.local` needs mDNS on the network. A phone hotspot may not pass it, so use the Pi's
  address there. To find it, check the phone's list of connected devices, or scan the hotspot's
  subnet for port 22 and match the SSH host key against your `~/.ssh/known_hosts`.
- The Pi joins only networks listed in `wpa_supplicant.conf`. Away from those, a phone hotspot set
  to the same SSID and passphrase as one of them works without editing the card. A second
  `network={}` block is the cleaner fix.

## wpa_supplicant

- `wpa_supplicant-2.11` runs at priority 10r with `ctrl_interface=/var/run/wpa_supplicant`, whose
  sockets are root-only.
- The image has no `libwpactrl` and no `wpa_cli`. The SDP ships both for aarch64le, and
  `scripts/deploy.sh` copies the library.
- Each reply is one datagram, and one bigger than `net.local.dgram.maxdgram` (8192 bytes) never
  arrives. `SCAN_RESULTS` got there somewhere between 137 and 179 APs, and then it times out on every
  scan (#32). `sudo sysctl -w net.local.dgram.maxdgram=65536` avoids that until the next reboot.

## Timing and processes

- The system tick is 1 ms. `ClockPeriod()` is read-only on QNX 8, so the tick can only be set at boot
  (`procnto -C`).
- Sub-tick wakes need `TimerTimeout()` with `TIMER_TOLERANCE` and `_NTO_TIMEOUT_NANOSLEEP`, and the
  `PROCMGR_AID_HIGH_RESOLUTION_TIMER` ability. The timer hardware is then programmed for the deadline
  itself instead of the next tick.
- `slay` doesn't exit 0 on success, so don't test its status. `slay -P 14r <name>` changes a running
  process's priority until it restarts.
- sshd drops a password prompt that's left waiting, so scripts that log in to the Pi need someone
  at the terminal.
- `scp` with a remote wildcard fails against the image's sshd. `tar` over `ssh` works.
- `sh` is QNX's ksh, so scripts run on the Pi stick to POSIX sh.
- `sudo` drops `LD_LIBRARY_PATH`, so `~/bin/wifi-analyzer` sets it after the switch to root.
- Without root, `pidin` shows only your own processes.
