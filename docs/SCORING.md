# Channel score

A channel's score says how much other Wi-Fi networks would interfere with a 20 MHz network on that
channel, as heard from where the Pi sits. It goes from 0 to 100, and higher is better: 100 is a
channel with no load. It's a heuristic built from one scan's signal levels, and isn't a
measurement of airtime or speed.

## The model

### 1. Radios

A radio is one transmitter, which can carry several networks (e.g. a router's main and guest
networks). Scan entries on the same frequency whose BSSIDs are in the same block (octets 2 to 5
equal, and the last octet's first hex digit equal) are one radio. An entry whose BSSID doesn't
parse is a radio of its own.

A radio's level is its strongest entry's dBm. Its width and centre are those of its strongest
entry with a known width (between equal levels the wider, then the lower centre). With no width
known, it's a 20 MHz radio on its main channel (the frequency its entries are on, the radio's
primary 20 MHz channel). A width can be up to 6 scans old ([JSON-OUTPUT.md](JSON-OUTPUT.md#events)).

Two kinds of entries are left out: the connected router's networks (`same_router` in `-j`), as
that router is the network being rated, and entries on a frequency that isn't a channel centre the
analyzer knows (`ch` 0). When the Pi isn't connected, only the second kind is left out.

### 2. A radio's strength on a channel

A radio counts as up to two transmitters:

- a 20 MHz one on its main channel, at its level
- for a 40, 80 or 160 MHz radio, a wide one over its whole width, at its level minus the width
  loss: 3, 6 or 9 dB (`10 * log10(width / 20)`, rounded)

Each reaches a channel at its level minus the edge loss. The radio's level `E` on the channel is
the larger of the two, in whole dBm. A radio reaches only channels in its own band.

The edge loss depends on the transmitter's width `W` and on `off`, the distance in MHz between the
channel's centre and the transmitter's, rounded to the nearest 5 MHz (channel 14 is 12 MHz from
channel 13, so 10):

| `off` | Edge loss |
| --- | --- |
| up to `W/2 - 10` (the channel is inside the width) | 0 dB |
| 5, 10 and 15 MHz further | 1, 3 and 7 dB |
| `W/2 + 10` (the first channel wholly outside) | 35 dB |
| beyond that | doesn't reach |

For a 20 MHz transmitter that's 0, 1, 3, 7 and 35 dB at 0, 5, 10, 15 and 20 MHz, and nothing
beyond (after rounding: channel 14 reaches channel 11, 22 MHz away). That's usually four channels
on each side on 2.4 GHz and the next channel on 5 GHz, but not across a gap in the channel table:
144 and 149 are 25 MHz apart. The three steps follow the standard's transmit mask, which at those
offsets puts about 1.4, 3.2 and 6.5 dB less power into a channel's 20 MHz, at every width. The
35 dB is the figure Villegas et al. give for OFDM channels 20 MHz apart.

### 3. Its weight

    weight = clamp(E + 90, 0, 30) / 30

The weight is 0 at -90 dBm or weaker and 1 at -60 dBm or stronger, linear between. `E` is whole,
so a weight is a whole number of thirtieths.

### 4. Its group

On each channel, a radio with a weight above 0 is in one of three groups. The model assumes a
network on the channel can decode a same or cover radio's frames, so the two take turns, each
waiting while the other sends, and that it can't decode an overlap radio's, which only adds noise.

- **same**: the channel is the radio's main channel.
- **cover**: the channel is one of the other 20 MHz channels that make up a wide radio's width: on
  5 GHz any of them, on 2.4 GHz only a 40 MHz radio's secondary channel (the other 20 MHz half of
  its width).
- **overlap**: anything else that reaches the channel: a nearby 2.4 GHz channel, a 2.4 GHz channel
  inside a 40 MHz radio that isn't its secondary, or the first channel outside the radio's width.

A group's load is the sum of its radios' weights: `same_load`, `cover_load` and `overlap_load` in
`-j`.

### 5. The score

    load  = same_load + cover_load + 1.5 * overlap_load
    score = 100 / (1 + load / 1.4)

The overlap factor, 1.5, makes overlap cost more than the same strength on the channel. The half
load, 1.4, is the load that halves the score: one same radio at -60 dBm or stronger is a load
of 1 and scores 58.3.

The loads are added as whole thirtieths, so the result doesn't depend on the order of the scan. The
score is rounded once, half up, to tenths, and that is the score printed and ranked. Only channels
the country (`-c`) allows are scored, but radios on other channels still load the channels they
reach. Each band's best channel follows in [step 6](#6-the-pick).

### 6. The pick

Each band's recommended channel, the pick, follows from the scores by rules. A rule never changes a
score: it decides which channels can be picked. A `channel` line's `pick_rule` in `-j` names the
rule the channel falls under, also in a scan where that rule lets it be picked.

**2.4 GHz.** Only 1, 6 and 11, the channels clear of each other, can be picked. The others have
the rule `not_1_6_11`. The pick is the highest score among them, then the lowest channel. When the
country allows none of them, every channel can be picked.

#### 5 GHz blocks

A channel's block at a width (a channel block, not step 1's address block) is the standard group of
20 MHz channels a network that wide uses. At 20 MHz the block is the channel. A wider block holds
`width / 20` channels, 4 apart, from its start (52-64 at 80 MHz is 52, 56, 60 and 64):

