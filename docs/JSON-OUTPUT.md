# JSON output (`-j`)

With `-j`, the analyzer writes one JSON object per line to stdout, for UIs and scripts. Logs stay on
stderr, unchanged. Without `-j`, stdout stays empty. `-j` stops the analyzer when its output fails or
its reader goes away. `-J` logs a warning instead and keeps scanning, as if neither had been given.

```bash
sudo ~/bin/wifi-analyzer -j 2>analyzer.log | your-reader
```

Examples: [`tests/fixtures/jsonl/`](../tests/fixtures/jsonl/).
Schema: [`jsonl.schema.json`](jsonl.schema.json) for schema 2, and
[`jsonl.schema-1.json`](jsonl.schema-1.json) for schema 1, as in 2.x.

## Guarantees

- Each line is one complete, compact JSON object. One that wouldn't fit is dropped and counted, never
  truncated. Only a write error can cut a line short, and then it's the last one.
- Every object starts with `"schema":2,"type":"<type>"`, and its keys follow in the order listed
  below.
- `start` is the first line and `shutdown` the last. A startup that fails can give a `shutdown`
  without a `start`. `shutdown` is missing when the process was killed or the output failed, and when
  output had fallen so far behind that it was dropped too, so the stream ends with `dropped`.
- A cycle is `scan`, one `ap` per AP, `link`, one `channel` per channel, then `analysis`, all with
  the same `cycle`. Only a `dropped` line can come between them. A cycle whose scan fails is a
  single `scan_failed` line instead. `cycle` is the schedule slot, so it jumps over slots an
  overrun skipped (reported by `overrun`) and, rarely, a scan the analyzer missed because the next
  one arrived first.
- An `overrun` comes just before the `scan` or `scan_failed` of the first cycle after it. An overrun
  right before shutdown appears only in the log.
- Output never holds up scanning. When it falls behind, events are dropped and a `dropped` event
  goes out just before the next event that does get through. A `dropped` line inside a cycle
  means that cycle may be incomplete (the lost event could also be an `overrun`). One at the end of
  the stream reports losses that nothing followed.
- If the reader goes away, `-j` shuts down cleanly at its next write, with exit status 0. Every cycle
  writes something once its scan completes or fails. That's usually within a period, but a slow scan
  takes longer: when its results event never comes, it fails 30 s after the scan request was accepted.
- Any other write error (e.g. a full disk) also stops `-j`, with a failure status, even when only the
  lines written during shutdown are lost.
- With `-J`, both cases end the JSON output for the rest of the run. Scanning and logging go on, and
  the exit status is the one a run without JSON would give. Use `-j` when the reader owns the
  analyzer.

## Events

∅ marks a value that can be `null`.