| Width | Blocks start at |
| --- | --- |
| 40 MHz | 36, 44, 52, 60, 100, 108, 116, 124, 132, 140, 149, 157, 165, 173 |
| 80 MHz | 36, 52, 100, 116, 132, 149, 165 |
| 160 MHz | 36, 100, 149 |

A channel can host a width when it is in a block at that width and the country allows every
channel of the block. In CA, 116 and 165 can't host 40 or 80 MHz (120-128 and 169-177 aren't
allowed), and at 160 MHz only 36-64 can be hosted.

#### The 5 GHz pick

The 5 GHz pick is made at one width: the connected router's when it is read, 80 MHz when it isn't,
and a narrower one when no channel that can be picked hosts it.

**The router's width.** The router's 5 GHz radio is the connected router's entries on 5 GHz channels
(`same_router` in `-j`, `ch` not 0) on the frequency of its strongest one (the lower frequency on a
tie). Its width is that of its strongest entry that has one, and a width reused from an earlier scan
([step 1](#1-radios)) counts as read. When that width is 20, 40, 80 or 160 MHz, it is the matched
width. Otherwise (no entry has a width, the scan shows no such entry, or the Pi isn't connected) the
matched width is 80 MHz, assumed. A router seen in only some scans at a width other than 80 MHz can
make the pick change from scan to scan.

**Wide score.** A 5 GHz channel that can host the used width (the matched width, or a smaller one
under No candidate) has a wide score, `wide_score` in `-j`: the lowest score among its block's
channels. A channel that can't host the width has none and can't be picked.

**Radar.** A channel has the rule `radar` when it is a [DFS channel](PLATFORM.md#wi-fi-channels)
(52-144) or its block at the used width holds one (e.g. 36 at 160 MHz), whether or not it can host
the width. Radar channels can be picked only when the router is on radar now, or when nothing else
is left. The router is on radar when its 5 GHz radio's main channel is a DFS channel, or its block
at the width read holds one (with an assumed width only the main channel counts). When the scan
misses the router, a 5 GHz link on a DFS channel decides. The **radar pick** is the best-ranked
channel with the rule that can host the used width. It is reported beside the pick
(`best_5_radar_ch` in `-j`), and is the pick when the pick has the rule.

**A neighbour's secondary.** A radio 40 MHz or wider has a secondary channel: the other channel of
the 40 MHz pair that holds its main channel (40 for a radio on 36, 48 for one on 44). A channel is
a neighbour's secondary when a radio of [step 1](#1-radios), at any level, has it as its
secondary, and the channel has no AP of its own (`aps` 0, which doesn't count the connected
router's entries). 802.11 says a new network shouldn't take as its primary channel an existing
network's secondary 20 MHz channel on which no network beacons. A radio senses traffic on its
secondary channels about 10 dB less sensitively than on its primary, so the neighbour would send
over the new network more often.

**Ranking.** The channels that can host the used width rank by the highest wide score, then not
radar, then not a neighbour's secondary, then the highest score, then the lowest channel. The pick
is the best-ranked one the radar rule allows, and `best_5_score` in `-j` is its wide score.

**No candidate.** When no channel that can be picked hosts the width, the width halves, down to
20 MHz. If there is still none, the search starts again at the matched width with radar allowed.
The width the pick is made at is the used width, `width_5` in `-j`. A band with no channel left
has no pick (null in `-j`).

### Constants

Per release:

| Constant | 3.0.0 |
| --- | --- |
| Weight 0 at | -90 dBm |
| Weight 1 at | -60 dBm |
| Edge loss steps | 1, 3, 7 dB |
| Loss on the first channel wholly outside | 35 dB |
| Width loss, 40, 80 and 160 MHz | 3, 6, 9 dB |
| Overlap factor | 1.5 |
| Half load | 1.4 |
| Width reused for at most | 6 scans |

The `-j` `start` line carries the overlap factor, the half load and `score_model` (2), which
changes when the formula's shape does.

## Worked examples

### Scores

Cycle 0 of [`pi-capture.jsonl`](../tests/fixtures/jsonl/pi-capture.jsonl), country CA. The capture
has no widths, so every radio is 20 MHz. The Pi is connected on channel 5, and its router's two
networks there are left out. The capture's own `channel` lines hold its schema 1 (2.x) scores, and
`scripts/rescore.sh` prints the scores worked out here beside them.

**Channel 6** (2437 MHz) has no AP of its own. The radio on channel 5 at -73 dBm is 5 MHz away.
Channels 1 and 11 are 25 MHz away, so their radios don't reach it.

    E       = -73 - 1 = -74 dBm
    weight  = (-74 + 90) / 30 = 16/30          overlap
    load    = 1.5 * 16/30 = 0.8
    score   = 100 / (1 + 0.8 / 1.4) = 63.64    -> 63.6

**Channel 161** (5805 MHz) has two entries, at -59 and -60 dBm, with BSSIDs ending `:2b` and `:2f`:
one block, so one radio at -59 dBm. The radio on channel 157 at -88 dBm is 20 MHz away, at
-88 - 35 = -123 dBm, so its weight is 0.

    E       = -59 dBm
    weight  = clamp(-59 + 90, 0, 30) / 30 = 1  same
    load    = 1
    score   = 100 / (1 + 1 / 1.4) = 58.33      -> 58.3

### The pick

Cycle 2 of [`pick-cycles.jsonl`](../tests/fixtures/jsonl/pick-cycles.jsonl), country CA. The Pi
isn't connected, so the width is 80 MHz, assumed. Two 80 MHz radios span 36-48 (centre 5210 MHz):
one on 36 at -85 dBm and one on 44 at -70 dBm. After the 6 dB width loss their wide transmitters
are at -91 and -76 dBm, so only the second covers the block, at 14/30, and the first adds only its
20 MHz weight of 5/30 on 36.

    36   same 5/30 + cover 14/30   load 0.633   score 68.9
    40   cover 14/30               load 0.467   score 75.0
    44   same 20/30                load 0.667   score 67.7
    48   cover 14/30               load 0.467   score 75.0

The block's wide score is its lowest score, 67.7, and all four channels have it. No other block
that can be picked does better: 149-161 has 58.3 from a radio on 157, 116 and 165 can't host
80 MHz, and the DFS blocks have the `radar` rule. 40 is the secondary of the radio on 36 and 48 that
of the radio on 44, and neither has an AP, so both are passed over despite the best scores. 36
beats 44 by its own score, 68.9 to 67.7. The radar pick is 52: 52-64, 100-112 and 132-144 all have
100.0, and 52 is the lowest. The log line reads:

    Analysis complete: Best 2.4GHz=ch1 (score=100.0), Best 5GHz=ch36 at 80 MHz assumed (score=67.7), radar ch52 (score=100.0)

## What the score doesn't track

- Airtime, throughput, collisions and retransmissions: how busy each AP is, and the Pi's own
  traffic. A radio counts by its signal alone.
- The AP's own reported load (`stations` and `utilization` in `-j`).
- Bluetooth, microwave ovens and other non-Wi-Fi noise.
- APs a scan missed, and conditions at the router.
- Widths that couldn't be read or reused.
- Which networks share a radio, beyond their address block: one radio's networks in different
  blocks count more than once, and two APs of one make in one block on the same frequency count
  once.
- Earlier scans: each scan is scored and picked on its own, except that a width can be reused from
  one.
- Wider channels: the pick matches the router's width, and no width is recommended (#46).

## Rebuilding a score

Put a `channel` line's loads into [the formula](#5-the-score), with the `start` line's
`overlap_factor` and `half_load` in place of 1.5 and 1.4. In
[`model-cycle.jsonl`](../tests/fixtures/jsonl/model-cycle.jsonl) `start` has 1.5 and 1.4, and
channel 44 has `same_load` 0.5000, `cover_load` 0.8000 and `overlap_load` 0.5000. So
`load = 0.5 + 0.8 + 1.5 * 0.5 = 2.05`, and `100 / (1 + 2.05 / 1.4) = 40.58`, where the line's
`score` is 40.6 ([how close it must be](JSON-OUTPUT.md#events)).

## Re-scoring a capture

To check the worked examples, run `scripts/rescore.sh` on `tests/fixtures/jsonl/pi-capture.jsonl`
and on `tests/fixtures/jsonl/pick-cycles.jsonl` ([usage](../README.md#re-scoring-a-capture)).

## Changes

What the score measures, the model's steps and the pick rules change only in a major release
([Versioning](../README.md#versioning)). A minor release may change a value under
[Constants](#constants), with a `Changed` entry in the changelog and a new column there.

The UI repeats the formula and the pick rules, and its check against `dev` compares only the
schema. Update the UI with any change to them (its README, "Analyzer versions").