| type | keys |
| --- | --- |
| `start` | `version` (string), `iface` (string), `country` (string, the table `-c` selected), `radio_country`∅ (string, wpa_supplicant's `country`), `period_ms`, `wake_tolerance_ns`, `score_model` (2), `overlap_factor` (number: what `overlap_load` is multiplied by in a channel's load), `half_load` (number: the load that halves a score) |
| `scan` | `cycle`, `mono_ms` (CLOCK_MONOTONIC when results arrived), `scan_ms` (SCAN to results), `ap_count`, `truncated` (bool: the reply came within 128 bytes of the analyzer's 4096-byte buffer, so the AP list is probably cut short) |
| `ap` | `cycle`, `bssid`, `ssid`, `freq` (MHz), `ch` (0: unknown frequency), `band` (`"2.4"` or `"5"`), `dbm`, `own` (bool: the AP the radio is connected to), `same_radio` (bool: `own`, or another network on its radio, such as a guest network), `same_router` (bool: `same_radio`, or the router's radio on the other band), `width`∅ (MHz: 20, 40, 80 or 160), `center`∅ (MHz), `stations`∅ (associated stations), `utilization`∅ (percent: how busy the AP hears its main channel, not a measure of its own traffic). With `ch` 0 the frequency isn't a channel centre the analyzer knows, the entry counts toward no channel, and `band` only says which side of 5000 MHz it's on |
| `link` | `cycle`, `connected` (bool), `wpa_state` (string, `""` when unknown), `bssid`∅, `ssid`∅, `freq`∅, `rssi`∅ (dBm), `linkspeed`∅ (Mbit/s). All five are null when not connected, `freq` also when STATUS gave none, and `rssi` and `linkspeed` also without a signal reading |
| `channel` | `cycle`, `ch`, `freq`, `band`, `aps`, `avg_dbm`∅, `max_dbm`∅ (null when `aps` is 0), `score` (one decimal, higher is better), `pick_rule`∅ (the [pick rule](SCORING.md#6-the-pick) the channel falls under: `"radar"` on a DFS channel or one whose block at the cycle's `width_5` holds one, `"not_1_6_11"` on a 2.4 GHz channel other than 1, 6 and 11, else null), `same_radios` (radios whose main channel this is), `cover_radios` (wide radios that cover the channel in step with it, so they take turns), `overlap_radios` (radios that reach it otherwise and don't take turns), `same_load`, `cover_load`, `overlap_load` (number, four decimals: each group's radios' weights summed, a weight going from 0 at -90 dBm to 1 at -60 dBm on the channel), `wide_score`∅ (one decimal: the score the 5 GHz pick ranks the channel by, see below) |
| `analysis` | `cycle`, `best_24_ch`∅, `best_24_score`∅ (one decimal), `best_5_ch`∅, `best_5_score`∅ (the pick's `wide_score`, and each pair is null when its band has no candidate), `excluded_bssid`∅ (the connected AP), `excluded_aps` (the number of `ap` lines with `same_router: true`), `width_5` (MHz, 20, 40, 80 or 160: the router's 5 GHz width, 80 when `width_5_assumed`, halved while no channel that may be picked can host it), `width_5_assumed` (bool: the router's 5 GHz width wasn't read. A width carried over from an earlier scan counts as read, as for `ap`'s `width`), `radar_5` (bool: channels with the `"radar"` rule could be picked, because the router uses one or nothing else was left), `best_5_radar_ch`∅, `best_5_radar_score`∅ (the best channel with the `"radar"` rule and its `wide_score`, both null when none has one) |
| `scan_failed` | `cycle`, `reason` (string: `SCAN request failed`, `SCAN not accepted`, `no scan results event`, `scan failed in the driver`, `SCAN_RESULTS failed` or `monitor connection lost`) |
| `overrun` | `skipped` (slots overruns skipped since the previous cycle the analyzer handled, which a `dropped` line may have hidden), `total` (since start) |
| `dropped` | `count` (events lost) |
| `shutdown` | `exit_code` |

Numbers without a type above are integers. `channel` lists only the channels the regulatory
domain allows. `aps` and `score` leave out every `same_router` AP, so the scores rate each channel
for the connected router's radio in that band, given its neighbours. The three radio counts leave
out a radio that adds no load: one whose level on the channel, after its losses, is -90 dBm or
weaker.

`width` and `center` are null together, when the AP's elements give none. `stations` and
`utilization` come from the AP's BSS Load element, which many APs don't send, and are null together
(0 is a real reading). All four are also null for an AP the analyzer didn't ask or got no answer
from that cycle (requests stop at the first failure, after a failed link query, or after 1 s), so
null means unknown, not that the AP advertises none. The exception is a width read earlier: when a
cycle reads none for an AP, `width` and `center` take the last ones read for its BSSID and
frequency, if that reading is at most 6 scans old, counting only scans that found an AP. No key
marks such a value. `stations` and `utilization` are never carried over. The analyzer asks at most
once per AP and cycle. The scores use `width` and `center` per radio
([SCORING.md](SCORING.md#1-radios)). `stations` and `utilization` are not used. Schema 1 streams
from releases before 2.1.0 don't have the four keys at all.

A 5 GHz `channel` line's `wide_score` is the lowest `score` among the channels of its block at
`width_5` (the block list is in [SCORING.md](SCORING.md#5-ghz-blocks)). It is null when the channel
is in no block at `width_5`, or when the country (`-c`) doesn't allow one of the block's channels.
On 2.4 GHz it is the `score`.

A `channel` line's score can be rebuilt from its loads and the `start` line's `overlap_factor` and
`half_load`, with the [score formula](SCORING.md#5-the-score). The loads are rounded, so the result
is within 0.1 of `score`. [SCORING.md](SCORING.md#rebuilding-a-score) has a worked line, and says
what the parts mean under [Its group](SCORING.md#4-its-group).

`same_radio` and `same_router` are guesses from the BSSID. Routers number their networks within a
block of 16 addresses, sometimes with a different first octet. An address in the connected AP's block
counts as its radio on the same frequency, and as its router's other radio on the other band. A
separate AP of the same make in that block would match too, and a second 5 GHz radio on another
channel doesn't match while the Pi is on 5 GHz.

The QNX Broadcom driver has no `SIGNAL_POLL`, so `rssi` and `linkspeed` are always null there. When
the scan lists the connected AP, its `ap` line (`own: true`) gives the signal in `dbm`.

With many APs nearby, every cycle can end in `SCAN_RESULTS failed`
([why, and a workaround](QNX-TARGET.md#wpa_supplicant)).

`ssid` is wpa_supplicant's escaped text, JSON-escaped on top. It writes a byte it can't print as
`\xNN`, and `\\`, `\"`, `\e`, `\n`, `\r` and `\t` as two characters, so `\xNN` in the text arrives as
`\\xNN` in the JSON string. An SSID is cut at 32 characters, but never in the middle of an escape.

## Privacy

The stream carries real SSIDs and BSSIDs, and a BSSID can be geolocated. Anything that displays or
records it must mask them: the UI always hides BSSIDs and hides SSIDs by default. Run captures
through `scripts/anonymize.py jsonl` before committing them.

## Changes

The format follows the README's [Versioning](../README.md#versioning) rules. Adding a key at the
end of an event, or a new event type, keeps the `schema` number and is a minor change, so
consumers must ignore keys and types they don't know. Removing, renaming, reordering or retyping a
key, removing or renaming an event type, changing the order of events in a cycle, or changing what
a value means raises `schema` and is a major change.
