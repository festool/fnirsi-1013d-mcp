# CAN FD eye: colour-graded rendering (branch canfd-render)

Status: implemented and host-tested; nothing benched on the panel. No protocol minor step: one reserved CFG byte (62)
carries the display style, so firmware from before this branch ignores it and answers 0.

## 1. Old pipeline (kept as "Classic")

- Fold (`eye_core.c run_fold`): one map cell +1 per sample, in each copy of the 2-UI view (-1 / 0 / +1 UI
  placements). Map 364 x 200 u16 (182 columns per UI, 20 mV rows at the default range); `map_max` in RESULT.
- Render (`eye_render`): brightness sqrt(count / map_max) into a 255-entry heat palette (0.15 .. 1), every cell
  painted as a 2 x 2 pixel block (empty cells black), grid and guides drawn over the map afterwards.
- Effect: sparse dots at 2-8 Mb/s (2.5-10 samples per UI at the 50 MS/s rate needed for the record length), rails
  striped horizontally, a single hit about as bright as the core.
- Python `render_png` drew the usable sample-point window as a 4-px green bar on the threshold line.

## 2. Graded (new default)

- **Measured samples only** (owner decision): Graded folds one map cell per sample, the same map as Classic, cell for
  cell (tested); what changes is the painting (tone, palette, glow, guides). Nothing is drawn between samples unless
  Lines is chosen.
- **Trace** (setup row Trace, MCP `interp`): **Glow** (default), **Dots**, **Lines**.
  - Glow (display only; kernel changed in fw 0.4.10, section 15): each cell is painted with the kernel H [1 6 1] / 8 x V [1 2 1] / 4
    of the map, rounded to nearest, a measured cell at least 1 (up to fw 0.4.9: [1 2 1] x [1 2 1] / 16 rounded up). Cells
    lit are the measured ones and the neighbours the weights lift to step 1 (tested in C and Python against an independent
    sum: always within the 3 x 3 dilation of the measured cells, none between samples), a single hit is a faint spot of its
    own cell at step 1, overlaps grade up on the log
    scale. It fills the 20 mV rows the 40 mV codes skip and the 1-4 columns between samples at 40 samples per UI. The
    mask hit colour stays on measured cells (a sample's glow inside the mask keeps its palette colour). It replaces the
    vertical [1 2 1] / 4 spread of the previous step (bit 3 now means "no glow").
  - Dots: each measured cell alone (striped rails at 1 V/div: the 40 mV code step).
  - Lines: see below; drawn, not measured.
  - Why Glow as default: `classic_dots_glow_lines.png` (2 / 5 / 8 Mb/s and the late-ACK case, same seeded captures,
    one fixed top) and `glow_vs_dots_zoom.png`: Glow gives continuous rails and edges without a cell between samples;
    the late-ACK stubs stay faint isolated spots (Lines turned them into strokes). Muse's 2 x 2 bilinear / 3 x 3
    Gaussian and 0.7-1 cell vertical sigma: the binomial 3 x 3 has sigma 0.71 cell each way; a sub-cell bilinear
    splat would need the sample's fractional position, which the u16 map does not keep. Log tone mapping kept.
- **Lines** (optional, Trace row / `interp="lines"`, bit 6): consecutive samples of a run are joined with an integer
  DDA line (minor-axis cell q_k = floor((2ka + n) / (2n))); every crossed cell gets +1, the start cell excluded so a
  sample is counted once; the first sample of a run is a dot; rows beyond the map clamp to just outside it (the
  "vectors" model of digital persistence scopes). The cells between samples are drawn, not measured. Counters, mask
  hits, limit hits, eye height / width, TIE and the sample-point window are computed from the samples: identical in
  every mode (tested); only `map.max` differs with lines.
- **Tone**: log2 in Q8 (CLZ plus a 64-entry table) of count against a top value = the 99.5th percentile of lit cells
  (128-bin histogram over log2), capped at `map_max`. One hit maps to step 1, the top to step `EYE_LEVELS` (32,
  compile-time constant). Bit 2 LINEAR uses count / top instead.
- **Palette**: 32 steps from a 256-entry RGB565 table; heat (Keysight-like: dark blue, cyan, green, yellow, red, white
  core), green phosphor, teal (black, teal, cyan, green, lime, white top). Luma and value are monotonic (tested). Red
  shades are not used for anything but the heat core; mask hits are magenta `0xF81F`.
- **Vertical spread**: replaced by Glow (the vertical-only spread left the column gaps and made the rails three rows
  thick; compared in the previous step; now superseded by `classic_dots_glow_lines.png`).
- **Order**: dim grid, dotted guides, traces (empty cells left untouched, so the guides stay visible under the
  traffic), mask outline, legend, numbers.
- **Guides** (labels on the right edge, all from the configured values): `Dom` (band hi; CH2 low side), `Th`
  (threshold, grey dotted), `Rec` (band lo), `Mask a-b V` (mask extent), `SP nn%` full-height dotted, the usable
  sample-point window as a bracket near the bottom, `0 UI` / `1 UI` ticks, a density legend `1 .. N hits`.
  No standard is named on the screen. **Caveat**: the voltage defaults come from a TI transceiver datasheet via a
  research note and are not checked against ISO 11898-2.
- **Mask**: amber outline, empty cells inside it filled dim amber (`0x2100`); lit cells inside it magenta while
  `mask_hits > 0`; outline red with hits (Classic: yellow / red as before).

## 3. Settings (CFG byte 62, mask bit 9 PERSIST)

| Bits | Meaning |
|---|---|
| 0-1 | palette 0 heat, 1 green, 2 teal (3 rejected, E_BAD_ARG detail 62) |
| 2 | linear intensity |
| 3 | no glow (Graded: Dots; Lines sets it too) |
| 4 | Classic render |
| 5 | no decision guides (Graded) |
| 6 | lines between samples (Graded; off by default = dots). The map is cleared (effect MAP_CLEARED, counters kept) only when the fold changes: Graded lines on / off, or Classic with bit 6 set; Classic <-> Graded dots keep the map |
| 7 | reserved 0 (E_BAD_ARG detail 62) |

0 = Graded heat, log, Glow, guides on in the byte itself; **the defaults (eye_cfg_defaults, Eye defaults, EyeConfig.defaults) have bit 5 SET = guides off** (owner decision, ui-restyle v6; before it the default byte was 0). Saved with the core settings since fw 0.4.8 (section 13), so a boot starts as the last session ended. Trace is three values in two bits: Glow
0, Dots bit 3, Lines bits 6 + 3 (bit 6 alone, lines with glow, is accepted and described as lines). Touch: setup rows
"Display" (Graded heat / green / teal, Classic), "Guides" (On / Off) and "Trace" (Dots -> Glow -> Lines), all through
`pc_eye_cfg_apply`; the info under the right column is one line now to make room. MCP:
`scope_canfd_eye_config(render, palette, intensity, interp=glow|dots|lines, guides)`, echoed in the config;
`scope_canfd_eye_image` paints in the configured mode, pixel for pixel as the C renderer (test).

## 4. Persistence

Unchanged: 1 / 5 / 20 s first-order decay with dither, or infinite (cumulative, saturating at 65535). The log tone map
with a percentile top keeps a decaying map's contrast stable. Lines put more counts into the map per capture
(lit cells 1.1-2.1x), which shortens the time to saturation in infinite mode; saturation is tested (no u16 overflow).

## 5. Cost (host x86, -O2; ARM to bench via `pass_ms`)

| | Classic | Graded |
|---|---|---|
| fold per capture, 2M / 5M | 80 / 104 us | dots / glow as Classic; lines 153 / 190 us |
| render per frame | 43 us | dots 83 us, glow 136 us, + 31 us percentile |

Estimate on the F1C100s (about 50-70x the host): Classic 2-3 ms, Graded Glow about 7-10 ms per frame plus 1.5-2 ms
for the percentile; fold as Classic (lines about 3 ms per capture), against a UI pass of 30-60 ms. `eye_core.o` text 19,696 B (GCC10 -O3).

## 6. Real-device observations explained

- Thick green line at the threshold in the MCP image: the 4-px usable-SP bar of the Python renderer, now a thin bracket.
- Horizontal banding of the rails: 40 mV ADC codes on 20 mV rows (section 2, vertical spread).
- About 7 % of captures used at 5 Mb/s: the record (about 80 us) is shorter than a 64-byte data phase (110 us or more),
  so most captures lack a started-and-ended data run. Suggestions only, not done: fold partial data runs, a longer
  record or a lower sample rate, a trigger on BRS.

- **ACK edge filter (0.4.14, section 19) removed one cause of the pillar, not the one left on the owner's bus; the remaining pillar and the TIE outlier were the record-start stale word (0.4.15, section 20).** The ACK edge is real and the filter right for it (on the 2M pillar captures: margin 19 % -> 61 %), but the ACK was not the whole story: the same -0.15 UI signature (-65 .. -80 ns) also came from the first edge of a record. Short dark strokes right of the crossing, rising from the recessive rail to about 0.5-0.7 V and stopping (5 Mb/s, Short dark strokes right of the crossing, rising from the recessive rail to about 0.5-0.7 V and stopping (5 Mb/s,
  `features-render/current`). Not a DDA or phase-wrap bug: they are measured samples of a run's **last edge**, drawn
  joined by the lines. A run is folded from its first to its last grid edge, up to that edge's threshold crossing
  (`run_fold` s1 = floor(e[i1].t)), so of the last edge only the part below the threshold (0.7 V, hysteresis below)
  is folded. When that edge is not a data bit edge but the ACK edge after the CRC delimiter (driven by the receivers
  on their nominal timing behind the loop delay), it is off the data grid and still accepted when within T / 5
  (`EYE_TOL_DIV`), so its stub lands 0.05-0.2 UI from the crossing. Evidence: the real result shows TIE rms 1.7 ns
  but pk-pk 45.9 ns (0.23 UI), a few outlier edges. Reproduced in the simulator (new `CanFdSignal.ack_delay_ns`,
  scenario `data_5M_late_ack`): `hatch_ack_repro.png` (Classic / Graded dots / Graded lines / both with each run's
  last edge left out, same seeded captures, one fixed top): with the ACK 0-250 ns late the lines show the strokes,
  dots show a few faint cells, and leaving the last edge out removes them; TIE pk-pk goes 23 -> 79 ns. In dots mode
  the stroke is one or two measured cells per frame (5 ns per sample on a 6-15 ns edge); the line between them was
  drawn. Not changed (judgement): those samples also enter the mask test and TIE; in the simulation they give a few
  mask hits (late ACK at 5M: 2, the 8M case where the delimiter happens to fit the grid: 4). Proposed: end a data
  run at the last edge whose residual is under T / 10, or at the CRC delimiter; or fold a run only up to the sample
  before its last edge's transition starts.
  Done in 0.4.14 as the combination of both ends of that proposal (last edge with something after it, or a residual over
  T / 10): section 19. Simulator scenario `data_5M_late_ack` was named here but missing from `SCENARIOS`; added in 0.4.14.

## 7. Other fixes

- "No edges" shows only before the first tested waveform or after 32 captures in a row without edges
  (`EYE_NOEDGE_CAPS`); Graded shows grey "Accumulating..." while waiting.
- CTRL slot "Eye setup": its rate label followed only view changes and stayed "2M"; it now redraws when the shown
  phase's bit rate changes (`ui_eye_ctrl_key`).

## 8. Not done

- True 1-px traces (needs a 728 x 400 map), Bayer and fold-time dither, 3 x 3 Gaussian smoothing (only the vertical
  spread), gamma 0.6 and segment-length normalisation (against the vectors model), half-life decay, a blue-grey
  background, narrowing the right button column, 128 steps on the scope (compile-time `EYE_LEVELS`; 128 shown in the
  PNG comparison only).
- Labels: no label is dropped. All of `Dom` / `Th` / `Rec` / `Mask` stand right-aligned in the right margin (phase
  1.2-1.5 UI, the middle of the next bit, clear of the traces): each level label just above its line, labels closer
  than a text line (14 px; levels under about 140 mV apart) pushed down in screen order, the mask label one line
  under the lowest, or one line above the highest when it would reach the SP / UI labels (`ui_eye_label_ys`, mirrored
  by `canfd_eye.label_ys`). The mask label used to sit right of the outline, where it met the next bit's crossing on
  the panel at 5 Mb/s (owner screenshot). Tests: the stack cases (C and Python), and in the 2 / 5 / 8 Mb/s
  simulations no lit cell under any right-margin label and no two labels overlapping (font_2 widths: "Mask
  0.40-1.00V" 93 px, "Dom 0.90V" 60 px); the SP label can still meet `0 UI` / `1 UI` with a sample point within about
  0.15 UI of a bit boundary. The SP line is broken over the mask's vertical extent so mask hits stay readable.
- LUT and dither: `lut_dither_fixed_norm.png` (one fixed log top of 1000 hits for every image, 2 / 5 / 8 Mb/s,
  32 / 64 / 128 steps with and without a 4x4 Bayer dither): at the panel's 2 x 2 px cells the step counts are hard
  to tell apart and the dither adds grain on the rails; 32 steps kept (owner), dither not shipped.
- Not done: freeze / hold of the auto top (Pause already freezes the map and so the top), a mode tag on the screen
  (the legend shows only in Graded), black halos behind labels, short stubs instead of full-width level lines.

- Guide layout proposals (muse, not applied; to decide after a look at the panel): voltage guides as short stubs
  either side of the mask instead of full width, value-only labels (0.9 / 0.7 / 0.5 V) in the left margin, the SP label
  in the top tick area, a guide on / off bit (would be CFG 62 bit 5, default on). The threshold and the `Th` guide are
  already one line.
- Persistence: the existing decay is time based (first-order, time constant tau = 1 / 5 / 20 s, half-life tau ln 2)
  and acts on the display map only; counters, mask hits and the verdict accumulate separately.
- Gamma: offline comparison only (`gamma_0.6_1.0_1.3.png`, I = t^g on the log step t in 0 .. 1): g 0.6 lifts the 1-2
  hit cells and flattens the core to red, g 1.3 pushes them toward the background; g 1.0 (shipped) keeps the core
  readable.

- Kept against later suggestions: 32 steps (owner: 16-32 steps; 128 only in `lut_32_64_128.png`); time-based decay
  rather than per-capture factors (a per-capture factor of 0.98-0.995 would fade faster when the capture rate rises,
  for example 5 vs 20 captures per second gives a 4x shorter half-life); no hysteresis on the p99.5 top (recomputed per
  frame in 1/8-octave bins; flicker under decay to be watched on the panel); switching Classic clears the map (the
  Graded map holds line cells, so sharing it would make Classic differ from the old picture).
- Lines never span a gap: they join consecutive samples of one bit run only; the first sample of a run is a dot; a
  phase wrap continues the line into the next UI copy (no diagonal across the view). The [1 2 1] / 4 spread has a
  vertical sigma of 0.71 rows.

## 9. To check on the panel

Dots (default) readability at 5M / 8M (sparser than lines; persistence fills it), the Trace row,
`pass_ms` with Graded at 5M and 8M, readability of faint steps and labels, legend placement against the numbers,
the Display row, the CTRL label following a host rate change, "Accumulating..." vs "No edges".

Tests: `host_tests/test_eye.c` (Classic golden hash = old code, step / log / saturation / line cells, results
identical in both modes), `host_tests/test_ui.c`, `mcp/tests/test_canfd_eye.py` (C = Python pixels). Comparison PNGs:
`work/p4_eye_png_new/` (per scenario `*_compare.png`: Classic, Graded Dots, Glow, Lines, Glow teal, Glow green,
128 steps, linear (Dots / Glow / Lines in this order); `classic_dots_glow_lines.png`; `glow_vs_dots_zoom.png`; `hatch_ack_repro.png`; `ab_classic_graded_2M_5M_8M.png` the same seeded captures
folded as Classic, Graded dots and Graded lines with waveforms, captures, p99.5 top and map max in the captions; `lut_32_64_128.png` the same map
and top at 32 / 64 / 128 steps; `gamma_0.6_1.0_1.3.png`).

## 10. Auto setup (owner request; on by default, not benched)

A start from off (EYE_CTRL start, CTRL > Display > CAN FD eye, the eye screen's Start) sets the scope up for the eye
and measures the bus levels, so the eye shows without setting the time base, record and threshold by hand. Before
the bench it stays switchable: setup page row **Auto setup** (On (at start) / Off) and MCP
`scope_canfd_eye_config(auto_setup=...)`; what it did shows on the screen and in the CFG.

**Wire** (no protocol minor): CFG byte 53 flags bit 1 = Auto setup **off** (0 = on, the default; set under mask bit 9
PERSIST, clears nothing; bit 0 stop-on-fail stays under 10 CRITERION; other bits E_BAD_ARG 53). Byte 63 (was
reserved 0) = status, read only (a request's byte 63 is ignored): 0x01 PRESET applied at the last start, 0x02
MEASURING, 0x04 LEVELS set, 0x08 NO_SIGNAL, 0x10 MASK_WARN, 0x20 TRIGGER level set, 0x40 CANCELLED (levels set by
hand while measuring). A firmware before 0.4.5 answers 0 there and refuses bit 1 with detail 53.

**P1 preset** (`pc_eye_auto_preset`, one path for host and touch through `pc_eye_ctrl`; a resume does not apply
it): a pending host single abandoned, filter off (the longest record needs the 8-bit layout), trigger total 16382 and
pretrigger 1500 (fw 0.4.9: follows the nominal rate, section 14), trigger mode **Auto** (records keep coming with no traffic or a wrong level: the eye aligns on its
own recovered clock, not on the trigger), source CH1 rising (diff and CH1: CANH rises into dominant) or CH2 falling
(probe CH2: CANL falls), time/div index 28 (500 ns/div) at 200 MS/s (divider 0), RUN. The trigger level is left for P2.

**P2 levels** (`eye_core.c`, pure functions, Python mirror bit-exact through `eye_cli`): every capture while MEASURING
builds a 512-bin histogram of the probe's mV (16 mV bins from -2048 mV) and a 256-bin histogram of the trigger
channel's codes. `eye_two_levels`: window sums over 5 bins, the larger peak, the second one maximising window x
distance^2 at least 300 mV (19 bins; trigger: 8 codes) away, holding >= 1/32 of the samples, with a valley (the lowest
window between them at most half the second); each level = the centroid of the 9 bins around its peak. Recessive /
dominant then give (`eye_auto_levels`): threshold midway (50 % of the swing), hysteresis 10 % of the swing (20 .. 2000
mV), band = threshold +- 10 %, range half a swing (fw 0.4.11: at least 300 mV) beyond each level rounded out to 100 mV, unless it was set by hand (section 16); the trigger level midway
between the trigger channel's two codes (`eye_view` writes it after the fold, `PC_TRG_LEVEL`). The capture that finds
the levels clears the map and the counters and is folded with them. The mask is kept (a user keep-out region): MASK_WARN
when it, with its margin, comes within 10 % of the swing of either level. No two levels: NO_SIGNAL after 8 captures,
measuring ends after 64 with the levels left as they were. Setting levels, range, probe or defaults by hand while
measuring ends it (CANCELLED).

**Screen**: one line under the counters: "Auto setup: 200 MS/s, 16k record, Auto trigger; measuring bus levels..."
(grey), "Auto setup: Th 1.05 V, hyst 0.21 V, trigger set" (grey), "...; mask does not fit the levels" / "no signal
yet: two bus levels not found" / "no signal found; levels left as set" (amber), "levels set by hand" (grey).

**MCP**: `scope_canfd_eye_control(start)` answers `auto_setup` {enabled, status bits and text, changed: trigger
source / edge / mode / pretrigger / total, sample rate, filter, run state as [before, after]} and a caveat listing
them; results carry `config.auto_status` with caveats for NO_SIGNAL and MASK_WARN. `scope_capture` while the eye view
shows in RUN restores RUN after its single (a host single ends in STOP, and the eye folds only in RUN).

**Comparison PNGs** (`work/p4_eye_png_new/auto_setup_*.png`, the same seeded captures, data phase 2 Mb/s at 5 ns;
left as set, right after Auto setup; `auto_setup_summary.json`; generator `/tmp/eyecmp/auto.py`):
`wrong_threshold` (1.0 V bus, Th 1.20 V by hand: no edges, nothing folds -> Th 0.50 V, 12 waveforms, eye 0.96 V;
mask warned), `weak_bus_1V` (defaults Th 0.70 V on a 1.0 V bus -> Th 0.50 V; the default mask 0.40-1.00 V reaches the
dominant level either way: MASK_WARN), `reflection_ringing` (1.8 V bus, 45 % ringing: Th 0.70 -> 0.90 V, hysteresis
0.18 V, TIE RMS 3.7 -> 1.8 ns, range fitted to the ringing).

**P3 data rate** (fw 0.4.6, `eye_rate_add` / `eye_rate_pick` / `auto_rate_step`, Python mirror bit-exact; no protocol
minor): after the levels are set MEASURING stays on (with LEVELS) while the following captures are read for the data
rate. Per capture, the intervals between consecutive edges of a segment (segments end at an idle gap of more than 8
nominal bits) that are not on the nominal grid (`eye_compatible` with the nominal bit, k <= 10) and at least 100 ns long
count as the data phase's (a few at the phase boundary are not and cost the fit). For each standard rate above the nominal
one {1, 2, 4, 5, 8 Mb/s} the accumulator keeps n1 (intervals within a fifth of one bit), nfit (within a fifth of k bits,
k <= 5), sum of k and sum of the intervals (bit = sum / k). The estimate is the highest rate with n1 >= max(8, total / 8)
and nfit >= 3/4 of the total, once the total reaches 64; its measured bit must lie within 5 % of the standard one,
otherwise no rate (status 0x80, reason "unusual"). The nominal rate is not measured. Give up: 128 captures without 64
intervals (reason "few": classic CAN, idle bus), or 512 intervals without a passing rate. Outcomes:
estimate = configured: measuring ends, nothing changes (the line reads "(auto)" or "(checked)"); differs and the rate
was not set by hand: `data_bps` is written, map and counters cleared, the line reads "data 8M (auto)"; differs and set by
hand: kept, status 0x80 ("bus rate differs"). "Set by hand" = a RATES change that moved `data_bps` (host SET_CFG, touch preset or setup row; `eye_cfg.rate_hand`, not on
the wire, kept across starts, cleared by the defaults and at boot; a rate that auto setup wrote does not set it, so a
later bus change is followed again); a hand-set rate while MEASURING ends the measuring (0x40 CANCELLED). Status 0x80 is cleared by a hand-set rate or the defaults.

Simulator (Python engine on synthetic traffic, ringing, jitter, noise, up to 2 % rate error, glitches, ACK delay): the
estimate settles in 1-5 captures for 1 / 2 / 4 / 5 / 8 Mb/s, including from a wrong configured rate; 3 Mb/s, 6.67 Mb/s,
10 Mb/s and an 8 Mb/s bus 6 % off give 0x80 "unusual"; classic CAN gives "few" at 128 captures. Limits: the estimate reads edge intervals (interpolated to a fraction of a sample), not bits, so it does not need the eye to be open; the eye itself stays limited by the ADC (8 bit, about 30 MHz bandwidth, 200 MS/s). The estimate needs data-phase traffic: a bus with only classic CAN frames or a very sparse bus
gives "no data phase seen, kept". The standard rates are the five above; a bus at another rate (3 Mb/s, 10 Mb/s) is
refused, not rounded.

**Persistence**: implemented in fw 0.4.8, section 13 (the research notes that were here are folded into it).

## 12. Auto setup centres the mask and shows the data phase (owner request after the fw 0.4.6 bench, fw 0.4.7; not benched)

> **fw 0.4.16 (section 21): the default mask is now ISO Fixed, an absolute 0.5 .. 0.9 V window that Auto setup does not move. The behaviour described in this section is kept as the `Auto-Track` reference mode (`mask_mode` auto_track, shown REL / REF), no longer the default.**

**Bench finding** (fw 0.4.6 on the real scope, 8 Mb/s BRS bus, rails 0.1 / 0.8 / 1.9 / 2.3 V): Auto set data 8M and a threshold of
1.20 V, the eye was wide open, yet 293 of 294 waveforms FAILED (5282 mask hits): the mask stayed at the default centre 700 mV /
half height 300 mV (0.4 .. 1.0 V), on the bus's 0.8 V middle rail. And the nominal-phase eye stayed empty (0 / 0 after 389
captures) because the phase stayed nominal on a bus whose frames switch to the data rate.

**Mask**: when Auto setup sets the levels (`eye_auto_levels`) a mask that was not set by hand follows them: centre = the
threshold (midway between the rails), half height = 15 % of the swing (`EYE_AUTO_MASK_HH_PCT`; at least 10 mV, at most
5000 mV; the old 300 mV is 15 % of a 2 V swing), shape, margin, width and corner untouched. This bus: threshold 1.20 V, swing
2.2 V, half height 330 mV: mask 0.87 .. 1.53 V, clear of both the 0.8 V and the 1.9 V rail by arithmetic (the simulator has two levels only:
there mask_hits stay 0 and the verdict is PASS; the four-rail bus itself is to be checked on the bench). "Set by hand" is CFG flags bit 2 (read only on the wire, so the
simulator, the host and the touch page see the same state): a MASK request that moves the centre or half height away from
the probe's defaults sets it, a request back at the defaults (or the probe step, which carries them) clears it, the same
values again change nothing, DEFAULTS clear it. With it set, Auto setup keeps the mask and only warns (MASK_WARN). Every start
measures again, so a mask Auto set follows the next bus too; Defaults then a start centres it again. The screen's note adds
", mask auto" (nothing when the mask is off or by hand; the setup page's Mask row shows "(hand)" as with the preset values).

**Phase**: once the data rate is confirmed (the estimate equals the configured rate, or Auto wrote it) and data_bps >
nominal_bps, the phase becomes data unless it was chosen by hand (flags bit 3: a PHASE request that changes it without RATES
in the same request, because the setup page's rate row switches to nominal itself when there is no data phase; DEFAULTS
clear it). The map and counters start again with the change; the note adds ", phase data". A failed estimate (no standard
rate, too few data edges, a hand-set rate that differs) or no signal keeps the phase. The estimate already proves data-phase
traffic (64 intervals off the nominal grid), so the data phase has something to show.

**Why the nominal eye is nearly empty on a BRS bus** (code, `segment` in eye_core.c): in a frame that switches to the data rate
only the edges before the first data-only interval and after the last one count as nominal, and a nominal run needs 3 edges
on the grid; the part before needs `started` (an idle gap of more than 8 nominal bits, 16 us at 500 kb/s, in front of the
first edge), which the Auto preset's 1500-sample pretrigger (7.5 us) can never show, and the part after (ACK, EOF) has too few
edges. A bus with classic frames (all at the nominal rate) fills it. To change that, the pretrigger has to cover 8
nominal bits (3200 samples at 500 kb/s); done in fw 0.4.9, section 14.

Tests: `test_eye.c` `test_auto_hand_marks` (marks, mask following, engine), `test_auto_levels` (mask), `test_auto_rate` (phase
flip, kept by hand); `test_ui.c` (note texts, 88-character combinations); `test_session.c` (flags 2 / 3 over the wire);
`mcp/tests` (merge like C, C = Python for the three flag cases, simulator: mask / phase follow, kept by hand, defaults, tools).

## 13. Settings persistence (owner approval 2026-12-20, fw 0.4.8; not benched)

**What**: the core CAN FD eye settings are saved with the scope's settings at power-off and restored at boot, in the three
words of the SD settings record (sector 709) that nothing used. No wire change (proto stays 1.37, GET_CFG and SET_CFG as
before), no change to the record's version.

**Free words, checked again** (grep `settingsworkbuffer[` over firmware/scope, the FPGA block writes 192..203, the words
207..223 and 224..255 have owners): **204, 205, 206** are written by nothing, not even with a retired-slot zero; the
records of 2026-10-18..22 and the bench card of 11-04 hold 0 there (`test_settings.c`). Other legacy blocks have unused
slots too (for example the cursor and measurement blocks), which were left alone: they are 1.00o5's layout and the record
check reads some of their neighbours.

**Layout** (`eye_persist_pack` / `eye_persist_restore` in eye_core.c; every word has its own marker in bits 15..12, 0 in
a record that never held it):

| word | bits | content |
|---|---|---|
| 204 | 15..12 marker 0xE | 11..9 nominal rate index (125 / 250 / 500 kb/s, 1 / 2 Mb/s; 7 = not storable), 8..5 data rate index (0 = classic, 1, 2, 3, 4, 5, 6, 8, 10 Mb/s; 15 = not storable), 4 phase = data, 3..2 probe, 1 clock fixed, 0 `rate_hand` |
| 205 | 15..12 marker 0xD | 11..5 display byte (CFG byte 62: palette, intensity, glow, Classic, guides, lines), 4 phase by hand (flags bit 3), 3 stop on fail, 2 Auto setup off, 1..0 persistence |
| 206 | 15..12 marker 0xC | 11..6 nominal sample point, 5..0 data sample point: 100 + 25 n pm (n 0..34), 63 = the preset of the rates |

**Priorities** (48 bits cannot hold the 64-byte CFG): first what the user chose at the setup page and what Auto cannot
re-measure (rates, probe, clock, phase, display, Auto off, stop on fail, persistence), then the two "set by hand" items that
a restart would silently undo (the data rate by hand, the sample points). Not stored, with the reason: levels, range,
hysteresis, band and the mask centre / half height (Auto setup measures them at every start; with Auto off they return to
the probe's defaults), mask shape, width, corner, margin, limits, criterion, fail limit, test waveforms, tolerance
(rarely changed, only by MCP; they return to the defaults / the preset), the mask-by-hand mark (the mask is not stored, so
the mark would point at nothing). Rates outside the tables (only reachable through MCP, for example 83.3 kb/s or 3.3
Mb/s) are not stored: both rates come back as the defaults, with the phase.

**Sample points by hand**: the word keeps a value only where it differs from the preset of the rates in force (the same
"differs from the preset" rule as flags and the setup page's `(hand)`); 63 = follow the preset. A value is stored in
25 pm steps (what the touch page makes; an MCP value is rounded, 712 comes back as 700). After a restore
`eye_preset_hand` therefore reports exactly the items that were by hand.

**Data rate and Auto**: `rate_hand` is stored as it was: Auto's own `data_bps` and the default are 0, so after a boot the
restored rate is "a value Auto wrote": the next start estimates again and follows the bus (a 5 Mb/s bus after an 8 Mb/s
session just works). Only a rate the user chose (setup page, MCP `data_bps`) is stored as manual and stays manual.

**Restore** (`eye_view_settings_restore`, from `pc_ui_fix_settings` in the boot after the record was applied): start from
the defaults of the stored probe; each word is used only with its marker, each field only in range (probe 0..2, rate indexes
inside the tables, data >= nominal, phase data only with a data phase, palette < 3, sample point code 0..34 or 63); a bad
field leaves that item at its default (a bad nominal or data index gives both rates and the phase at the defaults, a bad
word 205 gives display / persistence / flags at the defaults and leaves 204 and 206 alone). The preset of the restored
rates is applied first, the hand sample points over it. A set that does not pass `eye_cfg_check` (a sample point the
mask does not fit around) goes back to the preset's points, and if that fails too to the defaults. The result is always
a valid configuration (tested with 20000 random word triples).

**Record check**: the words are **not** in `srec_check_fields` (a bad new word must not reject the whole record and reset
every setting: with the record check, the first bad word would have turned all settings to defaults, as on 2026-11-04).
They are inside words 2..223, so the "changed since the last save" CRC (`pc_diag.c`, GET_HEALTH) sees an eye change; the
life record (224..255), the calibration centres and every other word are written exactly as before (`test_settings.c`:
after the save the other words are equal, any value in the three words leaves the record valid).

**Old and new firmware**: an older firmware (the same record version) does not read words 204..206 and does not write
them either: `scope_save_config_data` builds on the buffer it loaded, so the words survive its saves (and `pc_diag_boot`'s
boot write). A firmware older than this one loading a record with the words works as before; a new firmware loading an old
record (words 0) gives the defaults.

**Save path**: `scope_save_config_data` calls `pc_glue_eye_setting_words` (one snapshot of the configuration, no
initialisation of the engine and no waiting in the power-off interrupt: before the eye was first used the restored copy
is packed, so the words are written as they were read). That function is also what the dirty evaluation and the
settings-not-valid path (`scope_reset_config_data` then `scope_save_config_data` into the buffer only) call; the
power-off interrupt's rules are unchanged (no save before `scope_settings_ready`, a rejected record is kept until a
setting changes). The write is the same single sector write with the checksum over words 2..255 recomputed.
A torn read (the main loop in the middle of `eye_set_cfg` at the moment of the interrupt) can pack a mixed
configuration; every field is range checked on restore, so the worst case is a default item.
"Restore default settings" in the Settings screen (`pc_glue_settings_defaults`) now also puts the eye's configuration
back to the defaults (it stayed untouched so far because nothing was saved).

**Visible effects**: after a boot the setup page shows the saved rates, probe, clock, phase, display, Auto and
stop-on-fail; `scope_canfd_eye_config` (GET_CFG) answers them; Eye defaults, then power off, saves the defaults.

**Limits and risks**: saves only at power-off (a crash or pulled battery loses the session's changes); levels and the
hand mask are lost (above); a stored hand data rate hides a bus change on purpose (it is a manual choice: Eye defaults
clears it); the three words cannot be extended without taking more legacy slots; a second firmware that uses 204..206 for
something else would read ours as its own (none exists in this repository).

**Tests**: `test_eye.c` `test_persist` (defaults, every rate pair x phase x probe, hand rate / Auto rate, flags, display
byte, sample points exact / rounded / not fitting / following the preset, off-table rates, each marker missing, each field out of range,
20000 random triples always valid); `test_settings.c` `test_eye_words` (on the real records of 10-18..10-22: empty words
give the defaults, a save changes words 204..206 and the checksum only, any content keeps `srec_check` at OK).
Not simulated: the Python simulator keeps the configuration in RAM like the device did (a settings sector is not modelled), and
the wire is unchanged.

**To check on the device**: set 8 Mb/s by hand and a hand sample point, power off with the key, power on: the setup page
shows them with `(hand)` on the sample point; set nothing by hand, let Auto find 5 Mb/s, power off / on, start: Auto
estimates again (the note shows `(auto)`); a record from before (firmware 0.4.7 card) boots with the defaults and the first
power-off writes the words; `scope_reboot` with `save_settings` (default) is the same save.

## 14. Auto pretrigger follows the nominal rate; the rate watch (owner approval 2026-12-20, fw 0.4.9; not benched)

### 14.1 Pretrigger

**Finding** (bench, 500 kb/s classic bus, pretrigger 1500 = 7.5 us): frame starts are cut by the record start (the idle in
front of the first edge is shorter than the 8 nominal bits the engine's `started` rule asks for, strict, `EYE_IDLE_BITS`),
which showed as ghost edges and 8 to 9 mask hits in the nominal eye. With 3200 samples (16 us = 8 nominal bits of idle)
the same bus gave 0 hits.

**Rule** (`eye_preset_pretrigger(nominal_bps)`, eye_core.c, mirrored by `preset_pretrigger` in canfd_eye.py): the pretrigger
covers 8 nominal bits plus 16 samples, at the preset's 200 MS/s, rounded to an even count, at most 8192:

    UI   = (200e6 + nominal / 2) / nominal          samples per nominal bit
    pre  = (8 * UI + 16 + 1) & ~1,  at most 8192

| nominal | UI (samples) | pre-trigger | post part (16382 - pre) | idle before the trigger |
|---|---|---|---|---|
| 125 kb/s | 1600 | 8192 (cap; 12816 wanted) | 8190 | 5.1 bits (see below) |
| 250 kb/s | 800 | 6416 | 9966 | 8.0 bits + 16 samples |
| 500 kb/s | 400 | 3216 | 13166 | 8.0 bits + 16 samples |
| 1 Mb/s | 200 | 1616 | 14766 | 8.0 bits + 16 samples |
| 2 Mb/s | 100 | 816 | 15566 | 8.0 bits + 16 samples |

**3216, not 3200**: the owner approved "3200" (8 bits at 500 kb/s). The `started` rule is strict (more than 8 bits), and
the trigger point sits some samples after the real edge (threshold, hysteresis, the first edge's slope), so exactly 8 bits
would sometimes land on the wrong side of the rule; the 16 extra samples (80 ns) remove that. At 500 kb/s the difference to
3200 is 0.5 %. The record length stays 16382; the post part is still 13166 samples (65.8 us, over 30 nominal bits) at 500 kb/s.

**125 kb/s**: 8 nominal bits are 64 us = 12800 samples, which with a usable post part does not fit the 16382 record; the cap
8192 gives 5.1 bits of idle, so the nominal eye of a BRS bus stays emptier at 125 kb/s than at the other rates (as before,
with 1500 it was 0.9 bits). A 125 kb/s bus is rare with CAN FD; the other choice, a longer idle than post part, was not made.

**What Auto does not overwrite**: the preset (including the pretrigger) is applied only when the eye starts from off with
Auto setup on, in `pc_eye_auto_preset`, as before; nothing re-applies it later. A pretrigger the user sets afterwards (the
scope's trigger menu, SET_TRIGGER) stays; a resume does not apply the preset; with Auto setup off nothing is touched. A change
of the nominal rate while the eye runs does not move the pretrigger (the next start from off does).

Tests: `test_eye.c` `test_rate_watch` (the table, even, fits the record, more than 8 bits at 500 kb/s), `test_session.c` (the
start writes 3216 at 500 kb/s), `test_canfd_eye.py` `test_rate_watch_and_pretrigger_match_c` (C = Python), the simulator test
(the start's pretrigger is `preset_pretrigger(500_000)`).

### 14.2 Rate watch (rate re-estimation while running)

**Finding** (bench): Auto read 5 Mb/s at the start; the bus then changed to 8 Mb/s. The eye, which estimated only once, folded
8 Mb/s edges on the 5 Mb/s grid: "Bit rate off: fixed clock used", TIE peak-to-peak 1.6 us, 180000 mask hits.

**Design** (`rate_watch` in eye_core.c, `_rate_watch` in the Python mirror; the same estimator as the start: `eye_rate_add` /
`eye_rate_pick`, standard rates 1 / 2 / 4 / 5 / 8 Mb/s within 5 %):

- Runs only when the first decision is behind it (levels found, measuring ended), Auto setup is on, and a data phase is
  configured (`data_bps` above `nominal_bps`). A bus with classic frames only gives no data edges and no decision (nothing
  to compare), so it is never changed by the watch.
- Every 2nd capture (`EYE_WATCH_EVERY`) feeds a second accumulator, not the one of the start. A window ends when it decides,
  or after 512 intervals / 128 captures without a decision (then the count of disagreeing windows restarts).
- **Confirmation**: a standard rate other than the configured one must be the decision of 2 windows in a row
  (`EYE_WATCH_CONFIRM`); a window that agrees with the configured rate, or one without a decision, resets the count. A single
  odd window (a burst of noise, a frame of another node's rate) changes nothing.
- **Cooldown**: after a change the watch skips 8 captures (`EYE_WATCH_COOL`), so the new map fills before it judges again.
- **Rate not set by hand** (`rate_hand` 0): the new data rate is applied through the same path as the start: the rate's
  preset (`eye_preset_follow`), phase data as at the start (`auto_phase`), `eye_cfg_check`, map and counters cleared (a map
  folded on the wrong grid is meaningless). The note says `re-estimated data 8M (auto)` (the "trigger set" part is left out
  to keep the line within 88 characters) and `rate_why` is `EYE_RATE_WHY_REEST` (4, info; MCP name `re_estimated`).
- **Rate set by hand**: never changed. After the 2 windows the status bit `EYE_AUTO_RATE_FAIL` is set with why HAND: the
  note and the orange line say `bus rate differs, kept`; when later windows agree with the configured rate again, the flag is
  cleared.
- The old warning in the eye view reads now "Bit rate off: fixed clock used; check the data rate" (was "Bit rate off: fixed
  clock used"), which tells what to do. The condition is unchanged.
- Cost: one `eye_rate_add` per second capture (an edge list scan, about the cost of the start's estimate); nothing when Auto
  is off, in the classic-only case after the first decision, or while measuring. No wire change: `auto_status` and the note
  carry the state.

**Tests**: C `test_rate_watch` (bus 5 -> 8 -> 2 -> 5 Mb/s, each read again and the map restarted; a short disturbance of two
captures changes nothing; hand-set rate kept, flagged and unflagged when the bus returns; Auto off and a classic
configuration not watched), `test_ui` (the texts), Python
`test_rate_watch_and_pretrigger_match_c` (C = Python on the same capture sequence), simulator tests (bus 8 -> 5 -> 2 -> 8
Mb/s in one run follows each change; a hand-set rate is only flagged).

**Limits**: a bus that alternates several data rates (mixed-rate nodes) gives no decision twice in a row and stays on the
first rate. A change to a rate that is not 1 / 2 / 4 / 5 / 8 Mb/s is not followed (no decision). The first window after a
change needs about 64 intervals (a few captures at 8 Mb/s on a busy bus, more on a sparse one). Not benched.

**To check on the panel**: 5 -> 8 Mb/s change of a running bus: the note turns to `re-estimated data 8M (auto)` within a
second or two and the map restarts; with the data rate set by hand the orange `bus rate differs, kept` appears and the rate
stays; the pretrigger at 500 kb/s reads 3216 (trigger menu) and the nominal eye of a classic bus shows 0 ghost hits.

## 15. Glow kernel b -> k (owner decision 2026-12-20, fw 0.4.10; not benched)

**Change**: the Graded display's Glow paints with kernel **k** of `docs/plans/glow-ab/` instead of the installed **b**:

| | b (up to fw 0.4.9) | k (fw 0.4.10) |
|---|---|---|
| weights | V [1 2 1] x H [1 2 1] / 16 | V [1 2 1] x H [1 6 1] / 32 |
| rounding | up: `(sum + 15) >> 4` | to nearest: `(sum + 16) >> 5`, a measured cell at least 1 |
| lit cells | every cell next to a measured one | where the neighbours weigh enough (a lone count of 1 lights only its own cell; a count of 10 its four neighbours) |

Code: `eye_render` (`cnt = (v[x] + (v[x+1] << 2) + (v[x+1] << 1) + v[x+2] + 16) >> 5; if(m[x] && !cnt) cnt = 1`, the vertical sums as
before) and `glow()` in canfd_eye.py (C = Python pixel for pixel, `test_render_modes_match_c`). Cost: +2 shift-add ops per cell
(one more shift and add for the 6) and one select, no multiplier, no extra row buffer (about 3 ms -> 3.7 ms per frame on the
F1C100s by the scaled estimate of `docs/plans/glow-ab/README.md`, not measured).

**Why** (300 real 8 Mb/s long-wire captures, same map, same exposure, display only): the eye opening against Dots, height
-5 % -> -2 %, width -10 % -> -5 %; the rail stripes of the 36 mV ADC codes stay hidden (peak / valley 1.3, as b); the horizontal
sigma 0.71 -> 0.50 cells, so edges and data transitions are crisper; painted area +87 % -> +69 %. The measured cell is
never darker than step 1, so no sample disappears.

**Unchanged**: the map, the counters, the verdict (the display only reads the map; `test_vectors` checks the counts and results
of Glow against Dots), the exposure (`eye_norm` of the unfiltered map), Dots, Lines and Classic (the Classic golden hash is the
same), the hit colour on measured cells only, the mask outline and fill.

**Visible differences**: the white core of Dots is lost in both (no cell reaches the top step, as with b); rails look a little
thinner; a sparse map (few captures) is dimmer around lone samples than before (a lone sample lights its row neighbours (above and below) from a count of 3, its column neighbours (left and right) from 8, its diagonals from 16; neighbouring samples add up). Tests: `test_eye.c` `test_render` (a reference sum for
every cell of a 300-sample map with clusters, lone 1 and lone 10 cases), `test_canfd_eye.py` `test_glow_lights_only_around_measured_samples`.
`mcp/tools/glow_ab.py` asserts on each run that its kernel k equals `canfd_eye.glow`.

**To check on the panel**: an 8 Mb/s eye after a few hundred captures: rails continuous, no stripes, the opening at least as
wide as before; the first captures (sparse map) readable.

## 16. The display range follows the levels; a range by hand is kept (fw 0.4.11; not benched)

**Bench observation** (RPi 2 Mb/s, one termination off): the dominant differential level rose to 2.97 V (CH1 2.81 -> 4.31 V,
CH2 2.68 -> 1.28 V; 2.3 V with both ends terminated), against the default range -1000 .. 3000 mV: the dominant rail touched
the top edge, under the note and the statistics line.

**What the firmware already did, and what changed**: since fw 0.4.5 `eye_auto_levels` sets the display range from the
measured levels (half a swing beyond each level, rounded out to 100 mV) in the same step as the threshold, band and mask.
For these levels (0.13 / 2.97 V) that is -1300 .. 4400 mV: the dominant rail lies at a quarter of the picture height from the
top, not at the edge (test `test_auto_range_follows_the_dominant_rail`, buses of 2.3 / 2.97 / 4.0 V in the simulator, and
`test_auto_setup_matches_c` for the same on the C engine). A picture with the rail at the edge therefore means the levels were
not measured in that run (auto status without LEVELS: Auto setup off, "no signal", measuring cancelled), or the range was
written from outside after them; check `auto_status` and `range_set_by` before assuming the rule failed. What was missing and
is added here:

1. **A range by hand is kept** (it was always overwritten before). CFG flags bit 4 (`EYE_FLAG_RANGE_HAND` 0x10, read only like
   bits 2 and 3, `range_set_by` in the MCP config): a RANGE request that moves the range away from the probe's defaults sets
   it; the same values again keep it; values equal to the defaults (the setup page's probe step carries them) or DEFAULTS
   clear it. With it set, Auto setup still measures the levels and sets threshold, hysteresis, band, mask and trigger, and
   leaves v_min / v_max alone. Not saved with the settings (the range never was); a boot starts with Auto's range. A firmware
   before 0.4.11 refuses a request with bit 4 under PERSIST / CRITERION (detail 53, as for any unknown flag), but the
   mcp never sends the read-only bits.
2. **Minimum margin 300 mV**: half a swing (`a / 2`) or 300 mV, the larger, beyond each level (a 200 mV swing gave a 100 mV
   margin before). Overshoot and ringing of 30 % of the swing stay inside at every swing of 600 mV and more. A 15..20 % margin
   was considered and not taken: half a swing is larger, and the eye still fills half of the picture height.
3. **The note** says `range auto` when the range is Auto's (`..., mask auto, range auto`). The line has room for 88 characters
   and was already 86 with trigger, data, phase and mask text: the trigger text (`, trigger set`) makes way, never the
   other way round, and `range auto` is left out when even that does not fit (rate failure lines, a re-estimate with the
   mask warning). A range by hand is not named.

**Interactions**: the range does not enter the threshold, hysteresis, band or mask (they are functions of the two levels
alone; test: the same levels with a range by hand give the same threshold, band and mask). The range changes only in the
capture that finds the levels, which clears the map and the counters anyway; the rate watch (section 14) copies the
configuration and keeps the range. Setting the range by hand while measuring still ends the measuring (CANCELLED), as before
(section 10); set it before the start and it stays.

**Not done**: no extent from the measured extremes (a single overshoot beyond half a swing is cut: the range is a function of
the two levels, as the threshold is). ADC clipping at the scope's vertical range is not corrected (a rail beyond the range
reads low and the range follows the clipped level): the V/div is the user's.

Tests: `test_eye.c` `test_auto_setup` (2.3 / 2.97 / 4.0 V and the 200 mV swing, a range by hand kept, the same threshold and
mask), `test_auto_hand_marks` (the merge rule, the engine keeps a range by hand), `test_ui.c` (the note, 88 characters in all
combinations), `test_canfd_eye.py` (`test_auto_setup_matches_c` with the new buses, `test_range_hand_mark_merges_like_c`),
`test_canfd_eye_sim.py` (the buses on the simulator, a range by hand through a start).

**To check on the panel**: the RPi with one termination off: after the start the note ends in `range auto`, the dominant rail
is well inside the picture and the eye passes; set a range by hand (MCP `range_mv`), exit and start again: the range stays and
the threshold still follows the bus.

## 17. Level watch: bus levels measured again while running (fw 0.4.12; not benched)

**Bench 2026-12-20 (RPi, 2 Mb/s)**: with one termination off the dominant differential level is 2.97 V (2.38 V with both ends
terminated). The first observation (the rail at the top edge of -1000 .. 3000 mV) was not a fault of the levels measurement:
Auto setup measures the levels once, at the start, and the termination was taken off after that. A later start with the
terminated bus gave threshold 1199 mV, mask 1199 +- 340 mV, range -1100 .. 3500 mV, which fit the 2.38 V bus exactly ((0.08 +
2.38) / 2); the 0.4.11 screenshots show the same rail positions.

**The estimate is not at fault** (checked with the 40 real captures of the open bus, `glowdata/2M_oneterm_2026-12-20`, and
three of them kept as the test fixture `mcp/tests/fixtures/eye_2M_oneterm_3caps.npz`): every capture alone gives recessive 62 ..
67 mV and dominant 2974 .. 2981 mV (`eye_two_levels` on the 16 mV histogram), also the first one, also 1, 2, 4 or all 40 captures
through the engine: threshold 1520 mV, hysteresis 292, mask 1520 +- 437, range -1400 .. 4500, trigger code 225 (C = Python on the
same data). The histogram of the open bus has the recessive and dominant peaks (20 % of the samples at 2.97 V) and the small
steps (0.78 V, 1.97 V: the ACK driven by another transmitter, reflections), about 2 % of the samples each: the second level is
the one that maximises mass x distance^2, so a mid step with a few percent never wins against a dominant level with 20 %. No
false change on 340 real captures (the 2 Mb/s open bus above, the 300 captures of the 8 Mb/s bus of the glow A/B).

**What changed**: `level_watch` (eye_core.c; `_level_watch` in canfd_eye.py), the same structure as the rate watch:

- Runs when the levels were measured (LEVELS, not MEASURING: after the data rate decided) and Auto setup is on, on every 2nd
  capture (`EYE_LVWATCH_EVERY`): the capture's histogram and the start's `eye_two_levels`. The cost is the 16k-sample
  histogram (the same loop as the start's, now shared: `level_hist`) plus the 512-bin window sums.
- The levels the configuration holds are derived from it, threshold +- 5 x hysteresis (Auto setup's relation: hysteresis a tenth
  of the swing). A level that is more than **15 % of the swing** (at least 100 mV) away from it is a different bus. **Three windows
  in a row** (`EYE_LVWATCH_CONFIRM`), each within that distance of the mean of the others, confirm it; a window that agrees with the
  configuration, or has no two levels (an idle gap), starts the count again. One window of a burst or of another node's
  level changes nothing.
- On confirmation (the mean of the three): `eye_auto_levels` as at the start: threshold, hysteresis, band, trigger level (the
  trigger channel's codes, `auto_trig_new`), the mask unless by hand (`EYE_FLAG_MASK_HAND`, then MASK_WARN as always), the
  range unless by hand (`EYE_FLAG_RANGE_HAND`, section 16); map and counters cleared; `rate_why` = `EYE_RATE_WHY_RELV` (5,
  info; MCP name `levels_re_measured`) unless the rate failed (it keeps its words); `EYE_LVWATCH_COOL` = 8 captures of rest.
- Levels set by hand (a LEVELS request clears the LEVELS status) or Auto setup off end the watch.
- The note: `Auto setup: Th 1.52 V, hyst 0.29 V, re-measured levels, data 2M (auto), mask auto` (the trigger and phase text give
  way; with the mask warning the data text too; at most 88 characters in every combination, tested). The data rate is kept
  (the rate watch has its own).

**Tests**: C `test_level_watch` (1.4 V bus then 2.4 V: measured again after the confirming windows with threshold, range, mask,
trigger, cleared counts and cooldown; the same bus, a two-window disturbance, levels / range / mask by hand, Auto off: nothing),
`test_ui` (the note), Python `test_level_watch_matches_c` (2.3 -> 2.97, 2.3 -> 4.0, 2.97 -> 2.3 V: C = Python bit for bit),
`test_auto_levels_on_real_one_termination_bus` and `test_level_watch_on_the_real_bus_after_a_terminated_start` (the real
captures), simulator `test_level_watch_follows_a_bus_whose_levels_change` (2.3 -> 2.97 -> 2.3 V mid-run, hand-set range and
mask stay).

**Limits**: a bus that alternates between two level sets (two nodes with different drivers) gives windows that do not agree
with each other and is left as measured. A change smaller than 15 % of the swing is not followed. A bus whose dominant level
is above the scope's vertical range reads clipped and the levels follow the clipped value. Not benched.

**To check on the panel**: start with both terminations, take one off while the eye runs: within a few seconds the note says
`re-measured levels`, threshold about 1.5 V, range about -1.4 .. 4.5 V, the map starts again and the eye passes; put it back:
the same the other way. With a range or mask set by hand they stay.

## 18. Signal quality badge and overlay (owner-approved design, fw 0.4.13, protocol 1.38; not benched)

**Why**: the eye shows the picture and the numbers but leaves the judgement to the reader. A first-time user cannot tell a
healthy bus from a marginal one. The panel now says it in one line (a badge) and, on a button, in five numbers with bars.
Display only: the pass/fail judgement, the counters and the Classic golden hash (0x3B7C80A1) are unchanged, nothing new is
saved to the SD card (settings word 709 is untouched).

**Badge** (top right corner, always shown): `GOOD - Margin +35%`, `WARN - Width 0.62 UI`, `BAD - TIE 41.2% UI`, with the
colour of the grade (green / amber / red). `Prov.` in front while fewer than 100 waveforms are folded. `Quality --` before
the first waveform. The text names the metric that decided the grade.

**Overlay** (Quality button, 5th button of the row; lit while open; a tap anywhere inside the panel closes it): background
dimmed to a quarter so the traces do not bleed through. Per metric one row: value, bar with the good and warn limits as
ticks, grade word, and a line with the limits. The deciding metric is marked with `>`. Below: levels Dom/Rec and swing,
the dominant-level label, waveform count and mask failure rate, and the edge/reflection lines.

| Metric | Meaning | Good | Warn | Why this value |
|---|---|---|---|---|
| Mask margin | smallest mask scale at which every folded sample is inside, as `(scale-1000)/10` % | >= +20 % | >= 0 % | 0 % = on the edge of the mask; 20 % = the healthy 8M long-wire value, just below it |
| Eye width W | UI fraction of the open eye at the sample point | >= 0.80 UI (0.75 at 8 Mb/s and above) | >= 0.60 UI | relative to UI so the same limit serves 500 k to 8 M; 8M is the owner's 0.75 |
| Eye height H | % of the swing (mV shown too) | >= 70 % | >= 50 % | healthy buses measured 89-95 % |
| TIE pk-pk | % UI (ns in brackets) | <= 20 % | <= 35 % | 8M long wire 13 %, 2M one-term 14.5 % |

**All limits are "권장 기준(미검증)"**: they are set just below the values of buses known to work, not derived from a
standard and not tested on a failing bus. A limit changed by hand is shown with `(hand)`. The grade is the worst of the
four (3-level traffic light). Hysteresis at each boundary (3 / 20 / 30 / 20 per mille of the unit) stops the badge from
flickering when a value sits on a limit. Excluded from the grade on purpose: ppm, overshoot, rise time alone, bathtub,
BER. The dominant level is compared with 1.5 .. 3.0 V as a label only (`미검증`, not graded).

**Reflection (reference only)**: the edge-shape histogram (`refl_h[2][80][64]`, 25 per mille per bin) is searched for a
step after the edge (Rec>Dom and Dom>Rec each), giving the step height in % of the swing, its length in ns and the
round-trip time. The "estimated reflection distance" uses 5 ns/m for the round trip and is not the length of the bus. It
never changes the grade (light blue for a step, grey for clean, never the grade colours).

**Wire**: GET 0x0605 (128 bytes, caps bit 30) and SET 0x0606 (16 bytes: overlay on/off, one criterion by hand, or
defaults). Criteria by hand and the overlay flag live in `eye_state` only, so they are lost at power cycle. MCP:
`scope_canfd_eye_*` results carry `quality`; `scope_canfd_eye_config` takes `quality_overlay`, `quality_criterion`,
`quality_good`, `quality_warn`, `quality_defaults`. Old firmware (minor 37) answers with a clear "needs fw 0.4.13" error.

**Real data** (Python engine, Auto levels, 8M data phase, Auto mask 15 % of the swing):

| Data | Result |
|---|---|
| 8M long wire, 300 captures | GOOD, margin +20 % (on the limit), W 0.857, H 886 per mille / 2029 mV, TIE 131 per mille (16.4 ns), dom 2345 / rec 56 mV, 293 waveforms tested |
| 8M reflection, 60 captures | Rec>Dom step 83 % for 60 ns, RT 78 ns (63 % UI); Dom>Rec step 69 % for 70 ns, RT 88 ns (71 % UI) |
| 2M one-term, 40 captures | provisional WARN, margin +16 %, W 0.841, H 95 %, TIE 14.5 % (72 ns), dom 2985 mV |
| 2M reflection | steps 64 % / 65 ns and 35 % / 70 ns; RT 83 ns (17 % UI) rising, 182 ns (36 % UI) falling |

The engine is bit-exact with the Python mirror (`eye_cli quality`, 4 data sets). Screenshots rendered by the firmware
drawing code on the host (`host_tests/eye_shot.c`, same fonts and display_lib): `docs/plans/quality-shots/8M_badge.png`,
`8M_overlay.png`, `2M_oneterm_badge.png`, `2M_oneterm_overlay.png`. They show the layout, not the real panel.

**Limits**:
- The mask margin depends on the configured mask. On 8M it is +20 % with the Auto mask (borderline on the GOOD limit; a
  different prototype mask gave +51 %), so a bus can flip between GOOD and WARN on a re-measure.
- TIE pk-pk is dominated by single outliers; more captures push it up. That is why the limit is loose.
- Height and levels need Auto (or a correct manual range); with a wrong range they are wrong.
- Rise-time mismatch: the owner's estimate (2M 13 %, 8M 52 %, about 65 ns) was not reproduced by any definition tried
  (10-90, 20-80, CH1 only, per edge, from the profile); 78-89 ns on 8M. It never affects the grade.
- 5 ns/m is a rule of thumb; the reflection distance is not the bus length.
- The simulator is synthetic: it proves the wire and the tools, not the thresholds.
- Criteria by hand and the overlay flag are not persisted. `eye_state` grows by about 10 KB of RAM.
- The dominant-level range 1.5 .. 3.0 V is not verified against a standard.

**Tests**: host C `test_eye` (grade, criteria, hysteresis, margin replay, reflection), `test_ui` (badge strings, widths,
geometry, rows, buttons), `test_session` (wire commands, protocol 1.38); Python `test_canfd_eye_quality.py` (C = Python,
vectors, simulator wire, old firmware, tools, host-rendered pixels); `docs/protocol-vectors.json` 198 vectors.

**To check on the panel**:
1. Badge position: it must not cover the legend text on the right of the top lines, in Classic and CAN FD data views.
2. Quality button: lights up, opens the overlay, a tap in the panel closes it; the other buttons still work.
3. Overlay readability at arm length (font size, dimming) and that it leaves the number line and button row free.
4. Grades against intuition: a healthy bus GOOD or provisional GOOD, one termination off WARN or BAD, the 8M long wire
   near +20 % (watch for flipping).
5. Compare the reflection lines with the known cable: step present with one termination, clean with both.
6. Criteria by hand through MCP (`quality_criterion`), `(hand)` shows; `quality_defaults` restores.

## 19. ACK edge filter and validity gate (fw 0.4.14, protocol 1.39; not benched)

> **Correction (fw 0.4.15, section 20)**: the ACK edge filter is right for the ACK edge, but the owner's bus showed a second, separate cause of the same -0.15 UI pillar and of the
> 88 ns TIE: the first two samples of every full-depth record are not the signal's. Where this section says the ACK explains the pillar, read: one of two causes.

**Problem** (real 2 Mb/s bus, fw 0.4.13): a "pillar" at 0.85 UI (-0.15 UI), 0 V up to just under the threshold, 77 hits of 14,830
and 4 of 499 waveforms, margin -10 %, grade BAD; TIE pk-pk 92 ns (0.18 UI) at rms 4.5 ns. Hypothesis: the last edge of each data
region is the ACK start edge, off the data grid (receivers drive the ACK on their own sample point plus the loop delay) but inside
the T / 5 tolerance, so `run_fold` folds its part below the threshold, tests it against the mask and counts it in the TIE.

**Hypothesis checked on the real captures** (Python engine instrumented; the same data as in the tests):
- Structure confirmed: in 2M one-termination (40 captures + 3-capture fixture) and 8M long wire (300 captures) the last edge of a data
  region is, where the record holds a frame end, the ACK start edge (recessive to dominant), followed by exactly one nominal bit
  of dominant. The ACK end edge never ends a data region (its preceding interval is nominal / no data class).
- The pillar itself is **not in these captures**. The 2M one-termination bus has its ACK on the data grid (0 UI), so nothing sits off
  the grid; mask hits are 0 with the filter on and off. The only real off-grid ACK is in 8M: one edge at +12.9 ns (0.10 UI) is the TIE
  maximum outlier (pk-pk 16.4 ns -> 10.0 ns with the filter). The user's bus (-0.15 UI) was not captured: **new 2M captures of that
  bus, containing a frame end, are needed to confirm the pillar goes away there.**
- Reproduced in the simulator with the ACK off the grid: `data_2M_late_ack` (ACK edge 150 ns after the data grid): filter off 22 mask
  hits, 22 of 60 waveforms failed, TIE pk-pk 95 ns, margin -35 %, BAD; filter on 0 hits, TIE pk-pk 24 ns, margin +56 %, GOOD.
  `data_5M_late_ack` (0..250 ns): off 1 hit, TIE pk-pk 63 ns, margin -4 %, BAD; on 0 hits, 14 ns, +40 %, GOOD.

**Filter** (`run_fold` with the region's tail flag, `ack_drop`; mirror `_run`, `_ack_drop`): applies to the data region of a record
(not to the nominal regions, not to Classic CAN, whose ACK is on the nominal grid anyway):
- (a) tail follows: the last edge of a data region is dropped when the record shows something after it (`b + 1 < j1` or the region
  ended), whatever its residual. That is the ACK start edge in a frame, or an edge of a glitch; on-grid data edges are the price.
- (b) the region is the last thing in the record: the clock is fitted to the edges up to the one before, and the last edge is
  dropped when its residual is over T / 10 (`EYE_ACK_RES_DIV` 10). A record that ends right after the ACK edge has no tail for (a).
- Polarity-agnostic on purpose (a probe may be inverted); (b) alone would have missed the 8M outlier (12.9 vs the 12.5 ns limit),
  (a) alone cannot see an ACK edge at the end of a record.
- A dropped edge leaves the clock fit, the TIE, the edge counts and the fold of the map and the mask judgement. Its stub (the samples
  between the previous edge's grid and its crossing) is tested against the mask / limits only to count `ack_hits`; those hits are
  never in `mask_hits`, the waveform failures, the verdict or the grade.

**Exclusion rate on the real captures**: 2M one-termination 9 of 1,410 edges (0.64 %), 3-capture fixture 1 per capture, 8M long wire
4 of 48,372 (0.008 %; ~0.7 % of the 8M records hold a frame end, 23 % at 2M since the record is about 82 us).

**Before / after on the real captures** (Python = C, Auto levels, 500 kb/s / data rate, all captures in the set):

| set | filter | mask hits | TIE pk-pk | TIE rms | margin | grade |
|---|---|---|---|---|---|---|
| 2M one-termination, 40 captures | off | 0 | 72.4 ns | 32.2 ns | +16 % | WARN |
| | on | 0 | 72.5 ns | 32.2 ns | +16 % | WARN (9 edges out) |
| 8M long wire, 300 captures | off | 0 | 16.4 ns | 3.09 ns | +20 % | GOOD |
| | on | 0 | 10.0 ns | 3.09 ns | +20 % | GOOD (4 edges out) |
| 2M fixture x 4 (12) | off / on | 0 / 0 | 70.7 / 70.7 ns | 32.2 ns | +16 % | WARN / WARN |
| simulator `data_2M_late_ack`, 60 | off | 22 | 95 ns | | -35 % | BAD |
| | on | 0 | 24 ns | | +56 % | GOOD |

So on the real data the filter changes nothing but the 8M TIE outlier. The 2M one-termination TIE (72 ns) is not an ACK effect.

**Counters and wire** (protocol 1.39): quality body bytes 116 gate, 117 filter, 120 `ack_edges`, 124 `ack_hits` (u32 each; 118..119, were
reserved, stay 0). `SET_QUALITY` mask bit 3 (`EYE_QS_FILTER`) with byte 3 = 0 / 1 turns the filter off / on; a change clears the map and the
counters (it changes the fold); E_BAD_ARG detail 3 for a value over 1. Default on, not saved (SD 709 unchanged). MCP: `scope_canfd_eye_result`
`excluded` {ack_filter, ack_edges, ack_hits, edges_kept, edges_excluded_pct, note}; `scope_canfd_eye_config` `ack_filter`.
Firmware 1.38 and older: the bytes are zero, `excluded` is absent.

**Validity gate**: the badge shows a neutral `COLLECTING` / `N/A` (grey, `EYE_Q_NONE`, grade / decider / provisional zeroed, values still
reported) instead of a grade when the measurement is not sound; separate from `Prov.` (the 100-waveform mark of a valid grade):

| gate | badge | when |
|---|---|---|
| FEW | `COLLECTING 4/10` | fewer than 10 tested waveforms or 20 TIE edges |
| AUTO | `COLLECTING - Auto setup` | Auto is measuring the levels |
| COOL | `COLLECTING - re-measured` | the level / rate watch just measured again (its cooldown) |
| RATE | `N/A - rate mismatch` | Auto's rate stage failed with a rate reason, or the rate-fit warning in 3 captures in a row |
| NODATA | `N/A - no data phase` | Auto's rate stage failed with too few data-phase edges |
| CLIP | `N/A - clipped` | a capture had samples at the converter's end; held 5 captures |

Design note: the first version held the rate gate for 5 captures after any single rate-fit warning; the simulator shows one odd run
in about 14 captures on a correct bus, which made the badge flicker to N/A. It now needs 3 captures in a row.

**Limits** (honest): a genuine data edge that is last in a region with a tail after it is dropped too (6 of 9 on 2M, 2 of 4 on 8M); harmless
for the statistics (a few ppm of edges) but not zero. An ACK edge that coincides with a data edge is dropped as well (no harm). Not applied to
the nominal phase or Classic CAN. The user's pillar was not captured; the simulator reproduces its symptom closely, which is evidence for the
mechanism but not a proof for that bus. Classic golden hash 0x3B7C80A1 is a pure render hash of a fixed map and cannot change; the
filter changes the fold in every display mode, so on-device pictures differ by those stubs.

**To check on the device**: (1) on the same 2M bus: the pillar and the FAIL are gone, `ACK edges left out` counts up, the TIE pk-pk loses the 0.18 UI outlier
(value to be read, not promised), the grade returns to GOOD if nothing else is wrong; (2) the first 10 waveforms show `COLLECTING n/10`; (3) an Auto re-measure shows
`COLLECTING - re-measured` for its cooldown; (4) a wrong data rate by hand shows `N/A - rate mismatch` after 3 captures; (5) a clipped range
shows `N/A - clipped`; (6) with the filter off through MCP the pillar returns (A/B on the same bus); (7) the overlay's new line fits.

## 20. Record-start guard: the first word of a full-depth record is not the signal's (fw 0.4.15, protocol 1.39 unchanged; not benched)

**Problem** (owner's real 2 Mb/s bus, fw 0.4.14 with the ACK filter on): the pillar at 0.85 UI (-0.15 UI), mask hits (4 of 499 waveforms) and
grade BAD stayed, and the TIE pk-pk stayed at 88 ns. The ACK filter had been aimed at the last edge of each data region; the owner's raw
captures (120 records, `/tmp/pillar`, 5 ns / sample, 16382 samples, 500 kb/s / 2 Mb/s) show the outliers are elsewhere.

**Evidence** (offline, Python engine instrumented to log every TIE edge; reproduced by the owner's analysis and again here):
- Run with the 0.4.14 engine (Auto levels, filter on): 4 edges with |residual| > 30 ns, all the **first edge of a run (pos 0)** at record
  sample index 1 (t = 1.x), residual -73 .. -79 ns (about -0.15 UI of 500 ns). Not the last edge.
- The raw samples: the first two samples (index 0, 1: one ring word, both cores) do not continue into the rest. Jumps of > 1 V between
  consecutive samples, counted per index: 120 pillar records 64 (all at index 1 -> 2), 2M one-termination 21 of 40 (30 with > 0.3 V), 8M long
  wire 148 of 300 (224 with > 0.3 V), all at 1 -> 2; indices 0 -> 1 and 2 -> 3 .. 29 -> 30 never (the whole-record mean is 0.0001 jumps per sample).
  About half of the records show it because the stale word is a random level against the idle start: it is there in every record.
- **What the two samples are**: the signal two words after the record's end. Differential level of sample 0 within 0.3 V of the record's
  last sample in 120 / 120 pillar records and 40 / 40 on 2M one-termination (50 % against sample 2, 40 % against another record's end,
  and the record's own sample-to-sample baseline at 3 samples is 98 %); for the 8M long wire, where the record end is locked to the trigger's bit
  grid and an edge often sits right at the end, 61 % (22 % against an unrelated record) and in 89 of the 98 records that end inside an edge
  the first word continues that edge's direction (73 / 98 for sample 2). Examples: a record ending on a rising edge (1.98 .. 2.30 V) begins
  with 2.39, 2.38 V and then 0.11 V.
- No such step later in the record: jumps over 0.3 V at 2 -> 3 .. 9 -> 10: none in 460 records (over 1 V at every index up to 40, and at the last 40: none except 1 -> 2).
  Index 0 -> 1 has one jump over 0.3 V in the 8M set (an edge between the two cores' samples). The last diffs show edges only where the record ends on one (8M: 33 % of the
  last diffs, because the record end is locked to the trigger's bit grid); a defect at the end is not excluded by this, only not seen.

**Cause** (inference from the data and the RTL; not measured on the bench): the FPGA's write runs on a few words after the last word the record
needs. `fpga/al3/README.md` section 11 (testbench) has the stop 0 .. 3 words after the post-trigger region. A full-depth record is
`PC_FPGA_MAX_TOTAL` 16382 samples = **8191 of the 8192 ring words**, so with a stop two words late the write reaches ring word S - 1 (unused)
and then S, the **oldest word of the record** (word 0 = samples 0, 1: cores B and A), and overwrites it with newer data. Nothing is wrong with
the read: the dummy strobe (`FPGA_READ_DUMMY`, `fpga_bus.h`, fw 0.2.72) is made, the same `fpga_read_start` serves READ_RAW (the MCP
`scope_capture`) and the UI / eye readout (`fpga_read_sample_data`, `pc_hal_trace_build`), and both read ring word S first; the stale first byte of
the old pipeline lag is gone since 0.2.72. The 16-bit (decimation filter) layout is capped at `PC_DECIM_MAX_TOTAL` 8190 words = ring - 2, which agrees with a two-word stop (inference; the cap's own reason is not documented).
Whether it is two words every time at every divider is not shown: at 200 MSa/s (divider 0, all the captures here) it is exactly one word (the
two samples) in 460 records, never a second word. So: **the FPGA write stop (hardware / bitstream side) together with the firmware's 8191-word record**,
not the software read path. A read-path fix would be wrong; the cleaner root fix is a record limit of 8190 words (16380 samples, or 8189 for a three-word stop) for
full-depth captures (`PC_FPGA_MAX_TOTAL`, `EYE_PRESET_TOTAL`), which changes the wire limit and needs the bench; not done here.
Pillar 4 of 120 records fold the false edge: the stale word equals the record's last level, the real first edge is 0.85 UI behind it
(tolerance T / 5), and the first edge of a run with such a neighbour is accepted.

**Guard** (`EYE_REC_GUARD` 2, `eye_state.rec_guard`; mirror `REC_GUARD`, `EyeEngine.rec_guard`): `eye_add_capture` (`add_capture`) takes no sample
below index g of a record (g = 2, or 0 when the record is shorter than g + 2) into:
- the edge detection (`eye_edges` on `work + g`, the edge times shifted back by g << 16: **the record's own time axis is kept**, so the
  rate, the TIE and the edge intervals are the same numbers as before; the first pair looked at is (g, g + 1));
- the segment test "started" (the distance of the first edge is counted from sample g);
- the level histograms of Auto setup and the level watch (voltage and trigger code), the clip flag (end codes in the guarded samples do not raise
  `EYE_W_CLIPPED`), the edge profiles (`refl_add`: the window must start at g or later);
- by consequence the fold, the clock fit, the TIE, the mask test and the map (they only touch the samples between a run's first and last edge).
The guard is always on, in the engine, not on the wire (no protocol change: GET_RESULT / GET_QUALITY / SET_* bytes unchanged; nothing saved,
SD 709 unchanged). `eye_cli noguard` and `EyeEngine.rec_guard = 0` give the 0.4.14 behaviour for comparisons. g = 2 samples is one word at every legacy rate; in
the 16-bit layout it is two samples of which one is valid (the loss is two of up to 8190 samples). Size chosen from the data: a second word is never stale (0 jumps at
3 -> 4 in 460 records); a third guard sample would protect against nothing seen. If a bitstream's stop moves
to three words the guard must go to 4. An edge exactly between samples 1 and 2 is lost (it is the artefact).

**Before / after on the real captures** (Python = C bit for bit; Auto levels, 500 kb/s nominal; "filter" = the 0.4.14 ACK filter):

| set | filter | guard | mask hits | TIE pk-pk | margin | grade | edges used |
|---|---|---|---|---|---|---|---|
| pillar bus 2M, 120 records | off | off | 0 | 88.5 ns | +19 % | WARN | 4572 |
| | off | on | 0 | 82.5 ns | +19 % | WARN | 4568 |
| | on | off | 0 | 88.6 ns | +61 % | GOOD | 4562 |
| | **on** | **on** | 0 | **9.7 ns** | +61 % | GOOD | 4558 |
| 2M one-termination, 40 | on | off / on | 0 / 0 | 72.5 / 72.5 ns | +16 % | WARN | 1401 / 1401 |
| 8M long wire, 300 | on | off / on | 0 / 0 | 10.0 / 10.0 ns | +20 % | GOOD | 48368 / 48366 |

- TIE rms on the pillar bus 4.40 -> 3.73 ns; eye width 0.962 -> 0.967 UI. Largest TIE residual on the pillar records: 79.2 ns -> 4.9 ns
  (filter on). With the filter off the guard leaves three **last-edge (ACK)** outliers of -64 .. -73 ns (records 15, 65, 107): the two defects
  were both present on this bus and each has its fix (the ACK filter moves the margin 19 -> 61 %, the guard the TIE 88 -> 9.7 ns).
- Edges excluded by the guard: 4 of 4562 on the pillar bus (exactly the four first-edge outliers), 0 on 2M one-termination, 2 of 48,368 on 8M (records 96 and 156).
- **Mask hits are 0 in every combination, also without the guard**: the owner's 4 hits of 499 waveforms (0.8 %) are not reproduced offline on these 120
  records (expected about one; the hit needs the stale stub to reach the mask of that run). The effect shown here is the TIE and the removed off-grid
  edges; the mask-hit and BAD symptom is demonstrated in the simulator (`data_2M_stale_start`, TIE 158 ns, grade WARN without the guard,
  27.5 ns GOOD with it) and in the host test (12 mid-frame records: TIE pk-pk 19.2 -> 9.9 ns, 12 false edges removed), and is open for the bench.
- 2M one-termination keeps its own 72 ns TIE (a +-36 ns two-sided split, not related to this).

**Correction of 0.4.14 and what is not confirmed**:
- Section 6 and 19 attributed the pillar to the ACK edge alone. The ACK edge is real and its filter is right (above), but on the owner's bus the
  pillar that remained after it, and its 88 ns TIE, came from the first edge of the record. Section 19 stays as written for the ACK.
- The 0.4.14 report's "only off-grid edge of the 8M set, +12.9 ns" is an ACK edge (the filter moved 16.4 -> 10.0 ns); after the guard the largest
  8M residual is 5.5 ns in both runs, so the guard does **not** explain it. The earlier "8M 1 of 646 single mask hit" cannot be reproduced in the 300 records
  here with any combination (0 hits); only 2 of the 300 records change with the guard. That hypothesis is **not** supported by the data at hand.
- Other consumers of a full-depth capture (MCP `scope_capture` volts, measurements, FFT, the scope view's trace) have the same two samples; this
  change guards the eye only. Their first word is one in 8191 and was never visible there; a record limit of 8190 words would fix all of them.

**Simulator**: `CanFdSignal.stale_start` (samples, 0 off, 2 what the scope delivers) replaces the record's first samples by the signal two words after the
end; scenario `data_2M_stale_start`; `synth_capture(..., start="any")` starts mid-frame, where it matters. Without the guard it gives the false first edge
(TIE 158 ns, WARN), with it the same run reads 27.5 ns GOOD.

**Tests**: test_eye.c `test_rec_guard` (boundary 1 / 2 / 3 stale samples, clip flag, the time axis of a real edge, a record shorter than the guard, 12 mid-frame records
with a stale word: TIE 19.2 -> 9.9 ns and the result bytes equal a clean record's); mcp `test_canfd_eye_guard.py` (C = Python bit for bit with and without the
guard on the real fixture `fixtures/eye_stale_start_18caps.npz` - 12 pillar records, 6 of the 8M long wire - and on the simulator; the 4 pillar edges; the
8M edge; the simulator reproduces and cures; boundary; time axis). Classic golden hash 0x3B7C80A1 is a render hash of a fixed map and is unchanged.

**Quality overlay** (same version, display only): the panel dims what is behind it to a sixteenth per channel (0.4.13 / 0.4.14: a quarter), frame
and texts unchanged, so the map, mask and guide text no longer show through the panel's lines. `ev_draw_q_overlay`; `canfd_eye.q_overlay_dim565`; pixel test
`test_screen_overlay_dims_to_a_sixteenth`. Pictures before / after: `docs/plans/quality-shots/overlay_0.4.14_*.png`, `overlay_0.4.15_*.png` (2M one-termination, 8M long wire,
2M pillar bus; same engine, only the dimming differs; 21.8-34.1 thousand pixels change, all inside the panel).

**To check on the device** (same 2M bus): (1) the pillar at 0.85 UI and the mask FAIL are gone; (2) TIE pk-pk drops from about 90 ns to about 10-20 ns
(read, not promised); (3) the grade returns to GOOD if nothing else is wrong; (4) with an MCP capture of the same bus the first two samples still differ
from the rest (the guard is in the eye only; a record shorter than 16380 samples would not show it); (5) the overlay's panel: texts readable, the map no longer
visible through it, frame kept; (6) a capture with a total of 16380 or less at the same rate shows no first-word jump (tests the cause: expected, not shown).

## 21. Mask modes: ISO Fixed (default) and Auto-Track (reference); reference margins; reflection wording; vertical scale (fw 0.4.16, protocol 1.40; not benched)

**Why** (decision of the owner, muse and pickle, 2026-12-20): the mask of 0.4.7 .. 0.4.15 follows the measured threshold (section 12), so it adapts to the bus
instead of checking it: a bus whose middle rail sits at 0.8 V moved the keep-out zone to that rail and the bus passed. 0.4.16 makes the default a mask that
nothing moves, and keeps the old behaviour as a labelled reference.

**What the sources say** (read here before writing; the 2016 text is a third-party PDF copy at `/tmp/iso2016/iso.pdf`, not in the repository; the 2024 edition and the
Keysight CAN FD application note 5992-0437 were not read):
- ISO 11898-2:2016(E), 5.4 Receiver characteristics, **Table 8** (PDF p.14, bus biasing active, -12 V <= VCAN_L, VCAN_H <= +12 V): recessive state differential
  input voltage range VDiff **-3,0 .. +0,5 V**, dominant state **+0,9 .. +8,0 V**. So a receiver may read a level between 0.5 and 0.9 V either way: that is the
  keep-out band. 5.3, **Table 2** (PDF p.11): dominant differential output on a normal bus load (RL 50 .. 65 Ohm) +1,5 / +2,0 / +3,0 V (min / nom / max); during
  arbitration (RL 2 240 Ohm) min +1,5, **max +5,0 V**. The dominant 1.5 .. 3.0 V label on the eye screen is therefore the normal-load output specification, not a
  limit a lightly loaded bus must meet; it is a label only (unchanged, not graded).
- The same text has **no eye mask and no sample point**: searching the extracted text for "eye" and "sample point" gives no match. Keysight (Hancock, "Characterizing the
  physical layer of CAN FD", CiA iCC 2020, p.40): "the ISO 11898-2 specification has not yet specified a defined shape nor boundaries for CAN FD eye-diagram mask testing"
  (quoted from the earlier reading of the paper, `fnirsi-test/can-physical-layer-reference_2026-12-20.md`, not re-read here); the scope vendors use a six-point polygon whose top and bottom boundaries
  are the worst-case receive thresholds 0.5 / 0.9 V (+0.5 / +0.9 for a dominant-high probe, which is ours), the time axis in UI.
- 5 ns/m is the "specific line delay" of the 1999 committee draft ISO/CD 11898-2 (Table 9), not of the 2016 text; **0.66 c is in no document read** (5 ns/m one way
  equals about 0.66 c, which is the only link).
- **Unverified, recorded as such**: the mask's **horizontal coordinates** (+-0.15 UI around the configured sample point, corner 0.05 UI: our choice, no source);
  whether the 2024 edition of ISO 11898-2 changes any value above; the vendor mask geometry for CAN FD (Keysight 5992-0437); 0.66 c; the single-ended probes' mask
  (half of the differential keep-out around the 2.5 V common mode: derived, not a standard value); the 5 ns/m for current cables. The mask is **instrument-vendor practice, not a
  standard template**; "ISO" in the labels names the source of the 0.5 / 0.9 V, not a compliance claim.

**Design.**
- `EYE_FLAG_MASK_REL` (CFG flags bit 5, 0x20, set under mask bit `EYE_M_PERSIST` together with display and Auto setup; boot: always 0 = ISO Fixed; never saved, SD 709 unchanged;
  `defaults` restores ISO). `eye_cfg_mask_defaults(c, rel)`: differential ISO centre 700 / half height 200 mV (0.5 .. 0.9 V), CH1 2850 / 100, CH2 2150 / 100;
  Auto-Track the old defaults (differential 700 / 300, single-ended threshold / 150) and, with levels measured, centre = threshold, half height 15 % of the swing.
- Horizontal: half width 0.15 UI, corner 0.05 UI, centred on the configured sample point, in both modes' hexagon / rectangle shapes.
- `eye_cfg_merge`: the mode is switched before the mask block; the mask values of the same request are kept (`keep` rule), otherwise the mask takes the new mode's centre / half
  height; a mask that differs from its mode's defaults is hand-set (`EYE_FLAG_MASK_HAND`, shown `(hand)`); a switch has the effects MAP | COUNTS (map and counters cleared). Setting the
  levels with a known swing in Auto-Track re-places the mask and re-judges the Auto-mask warning; in ISO Fixed Auto setup, the level watch, rate and level changes never touch the mask
  (the 0.4.7 mask-follows-levels rule and its warning belong to Auto-Track only).
- Setup page: no free row, so the mode is folded into the **Mask row**: Hexagon ISO -> Rectangle ISO -> Hexagon REL -> Rectangle REL -> Off -> Hexagon ISO. The note line (88 characters, tested for every shape x
  mode x hand x levels combination) names the mode.
- Eye screen: ISO `Mask 0.50-0.90V ISO` (right margin), Auto-Track `Mask REL ...`; verdict `PASS` / `FAIL` in ISO, `REF PASS` / `REF FAIL` in Auto-Track; badge `GOOD - Margin +N%` etc. in ISO, a neutral
  `REF - Margin +N%` outline (`EV_REF` 0x0080B0FF) in Auto-Track, no grade colour; the quality overlay title and rows lose their grade words and colours in Auto-Track (the title reads REF).
- MCP: `scope_canfd_eye_config(mask_mode="iso_fixed" | "auto_track")` (refused with a message on a firmware before 1.40: the device itself answers E_BAD_ARG detail 53); result and
  config carry `mask_mode`; `result.verdict` `REF PASS` / `REF FAIL`; `quality.mask` (`mode`, `reference`), quality label `REF - Margin ...`, grade `REF`, `quality.reference_grade` keeps what the
  criteria would give; `quality.reference_values`. Wire 1.40: flags bit 5; EYE_GET_QUALITY byte 12 (REF tone), 13 (0.1 % point, int8), 14..15 (vertical margin), 118..119 (horizontal margin), valid bits
  0x20 / 0x40 / 0x80 (`EYE_QV_HMARGIN`, `EYE_QV_VMARGIN`, `EYE_QV_RATE01`), reflection block byte 22 (distance valid). docs/protocol.md row 83.

**Margin and grade (requirement R2).** The margin percentage keeps its definition (mask scale at which the first sample hits, `mask_margin_pct`) and the grade criteria are unchanged (GOOD >= +20 %, WARN >= +0 %,
eye width 0.80 / 0.60 UI, eye height 70 / 50 %, TIE 20 / 35 % UI). In Auto-Track the badge is a reference and never coloured as a grade. Added, **reference only, never graded**:
- horizontal margin `hmargin = min over samples of (ax + ceil(c * ay / h))` (UI per mille; samples with |dy| <= h; ax = |dx|, ay = |dy|, c = corner, h = half height),
- vertical margin `vmargin = min over samples with ax < w of max(ay, ceil(c * ay / (w - ax)))` (mV; w = half width),
- the margin at the 0.1 % hit-rate point: a histogram of 200 bins x 10 permille of the mask scale of every folded sample (reciprocal multiplication, no division in the hot loop); the point is the
  upper edge of the first bin where cumulative * 1000 >= n (+100 % if never), valid from 1000 folded samples.
  The dominant label 1.5 .. 3.0 V is unchanged (see Table 2 above).

**Reflection (R3).** The representative edge for the distance is Rec > Dom; Dom > Rec is auxiliary: it carries the transceiver's release knee and over-estimates (+30 % on 1.52 m, +11 % on 6.30 m, against
-1 % and -5 % for Rec > Dom, measured offline). A step is only detected at a shown bit rate up to 2 Mb/s: at 5 and 8 Mb/s the screen reads `n/a (2M only)` (`dist_ok`, decided by the shown data rate, not by
whether a step was found; `EYE_REFL_DIST_MAX_BPS`). The assumptions are in `quality.reflection_info.assumptions`: velocity factor 0.66, 5 ns/m one way, 10 ns/m round trip (`EYE_REFL_NS_PER_M_RT`).
The distance is the flat width / 10 ns per metre, a property of the first step, not the bus length. (The older header comment "5.05 ns/m" was the 0.66 c value; the code always used 10 ns/m.)

**Vertical scale on the eye screen (display only, Graded view).** `ev_draw_vscale`: tick labels at the left edge, a tick line each (like the grid, painted after the grid and before the guides, so the traffic is drawn
over them and a trace at the left edge can hide part of a label, e.g. the `2V` at 8M 6.30 m); the step is the smallest of 0.1 / 0.2 / 0.5 / 1 / 2 / 5 / 10 / 20 V that gives at most 10 ticks over the display range (at most 24),
ticks at its multiples; labels `0`, `0.5V`, `-0.5V`, `2V`; labels that would meet the counter lines at the top (panel y < 68) or the numbers line (screen y 412 .. 426) are left out, their lines stay. The scale note
(`diff 0.5 V/div`, `CH1` / `CH2` for single-ended probes) is at panel (6, PANEL_H + 8), under the plot, left of the button row. Not in Classic. Host render (`eye_shot`, RGB565 800 x 480) and the Python renderer follow the
same rule and are pixel-compared in `test_vertical_scale_pixels_match_the_screen`; `test_scale_does_not_touch_overlay_badge_buttons_or_mask_label` checks the label boxes against the overlay panel, the badge, the buttons and
the mask label (the mask label's 133 px touch at most 14 columns of the falling edge's glow tail in the right margin at 8M: documented, the test allows it). Pictures, 0.4.15 before / 0.4.16 after, real captures
(2M 1.52 m, 8M 6.30 m, 2M one termination; ISO, ISO with the overlay, Auto-Track): `docs/plans/quality-shots/vscale_0.4.15_before_*.png`, `vscale_0.4.16_after_*.png`. Checked by eye: the scale does not meet the overlay
panel, the badge or the button row; map, verdict, counters and the Classic golden hash 0x3B7C80A1 (a fixed map) are unchanged by it.

**Offline validation (R4).** The Python engine (bit-exact with C; Auto setup levels, nominal 500 kb/s, ACK filter and record guard on, 2026-12-20 captures; `grade` = what the criteria give; in Auto-Track it is shown as `REF`).
ISO = ISO Fixed, REF = Auto-Track. Margin: `mask_margin_pct`; h / v = reference margins (UI / mV); 0.1 % = margin at the 0.1 % hit-rate point.

| set (records, tested waveforms) | mode | mask hits | failed waveforms | verdict | margin | grade | h margin | v margin | 0.1 % |
|---|---|---|---|---|---|---|---|---|---|
| short 1 m 2M (120, 114) | ISO | 0 | 0 | PASS | +67 % | GOOD | 0.101 UI | 283 mV | +73 % |
| | REF | 0 | 0 | REF PASS | +62 % | GOOD (REF) | 0.093 UI | 215 mV | +76 % |
| short 1 m 5M (120, 120) | ISO | 0 | 0 | PASS | +100 %+ (148) | GOOD | 0.178 UI | 319 mV | +100 % |
| | REF | 0 | 0 | REF PASS | +85 % | GOOD (REF) | 0.159 UI | 215 mV | +100 % |
| short 1 m 8M (120, 120) | ISO | 0 | 0 | PASS | +100 %+ (159) | GOOD | 0.242 UI | 318 mV | +100 % |
| | REF | 0 | 0 | REF PASS | +85 % | GOOD (REF) | 0.215 UI | 215 mV | +100 % |
| pillar bus 6.30 m 2M (120, 120) | ISO | 0 | 0 | PASS | +68 % | GOOD | 0.103 UI | 319 mV | +90 % |
| | REF | 0 | 0 | REF PASS | +61 % | GOOD (REF) | 0.092 UI | 213 mV | +75 % |
| 2M one termination (40, 39) | ISO | 0 | 0 | PASS | +16 % | WARN (prov.) | 0.023 UI | 319 mV | +47 % |
| | REF | 0 | 0 | REF PASS | +16 % | WARN (REF, prov.) | 0.025 UI | 118 mV | +31 % |
| **8M long wire 6.30 m (300, 293)** | ISO | **54** | **44** | **FAIL** | **-12 %** | BAD | -0.013 UI | -49 mV | +17 % |
| | REF | 32 | 1 | REF FAIL | -9 % | BAD (REF) | -0.009 UI | -114 mV | +78 % |

(Sets: `glowdata/short1m_2026-12-20/{2M,5M,8M}/raw`, `.../8M_longwire_2026-12-20`, `.../2M_oneterm_2026-12-20`, `/tmp/pillar/cap_*.npz`. The "5M +100 %+" is a display cap, the real values 148 / 159. The vertical margin in ISO
is limited by the fixed window around 0.7 V, in REF by the 15 % half height; the two modes' numbers are not comparable as quality, only as "how close to the keep-out").
- **Termination**: the one-termination bus (dominant 2.99 V, threshold 1.52 V) has ISO margin +16 %, the same as REF (+16 %): its closest approach is horizontal (h margin 0.023 UI, TIE pk-pk 14.5 % UI), not the
  vertical window (v margin 319 mV). Expected on the bench: removing a termination moves the dominant level and the ISO margin, and a bus with a worse recessive tail FAILs ISO even when REF passes. Not checked on hardware.
- **Auto-Track's first waveform**: on the 8M long wire the REF run's 32 hits are 1 failed waveform: the first waveform is folded before the levels are measured, with the default threshold; ISO Fixed has no such dependence.
- **Where the 8M long-wire hits sit** (54 hits in 44 of 300 records; every hit: `/tmp/val/hits.py` records the sample, its dx, level and its distance to the threshold crossings): all at **507 .. 616 mV
  (median 508)**, **0.059 .. 0.087 UI before the sample point** (dx -59 .. -87 per mille, the window's left side), **75 .. 80 ns after the falling threshold crossing** (the bit time is 125 ns; the sample point at 65 % is 81 ns),
  50 .. 555 ns before the next crossing. In the record around the hit (5 ns / sample): after the falling edge the diff voltage stops at a plateau of about **0.76 .. 0.95 V for 60 .. 70 ns** (the first
  reflection step: the estimator reads 82.8 / 69.0 % of the swing, 60 / 70 ns wide, 6.0 / 7.0 m for the 6.30 m line), then slides through 0.7 .. 0.25 V within about 20 ns: the sample that lands in the window is the
  **end of the plateau at 0.5 .. 0.6 V**, at the sampling point of an 8 Mb/s bit. **No hit is above 616 mV (2 of 54 are at 600 mV or more)**: the 0.8 V plateau itself produced no hit in the 300 records (it ends 0.48 .. 0.56 UI after the
  edge, at the window's left side); what is inside the window is its release. 36 of 54 hits are 508 mV or less, i.e. within 8 mV of the 0.5 V boundary, and one 8-bit differential step is about 36 mV, so these hits are quantisation-sensitive
  (a mask half height 8 mV smaller would drop 36 of the 54). Reading: on this line the level near the sampling point is 0.5 .. 0.6 V, the undefined band of Table 8, in 44 of 293 waveforms (15 %); that is a property of the line at 8 Mb/s, not an artefact of the mask.
- **Not changed, proposed with the evidence above only** (defaults stay): (1) the `n/a (2M only)` rule hides a correct estimate on the 8M 6.30 m line (6.0 / 7.0 m); a rule by "a step was detected with the flat part
  >= N samples" instead of by the shown rate would show it, but 5 / 8 Mb/s steps are shorter and have not been validated on other lines (one 8M line, no ground truth besides the tape measure); (2) a sample point
  later than about 80 % would move the window's left side past the plateau's release on this line, but not past a slower one: not a default change, the setup row already lets the owner move it.

**Tests.** C: `test_eye.c` `test_mask_mode` (defaults per probe, merge, hand marks, switch effects, ISO immune to Auto levels / watch / rate, Auto-Track as 0.4.15), `test_ref_margins` (the reference margins and the 0.1 % point on constructed samples); `test_ui.c` (Mask row cycle and values, mask label strings ISO / REL / hand, badge `REF - Margin`, overlay title and rows without grade words, edge lines `n/a (2M only)` and the auxiliary Dom>Rec line, the note line's 88 characters over all combinations, the vertical scale rule and labels); `test_session.c` / `test_diag.c` (flags over the wire, version 0.4.16).
Python: `mcp/tests/test_canfd_eye_mask_mode.py` (50 cases: defaults, merge like C, C = Python on synthetic and on the real-capture fixture `fixtures/eye_iso_bench_caps.npz` (bit for bit through
`eye_cli`), the reference numbers above, quality object, `n/a` above 2M, wire round trip, 1.39 firmware refusal, simulator switch, scale rule, label zones, pixel match with `eye_shot`, no overlap), the
five new `docs/protocol-vectors.json` vectors. **Existing Auto-mask tests now set Auto-Track** (`test_canfd_eye.py`, `test_canfd_eye_sim.py`, `test_canfd_eye_quality.py`, C `test_auto_*`): their subject is
the mask that follows the levels, which now only exists in that mode; run under the new ISO default the same assertions would assert the opposite. The tests that check the default mask now assert ISO.
**Classic golden hash 0x3B7C80A1 is unchanged** (it hashes a fixed map; neither the mode nor the scale touches it). The simulator scenarios keep their names; their verdicts under ISO are in `test_canfd_eye_sim.py`.

**Not benched / honest limits.** Horizontal mask coordinates and the 0.66 c are unverified (above); the mask is vendor practice, not a standard; ISO 11898-2:2024 and Keysight 5992-0437 were not read.
Not checked on hardware: that removing a termination moves the verdict / margin the way the offline numbers say; the 8M margin; the wording of the overlay and the badge; the Mask row cycle and its note line; the scale's
readability and the label positions on the panel (fonts, touch layer). One 8M long-wire line is the only FAIL case; no ground truth for "bad" besides the tape measure.


## 22. Recessive bit width tBit(Bus) of ISO 11898-2:2016: a reference metric (fw 0.4.17, protocol 1.41; information only; not benched)

**Why.** The mask margin says how far samples stay from the receive-threshold window; it does not say what the transceiver's own timing is. ISO 11898-2:2016 defines one number that the scope can read from the same VDiff trace the eye
already holds: the width of one transmitted recessive bit. It is cheap to measure and useful next to the grade. It is **not graded**: it does not enter
GOOD / WARN / BAD, the margin, the mask, the verdict, the counters or any value that existed before 0.4.17.

**Primary source (read from the PDF, `ISO 11898-2:2016(E)`, clause 5.6, PDF pages 16 / 17, printed pages 10 / 11; a third-party copy, the 2024 edition was not read).**
- 5.6: "The timing is defined under consideration of the test circuit that is shown in Figure 2. The parameters are given in Tables 12, 13 and 14 and shall be measured at the RXD output and TXD input of the HS-PMA implementation as well as on the differential voltage between CAN_H and CAN_L."
- **Figure 5** (HS-PMA implementation timing diagram; the picture, not in the text layer): TXD falls, stays low for "5x tBit(TXD)", rises for one `tBit(TXD)` and falls again; the VDiff trace drops through the level marked **500 mV**, stays low, and rises through the level marked **900 mV**; the interval between those two crossings is `tBit(Bus)`. The key: `tBit(TXD)` = 1 000 ns up to 1 Mbit/s, 500 ns up to 2 Mbit/s, 200 ns up to 5 Mbit/s.
- **Table 13** (optional, "bit rates above 1 Mbit/s and up to 2 Mbit/s"): "Transmitted recessive bit width at 2 Mbit/s", `tBit(Bus)`, min **435** ns, max **530** ns.
- **Table 14** (optional, "above 2 Mbit/s and up to 5 Mbit/s"): "Transmitted recessive bit width at 5 Mbit/s, intended", `tBit(Bus)`, min **155** ns, max **210** ns.
- Conditions printed under Tables 12 / 13 / 14: measurement setup according to Figure 2: "RL = 60 Ω (tolerance ≤ ±1 %)", "C1 = 0 pF (not present)", "C2 = 100 pF (tolerance ≤ ±1 %)", "CRXD = 15 pF"; "The input signal on TXD shall have rise and fall times (10 %/90 %) of less than 10 ns."; "NOTE Limits for tBit(Bus) and tBit(RXD) are not defined for intended use with bit rates up to 1 Mbit/s."
- Nothing is defined for 8 Mbit/s (Tables 13 / 14 stop at 5 Mbit/s; whether other parts of the standard family define more was not checked). The 8M line therefore has **no ISO limit**; the screen shows the nominal 1 / rate instead.

**Caveat (shown on the screen as "(info)", in `quality.recessive_width.note`, here).** The limits belong to the transceiver test circuit above: a 60 ohm load, 100 pF at the output, a TXD input with edges under 10 ns, and the pattern of
Figure 5 (5 dominant bits, then 1 recessive). On a real bus the cable, the termination, the other nodes and the frame content change the edges, so the number is only a
reference; being inside or outside the limit says nothing about the compliance of the transceiver. The pattern on a bus is arbitrary: the measurement keeps every single-bit recessive pulse that follows an armed dominant state, not only the 5 + 1 pattern.

**Algorithm (`recw_add` in `eye_core.c`, mirrored in `canfd_eye.py` `_recw_add`).** Per capture, on `s->work[]` = VDiff in integer mV, starting at sample `g` = `rec_guard` (2: the first 2 samples of a record are not the signal's, section 20):
1. State **armed** when a sample is at or above `EYE_RW_HI_MV` (900 mV). The falling crossing of `EYE_RW_LO_MV` (500 mV) counts only when armed; it disarms.
2. Falling time `f` by linear interpolation between the two samples that bracket 500 mV; then the first sample at or above 900 mV, and the rising time `r` by linear interpolation. Times are Q16 samples on the record's axis; unsigned 32-bit integer arithmetic only (C and Python agree bit for bit).
3. Width `w = (r - f) * sample_ps` (rounded to ps). Single-bit test with `ui_ps` = 1 / shown bit rate: keep when `0.5 UI <= w < 1.5 UI` (`2w >= ui` and `2w < 3 ui`); longer recessive runs (2, 3, ... bits) and glitches are ignored, not an error. A pulse that is still open at the record's end is not counted.
4. A pulse that touches an edge the ACK filter dropped (section 19; `run_fold` records its time per capture, up to 16) is not counted: it is in `[f - 20 ns, r + 20 ns]` of such an edge. Its rising edge is the ACK start edge the receivers drive on their own sample point (section 19), not an edge of the transmitter.
5. Accumulate `n`, `sum` (u64), `min`, `max` since the last reset (`eye_clear_counts`, the call that resets all the other counters).
Absolute thresholds: no mask mode (ISO Fixed or Auto-Track), level watch, Auto setup, rate change or hand-set mask moves them. Differential probe only: CH1 or CH2 alone gives state n/a (a single-ended trace has no VDiff).
**Every capture accumulates; the validity gate only decides what is shown** (an earlier variant that skipped captures while the gate was CLIP dropped 28 of 120 captures at 2M and cut the count from 985 to 769 pulses; the gate is about the mask verdict, not about the width of a pulse in an unclipped part of the record).

**Display rule.** `rw_state`: collecting (0) while `n < 20` (`EYE_RW_MIN_N`; reason 1) or while the gate says FEW / AUTO / COOL (reason 3); n/a (2) for a single-ended probe (reason 2) or the gate RATE / NODATA / CLIP (reason 3); ok (1) otherwise. The mean is compared, not the median (the engine keeps no samples; the mean of a tight distribution differs from the median by under 0.1 ns here), and `in_range = min >= lo and max <= hi` is reported next to it:
the screen marker is **OK** when the mean and the whole range are inside, **OK, some out** when the mean is inside and a pulse is outside, **OUT** when the mean is outside, neutral when the eye is in Auto-Track (reference) mode. The tier is chosen from the **shown** bit rate and applies only within +-2 %
of 2 Mbit/s (1 960 000 .. 2 040 000: Table 13, 435..530 ns) or of 5 Mbit/s (4 900 000 .. 5 100 000: Table 14, 155..210 ns); elsewhere (including 1 Mbit/s, 4 Mbit/s and 8 Mbit/s) `rw_table` is 0 and the screen reads `no ISO limit, nominal N ns`.

**Wire** (protocol 1.41, row 84 of `docs/protocol.md`): EYE_GET_QUALITY grows from 128 to 160 bytes, earlier offsets unchanged: 128 state, 129 reason, 130 table, 131 cmp bits, 132 n, 136 / 140 / 144 min / mean / max in ps, 148 `ui_ps`, 152 / 154 lo / hi ns, 156..159 zero.
MCP `scope_canfd_eye_result` `quality.recessive_width` = {state ok | collecting | n/a, reason, n, min_ns, mean_ns, max_ns, ui_ns, iso {table, lo_ns, hi_ns, mean_in_range, in_range} or null, note}. A firmware before 1.41 (128-byte body) gives state n/a with the reason naming the firmware. No request field was added, so no request is refused.

**Overlay** (`ev_draw_q_overlay`, `ui_eye_q_recw`; the panel stays x300 y104 w427 h278). One grey (neutral) line after the ACK-edge line, with a small marker:
`Rec width 489 ns (info)  ISO 435-530 ns  n=985  OK` (2M), `Rec width 187 ns (info)  ISO 155-210 ns  n=2575  OK` (5M), `Rec width 111 ns (info)  no ISO limit, nominal 125 ns  n=4084` (8M);
before 20 pulses `Rec width (info): collecting, 7 of 20 pulses`; `Rec width (info): n/a, single-ended probe`; gate states `... see the badge`. The panel was full: the row pitch went from 32 to 30 px (`UI_EYE_Q_ROW_H`), the title gap from 4 to 3 px, and the two 2 px gaps after the metrics and the counter lines became one after the new line; nothing was removed
(test: the last line ends inside the 278 px panel). Rendered with `eye_shot` on the real captures at 2M / 5M / 8M / 8M 6.30 m and opened: no text overlaps another, nothing reaches the button row (y >= 435); the pictures are `docs/plans/quality-shots/recw_0.4.17_overlay_{2M_152cm,5M_152cm,8M_152cm,8M_630cm}.png`
(12 captures each, so n = 96 / 240 / 461 / 258).

**Offline value table** (the 120 captures per rate of the 152 cm line, `glowdata/short1m_2026-12-20/{2M,5M,8M}/raw`, differential, the engine with `bench_cfg`, 5 ns / sample, record guard and ACK filter on; the prototype is the floating point script on the same files):

| rate | C (= Python bit for bit) n, min / mean / max | table | prototype (float volts) n, median, min..max |
|---|---|---|---|
| 2M | 985, 487.277 / 488.649 / 490.471 ns | 13 (435..530): mean and range inside | 986, 488.6, 487.0..490.1 |
| 5M | 2575, 184.826 / 187.364 / 189.098 ns | 14 (155..210): mean and range inside | 2575, 187.3, 185.4..189.3 |
| 8M | 4084, 109.055 / 111.204 / 113.347 ns | none (nominal 125 ns) | 4084, 111.2, 109.3..113.1 |

The engine differs from the prototype by at most 0.3 ns (integer-mV code table against float volts); the 2M count is one pulse lower (an ACK-filter exclusion). Arming changed nothing on these data. All three are inside the transceiver's limits on this line (2M 489 ns is within 435..530; 5M 187 ns within 155..210).
The 8M 6.30 m line (12 captures): mean 182.6 ns, 177.7 .. 186.2 ns, n = 258: the plateau of the first reflection (section 21) stretches the 0.5 V .. 0.9 V interval of a 125 ns bit to about 1.46 UI, **just under the 1.5 UI single-bit window** (187.5 ns); a slightly worse line would drop its single-bit pulses from the statistics. At 8M there is no limit to compare with anyway. **Superseded in fw 0.4.19 (section 24): the window counted two-bit pulses of this line as single bits; bit recovery gives 55.9 ns (n 3658 of the complete set), the other five rate / line sets are unchanged.**

**Tests.** C: `test_eye.c` `test_recw` (widths, 2- and 3-bit pulses ignored, window edges, arming, record start and end, Table 13 / 14 bodies, the +-2 % tier boundaries, mean / range compare, collecting / n/a, single-ended CH1 / CH2, ACK exclusion on / off, wire bytes 128..159, synthetic frames at 2M and 5M with the count taken from the bit list), `test_ui.c` (strings, markers, widths, panel layout), `test_session.c` / `test_diag.c` (160 bytes, protocol 1.41, version); Python `mcp/tests/test_canfd_eye_recwidth.py` (27 cases: C = Python through `eye_cli` on
the real-capture fixture `fixtures/eye_recw_caps.npz` [12 of the 120 captures per rate, ~300 KB], on synthetic traffic and single-ended; the frozen numbers; the float cross-check; constructed trapezoids; tiers; states; wire; old 128-byte body; the quality object and its note; simulator and tools); the 120-capture comparison against the prototype runs only where the glowdata exists. Four new vectors `host_resp_eye_get_quality_recwidth_*` in `docs/protocol-vectors.json`; the older quality vectors are unchanged (128-byte bodies).
**Classic golden hash 0x3B7C80A1 is unchanged.**

**Not benched / honest limits.** Not run on the scope or against the panel; the overlay line was only rendered on the host (fonts and layout on the panel unchecked). The limits are a transceiver test-circuit specification (caveat above), not a bus requirement. Table 13 / 14 are marked optional in the standard. ISO 11898-2:2024 was not read; the 2016 text was
read from a third-party copy. No limit exists for 8 Mbit/s, so nothing is claimed there. The mean is compared instead of the median. The prototype uses float volts. The Figure 5 levels (500 mV, 900 mV) were read from the figure image, they are not in the text layer. The single-bit window drops pulses near 1.5 UI on long lines (above).


## 23. Study pages: the physical-layer reference on the scope (fw 0.4.18, protocol 1.41 unchanged; no MCP change; not benched)

**Why.** The eye and its quality overlay show numbers whose meaning (what is dominant, what the 0.5 / 0.9 V band is, which values are the standard's and which are practice) is spread over this plan, the AGENTS notes and the
reference of 2026-12-20. The owner asked for a Help / Study page on the instrument itself, so the eye can be read without leaving it. Display only: no engine, mask, margin, grade, wire or setting changes; nothing is saved.

**Where.** A **Study** button on the eye's **setup page**, at (264, 430), 130 x 44, right of Eye defaults and left of the Auto setup row (x 406): the free place of that row. Chosen because the eye screen's bottom row is full (five 84 px
buttons), the right column slot "Eye setup" already opens this page, and the setup page is a modal page with its own Back, so a second-level page costs nothing on the eye screen: **the eye screen's pixels, buttons and render hashes
are unchanged** (Classic golden 0x3B7C80A1; `eye_view.c` is not touched). `ui_eye.h` `UI_EYE_STUDY` (target after Back), `UI_EYE_STUDY_X / Y / W / H`; the hit test and `test_ui` check it against every row, the Defaults button and the
note line. `eye_setup.c` draws the button and calls `eye_study_run()`; on return it reads the configuration again and draws its own page (the Study page saves and changes nothing).

**Pages and touch.** `eye_study.c/.h` (pure): nine pages, a table of const lines; the geometry (header band 52 px, body from y 58 to 400 in the 16 px font with 20 px lines, 22 px headings, 4 px gaps, a two-line 13 px legend at y 402 and
416, the button row at y 430); `eye_study_nav` **clamps** (no wrap): Prev on page 1 and Next on page 9 do nothing and are drawn grey (the firmware's inert-button convention, as Done); **Close** and the header's **Back** leave (a
host request leaves as Back does, `PC_UI_YIELD`); the page number sits between Next and Close; the page last shown returns on the next visit. `eye_study_ui.c` draws with the Settings screen's page helpers (`ui_page_header`,
`ui_page_button`, `ui_page_text`), the touch loop follows `eye_setup_run` (press shown, wait for release, act).

**Font and language.** The panel's fonts (font_2 13 px: 0x20 .. 0x7E; font_3 16 px and font_5 24 px: 0x20 .. 0x7E and 0xA0 .. 0xFF) have **no Hangul**. The on-device text is therefore **English ASCII only** (a test rejects any byte
outside 0x20 .. 0x7E; ohm is spelled out, no Greek letters), and `docs/custom-features-ko.md` carries the **Korean mirror of every page** (the same lines, the same tags). No MCP copy: nothing in the protocol needed it.

**Content rules.** Allowed facts: the reference `fnirsi-test/can-physical-layer-reference_2026-12-20.md` section A (allow-list) and its latest sections F (ISO/CD 1999, superseded) and G (ISO 11898-2:2016(E), primary-source), G
overriding the earlier sections; the 2016 text was read again for the tables used (`/tmp/iso2016/iso.txt`: Tables 2, 3, 5, 6, 8, 9, 12, 13, 14, Figure 5 on PDF page 16, clause 1 and 5.1); the instrument's own wording from this plan,
`firmware/AGENTS.md` sections 118 .. 123 and `docs/mcp-tools.md`. No number is added that is in none of them. Every statement of fact is **one line with a tag at the right edge**:

| Tag | Source class |
|---|---|
| `[2016]` | ISO 11898-2:2016(E), the primary text |
| `[1999]` | ISO/CD 11898-2 September 1999, a superseded committee draft |
| `[2nd]` | secondary: data sheets, application notes, Bosch papers (summaries of other documents) |
| `[vendor]` | instrument-vendor practice (Keysight) |
| `[meas]` | measured with this bench |
| `[fw]` | this firmware's own definition |
| `[?]` | unverified: no source, or our own choice |

Consequences of G that the pages carry: receiver thresholds 0.5 / 0.9 V (Table 8) with the 0.5 .. 0.9 V band in neither range; dominant output 1.5 / 2.0 / 3.0 V on a normal load, **up to 5.0 V** during arbitration (RL 2240 ohm), so 3.0 V is not
by itself a limit under light load; recessive output -0.5 .. +0.05 V as printed (Table 5); **8 Mbit/s is not defined** by ISO 11898-2:2016 (Tables 13 / 14 stop at 5 Mbit/s); tBit(Bus) from Figure 5 (500 mV falling to 900 mV rising); **cable impedance,
5 ns/m, termination, 40 m and 0.3 m are `[1999]`** (the 2016 scope leaves the medium out); the 2016 text has **no sample point and no eye mask**, so the mask is `[vendor]` practice and its horizontal size (+-0.15 UI, corner 0.05 UI) `[?]`; 0.66 c is `[?]`
(it is in no document read); 2.38 V / 2.97 V are `[meas]`. The overlay's limits (good / warn) are `[fw]` values and "recommended, not from a standard" is `[?]`. **Not read**: ISO 11898-2:2024, ISO 11898-1, CiA 601-x, Keysight 5992-0437 (page 9 says so).

**Pages.** 1 Dominant, recessive and the differential voltage; 2 Transmitter output levels and loads; 3 Receiver thresholds and bus bias; 4 Bit timing in the CAN FD data phase; 5 Cable, termination, stub and length; 6 The eye diagram and its mask;
7 Quality overlay: graded metrics (mask margin, eye width, eye height, TIE pk-pk, their limits, how the grade is made); 8 Quality overlay: information only (the dominant label, ACK edges left out, reflection estimate, recessive width tBit(Bus), what is
left out of the grade by design); 9 Sources and what was not read. The full text of every page is in `docs/custom-features-ko.md` (Korean) and in `eye_study.c` (English).

**Not done (and why).** The live measured value (Dom / Rec, tBit(Bus)) next to a spec range was not added: the setup page has no quality state and the pages are a reference; the same numbers are one tap away on the Quality overlay. A tap-to-scroll
or swipe was not added (paged, as the other pages are). No MCP tool.

**Tests.** `host_tests/test_study.c` (385 153 checks): every line inside the panel with its tag (font_3 width + gap + tag width <= 776 px), the legend in font_2 and every tag explained in it, each page inside the body area, ASCII only, plain text
lines without numbers, a tag from the set on every spec line and every class used, no 1999-only value (ns/m, 40 m, 0.3 m, cable / termination triples) under `[2016]`, Keysight lines `[vendor]`, bench values `[meas]`, 0.66 c / mask width / data-phase sample
point / FD stub / not-read documents `[?]`, the key ISO values present as in section G, the clamp (walking 27 steps forward and back), the grey ends, every pixel of the 800 x 480 screen against the button rectangles, the header text before Back;
`test_ui.c` the Study button against the setup page's rows and buttons. Host render: `host_tests/study_shot.c` (`make study_shot`, not in `all`) draws a page with `eye_study_ui.c` and the Settings screen's own page helpers (the link ignores
the symbols those helpers' other pages need); pictures `docs/plans/quality-shots/study_0.4.18_p1.png` .. `p9.png` were opened and read (text and tags in place, the grey Next on page 9, the pressed Close). They are host renders, not the panel.
**To check on the panel**: the Study button's position and touch, Prev / Next / Close and Back, the grey ends, the font's readability and the line pitch, the tag colours (`[2nd]` light grey against `[fw]` light blue), the return to the setup page.


## 24. Field install check: no-signal gate, line levels, event log, install hints, recessive width by bit recovery (fw 0.4.19, protocol 1.42; information only; not benched)

**Purpose.** A field install check of a CAN FD bus: is the bus physically healthy at the tap point, and if not, which cause is likely (termination, wiring, ground / supply noise, stubs, wrong rate), including faults that come and go.
Advanced analysis is out of scope. Everything below is **information only**: it never changes the GOOD / WARN / BAD grade, the margin, the mask, the verdict or any value that existed before 0.4.19, with **one** exception that fixes a wrong
grade (item 1). The thresholds carry a source tag: **[2016]** ISO 11898-2:2016 (read in the primary text: Table 2 dominant, Table 5 recessive, Table 8 receiver thresholds), **[meas]** this bench's captures of 2026-12-20, **[fw]** a firmware heuristic.

**1. No signal is N/A, not BAD (`ns_step`, gate `EYE_QG_NOSIG` 7, badge `N/A - no signal`).** Rule: a capture has a signal when it has at least 2 edges and an excursion (maximum minus minimum of VDiff after the record guard) of at least
`EYE_NS_SWING_DIFF_MV` 900 mV (differential, the dominant receiver threshold of Table 8 [2016]) or `EYE_NS_SWING_SE_MV` 400 mV (single-ended, [fw]). `EYE_NS_CLOSE` 32 captures in a row without a signal close the gate (hysteresis [fw]); the
first capture with a signal opens it. The gate is the **first** reason (before Auto, cool-down, clip, rate, no data phase, collecting): a dead bus is "no signal" before it is anything else. A no-edge record does not enter the stale
counters as a grade input. Two cases the 0.4.17 sets showed: the dead bus at 8 Mbit/s (noise of 7 codes, 12 records of which one holds a frame) graded BAD; the 5 Mbit/s rate-lock set graded as a bad bus. Now the dead bus is `N/A - no signal` once 32 records
in a row are dead (a frame between them starts the count again: a bus with sparse traffic never shows N/A), and the rate-lock set (it has a signal) is `N/A - rate mismatch` with the `rate_mismatch` hint. Healthy sets reach a run of at most 1. A bus
that goes dead after a signal was seen logs one `no_signal` event when the gate closes; a bus that never had a signal logs none (nothing was lost).

**2. Recessive bit width by bit recovery (`recw_add`, `eye_edge.k1`).** Only a run the engine's own bit recovery decodes as **exactly one** recessive bit is counted: a falling and the next rising edge, both on the bit grid of the run fit (`use`),
one bit apart (`k1`). Its width is still measured on VDiff (falling edge through 500 mV, rising edge through 900 mV, Figure 5) by a search from half a bit before the falling edge to half a bit after the rising one. `rw_nr` counts the
single bits whose VDiff never fell below 500 mV in that search (no width is taken for them; shown as "single bits not reached"). Before (0.4.17..0.4.18) every pulse of 0.5 .. 1.5 bits counted, which on the 6.30 m line at 8 Mbit/s also took a
two-bit pulse (the plateau of the first reflection stretches it to about 1.46 UI). The guard of 2 samples, the ACK-edge exclusion, the 20 pulses before a value, the tiers (Tables 13 / 14 within 2 %) and the caveat of section 22 are unchanged.

**3. CAN_H / CAN_L levels and common mode (`lines_add` / `lines_fill`).** Per capture, on VDiff, the samples of a run of one state (dominant: at or above 900 mV; recessive: -500 .. +500 mV; swapped: at or below -900 mV; thresholds of Table 8 [2016])
that lie further than a guard from either end of the run (a quarter of the shown bit, at least 2 samples [fw]: the edges and the ringing after them are left out) are counted, clipped samples (code 0 / 255) are skipped. For each of the two states: CAN_H, CAN_L and the common
mode (CAN_H + CAN_L) / 2 as mean, min, max, p5 and p95 (20 mV histogram bins for each of the three, the common mode's as 40 mV bins of the sum; percentiles are bin centres, so ordered only to within one bin; mean, min and max are exact) in mV at the probe tip, from the channels' lookup tables. A state is shown from `EYE_LN_MIN_N` 256 settled
samples [fw]. The means are compared with the ISO ranges, **as hints only**: recessive CAN_H and CAN_L 2.0 .. 3.0 V (Table 5), dominant CAN_H 2.75 .. 4.5 V and CAN_L 0.5 .. 2.25 V (Table 2, RL 50 .. 65 ohm); a mean outside by more than
`EYE_LN_TOL_MV` 100 mV [fw] is marked `OUT H` / `OUT L` / `OUT H+L`. **Absolute accuracy is limited**: the scope's zero error is a few codes and a code is about 36 mV with 10X probes (the percentiles are on 20 mV bins), so the levels are good to tens of mV up
to about 0.1 V; a level within 0.1 V of a range limit is not a finding. Differential probe only: single-ended shows `n/a (single-ended)`. `swap_n` counts settled samples of the swapped state (CAN_H more than 0.9 V below CAN_L).

**4. Intermittent failure event log (`events_step`).** A capture is an **event** when (a) it has mask or limit hits while the gate is OK or collecting (kind 1), (b) the no-signal gate just closed after a signal was seen (kind 2), or (c) its dominant
differential or one of its common modes (own settled samples at least `EYE_EV_CAP_N` 64 [fw]) is `EYE_EV_STEP_MV` 250 mV [meas, fw: the healthy sets move under 60 mV] away from everything counted before it (at least `EYE_EV_REF_N` 4096 reference samples [fw]) (kind 4); the
log keeps 16 (`EYE_EV_N`), newest first, with time since the counters were cleared (ms; the first capture after the reset is 0, `eye_state.now_ms` = the 1 ms tick), capture counter, hits, worst margin of that capture (at most +100 %), dominant / recessive differential and
common mode; plus the total, the first and the last event time. The **raw record of the capture with the most hits** (a tie keeps the first) is kept (2 x 16384 samples, 32 KB; the link map has about 9.4 MB of headroom) and read by MCP `scope_canfd_eye_worst_capture`
(EYE_READ_MAP what 2). Everything is cleared with the counters (`eye_clear_counts`). The no-signal event and the level event need no mask; hits need the mask test.

**5. Install hints (`eye_hints`; at most 4, most severe first, code order = severity).**

| # | code | fires when | threshold (source) | device text (English ASCII) |
|---|---|---|---|---|
| 1 | `no_signal` | gate no signal | 32 captures, 900 / 400 mV [2016] / [fw] | `[fw] No signal: bus off or idle, probes off the bus, wrong channel` |
| 2 | `rate_mismatch` | gate RATE or NODATA | the existing gate [fw] | `[fw] Bit rate does not fit the bus: check the nominal / data rate` |
| 3 | `lines_swapped` | swapped samples at least 256 and more than the dominant ones | VDiff <= -900 mV [2016] | `[2016] CAN_H reads below CAN_L: probes or CH1 / CH2 swapped` |
| 4 | `line_level` | a mean outside its ISO range by more than 100 mV | Table 2 / Table 5 ranges [2016], tolerance [fw] | `[2016] A line level is outside the ISO range (see OUT above)` |
| 5 | `termination_high` | dominant CAN_H - CAN_L at or above 2700 mV | midway between 2.38 V (two terminations) and 2.97 V (one removed) [meas]; Table 2 maximum 3.0 V | `[meas] Dominant 2.98 V, 2.4 V expected: a termination missing?` |
| 6 | `load_heavy` | dominant differential under 2000 mV | Table 2 nominal 2.0 V (minimum 1.5 V) [2016] | `[2016] Dominant X V under 2.0 V: extra termination or heavy load?` |
| 7 | `common_mode` | a state's p5 .. p95 common-mode spread at or above 200 mV, or the two states' common modes 250 mV apart | healthy 40 .. 100 mV spread, noisy set 300 mV; healthy shift under 60 mV [meas] | `[meas] Common mode noisy or shifted: ground / supply noise, stub` |
| 8 | `reflection_step` | an existing Rec > Dom reflection step of at least 100 per mille of the swing and, at 2 Mbit/s and below, an estimated distance of at least 3.0 m | step 100 [fw]; distance 3.0 m [meas] (the healthy 1.52 m line reads 1.5 m) | `[fw] Reflection step at ~6.3 m: stub or unterminated branch?` (the distance only up to 2 Mbit/s) |
| 9 | `events` | at least one event logged | [fw] | `[fw] Events logged: the fault comes and goes (loose contact?)` |

A hint is a pointer to a likely cause, never a verdict (the screen says so). MCP `quality.install_hints` = [{code, text, basis}] with the rule, the numbers and the tags of every threshold in `basis`. The 2.4 V in hint 5 is the measured value of the two-termination
bench line, a [meas] number, not a requirement of the standard.

**Screen.** The Quality button cycles off -> page 1 (the 0.4.18 panel, plus a grey `1/2` right aligned in its title line; titles were checked to leave `UI_EYE_Q_TAG_W` 30 px free) -> page 2 `Install check` (`2/2`) -> off; the bottom button row is unchanged. Page 2
(same panel, x 300 y 104 w 427 h 278, lines <= 88 characters and <= `UI_EYE_Q_W - 20` px, 237 of 276 usable px used): the title, one line per state (`Dom  H 3.959 V (3.91-4.03)  L 1.615 V (1.59-1.63)  in range`, `OUT H` and so on in amber), the common mode (`Dom 2.787 V  Rec 2.743 V  spread 80 / 80 mV`),
the ISO ranges, the accuracy line, `Rec width: n=122, single bits not reached: 0`, `Events N, first t=..s, last t=..s` (amber when N > 0), the worst-capture line, the hint heading and up to four hints in amber with their tags. English ASCII on the device; the Korean mirror of
every hint text and rule is in `docs/custom-features-ko.md`. Rendered on the host with `eye_shot` (`overlay` / `overlay2`) and the pictures opened: `docs/plans/quality-shots/install_0.4.19_{2M_152cm,8M_630cm,2M_oneterm,8M_nosignal}_page{1,2}.png`; nothing of the overlay differs from the
render without it at y >= 435 except the Quality button's own highlight (x 462 .. 545), the panel ends at y 381.

**Wire / MCP.** Protocol 1.42, `docs/protocol.md` row 85: EYE_GET_QUALITY 160 -> 664 bytes (appended), gate 7, EYE_SET_QUALITY overlay 2, EYE_READ_MAP what 2. MCP `quality.lines`, `quality.events`, `quality.install_check`, `quality.install_hints`, `recessive_width.not_reached`, tool
`scope_canfd_eye_worst_capture`, `quality_overlay` 0 / 1 / 2; a firmware before 1.42 gives state `n/a` with a reason that names fw 0.4.19.

**Offline table** (the real captures of 2026-12-20, the engine = C bit for bit; 12 records per case of the fixtures `eye_install_*.npz`, `eye_recw_caps.npz`; levels in V at the probe tip; widths from the 12 records, the complete sets in the next table):

| case | records | gate | dominant H / L (dd) | recessive H / L | common mode dom / rec | spread dom / rec mV | hints | events | recessive width n / not reached, mean |
|---|---|---|---|---|---|---|---|---|---|
| 152 cm 2M | 12 | ok | 3.959 / 1.615 (2.344) | 2.781 / 2.705 | 2.787 / 2.743 | 80 / 80 | none | 0 | 122 / 0, 488.6 ns |
| 152 cm 5M | 12 | ok | 3.960 / 1.612 (2.348) | 2.778 / 2.701 | 2.786 / 2.739 | 80 / 100 | none | 0 | 230 / 0, 187.5 ns |
| 152 cm 8M | 12 | ok | 3.961 / 1.610 (2.351) | 2.778 / 2.701 | 2.785 / 2.739 | 80 / 100 | none | 0 | 386 / 0, 111.1 ns |
| 6.30 m 2M | 12 | ok | 3.968 / 1.619 (2.349) | 2.787 / 2.726 | 2.794 / 2.757 | 40 / 100 | reflection_step | 0 | 95 / 0, 433.6 ns |
| 6.30 m 5M | 12 | ok | 3.966 / 1.627 (2.339) | 2.798 / 2.733 | 2.796 / 2.766 | 40 / 100 | none | 0 | 225 / 0, 132.6 ns |
| 6.30 m 8M | 12 | ok | 3.964 / 1.650 (2.314) | 2.811 / 2.749 | 2.807 / 2.780 | 40 / 100 | none | 0 | 304 / 0, 56.0 ns |
| one termination 2M | 12 | ok | 4.281 / 1.297 (2.984) | 2.786 / 2.717 | 2.789 / 2.752 | 40 / 80 | termination_high, reflection_step | 0 | 114 / 0, 345.1 ns |
| dead bus 8M | 44 | N/A - no signal | no dominant state | 2.827 / 2.731 | - / 2.779 | - / 140 | no_signal | 0 | 0 / 0 |
| 152 cm 8M, then 40 dead records | 52 | N/A - no signal | 3.961 / 1.610 (2.351) | 2.820 / 2.727 | 2.785 / 2.774 | 80 / 140 | no_signal, events | 1 (no_signal) | 386 / 0 |
| rate lock 5M (a bus that is not at 5M) | 12 | N/A - rate mismatch | 4.205 / 1.335 (2.870) | 2.874 / 2.772 | 2.770 / 2.823 | 120 / 320 | rate_mismatch, termination_high, common_mode | 0 | 0 / 0 |

Recessive width, 0.4.17 against 0.4.19 on the complete sets (Python engine; the 152 cm line `short1m_2026-12-20`, the 6.30 m line `long630_fw0.4.18_2026-12-20`, 120 records per rate, n / min / mean / max ns):

| set | 0.4.17 | 0.4.19 | not reached |
|---|---|---|---|
| 152 cm 2M | 985, 487.3 / 488.6 / 490.5 | identical | 0 |
| 152 cm 5M | 2575, 184.8 / 187.4 / 189.1 | identical | 0 |
| 152 cm 8M | 4084, 109.1 / 111.2 / 113.3 | identical | 0 |
| 6.30 m 2M | 1011, 431.4 / 433.7 / 438.1 | identical | 0 |
| 6.30 m 5M | 2618, 128.8 / 132.5 / 137.0 | identical | 0 |
| 6.30 m 8M | 1783, 179.6 / 183.2 / 186.9 (two-bit pulses counted as one) | **3658, 50.7 / 55.9 / 59.4** (the 6.30 m line is about 55 ns narrower than the 152 cm line at every rate) | 0 |
| unverified-termination 2M | 1623, 340.0 / 350.5 / 358.1 | identical | 0 |
| unverified-termination 5M (rate lock) | 1880 | 0 (rate mismatch: no bit grid, nothing counted) | 0 |
| unverified-termination 8M (dead bus) | 0 | 0 | 0 |

Observations to keep honest: the hint `reflection_step` also fires on the **healthy** 6.30 m line at 2M (a real step at the line's far end, pointing at about 6.3 m) and on the one-termination line; above 2 Mbit/s it never fires (no step is detected there; the first 0.4.19 build fired it on every healthy bus at 5M and 8M, found on the bench and fixed before the push): it points at an impedance step, not at a fault, and a long healthy line can show one;
`termination_high` is the one that separates one termination (dd 2.98 V) from two (dd 2.34 V, hint threshold 2.70 V). The common mode and the swap hint were exercised on the noisy rate-lock set and synthetically only; no bench set has swapped probes.

**Tests.** C: `test_eye.c` `test_install_check` (healthy lines and the guard, one termination, extra load, a dominant common-mode shift, swapped channels, 31 versus 32 dead records, the closing event, reopening without an event, a bus that was never alive, a level step event
with its time, the 16-event ring, the wire offsets, the counters' reset, the worst record: kept only with hits, the record byte for byte, a later clean record does not replace it), `test_recw` (bit recovery), `test_ui.c` `test_eye_quality_page2` (every page-2 line within 88 characters and the panel's
width at the extremes, a tag on every hint, ASCII only, the page's height, the page tag against every page-1 title, the no-signal badge), `test_session.c` (1.42, 664 bytes, overlay 2 / 3, READ_MAP what 2: empty, 6 samples, clamps, past the end), the vectors. Python: `test_canfd_eye_install.py` (C = Python
on the real fixtures including the worst record, all gate / hint / event rules, the wire layout, old bodies, single-ended, simulator, tools), `test_canfd_eye_recwidth.py` (bit recovery, not reached), `test_integration.py` (every constant of this chapter is the same number in `eye_core.h` and `canfd_eye.py`).
**Unchanged:** the Classic golden hash 0x3B7C80A1 and every eye render without the overlay; the overlay pixels differ from 0.4.18 by the `1/2` tag on page 1 (`test_screen_overlay_dims_to_a_sixteenth` now compares the margin below the tag), and the Study pages needed no change (no statement became wrong).

**Not benched / limits.** Nothing was run on the scope or on a bus; every value above is from recorded captures on the host. The panel's fonts, layout and the touch cycle are unchecked. Absolute level accuracy is limited (above). The hint thresholds are fitted to a few bench sets (one bench, one cable, one transceiver
type): `[meas]` thresholds are not standards. The ISO ranges apply to a transmitter's output under the standard's test load, a bus node is not that circuit. The swap and common-mode shift rules were not seen on real captures of a fault. A level step below 250 mV is not an event; a bus whose only traffic is sparse never reaches N/A.
The raw worst record is kept while the gate is OK or collecting only. ISO 11898-2:2024 was not read.


## 25. Eye defaults re-runs Auto setup (fw 0.4.20, protocol 1.42 unchanged; not benched)

**Observed (fw 0.4.19, scope).** With the eye running on a 5 Mb/s bus, the setup page's **Eye defaults** gave nominal phase, 700 mV / 100 mV, range -1000 .. 3000 mV and the same rates back,
but `auto_status` held only `PRESET | TRIGGER` (0x21): nothing measured again. The screen said "N/A - rate mismatch" / "Bit rate off: fixed clock used", the nominal phase folded the 5 Mb/s
data edges into a closed eye (width 0.000 UI, margin -95 %, BAD). An exit and a start gave phase data, threshold 1.23 V, hysteresis 0.23 V, range -1100 .. 3600 mV, GOOD.

**Cause.** Auto setup is armed in exactly one place: `pc_eye_ctrl` (`pc_cmds.c`) on a **start from off** (`EYE_A_START`, state before OFF, state after not OFF): the acquisition preset
(`pc_eye_auto_preset`) and `auto_status = PRESET | MEASURING`; `eye_set_cfg` then forgets the levels (`MEASURING` without `LEVELS`) and `auto_measure` / `auto_rate_step` run on the next
captures. `EYE_M_DEFAULTS` goes through `pc_eye_cfg_apply` -> `eye_cfg_merge`, which only ends things: it keeps the engine's status, drops `MEASURING | LEVELS | NO_SIGNAL | MASK_WARN | RATE_FAIL`
and sets the map and counters to be cleared (the status that is left is the old `PRESET | TRIGGER`). Nothing in that path touches the acquisition: the trigger (mode, level, record) stays as
the user left it, so a trigger mode of Normal stays Normal (the T chip is `scopesettings.triggermode`; only a start writes Auto there). The "Trigger set" in the status was the old bit.

**Change.** `pc_eye_defaults_rearm(s, mask)` (`pc_cmds.c`), called after an accepted request by the on-device defaults (`eye_setup.c`) and by `h_eye_set_cfg` (the host): when the mask has
`EYE_M_DEFAULTS`, none of `LEVELS | RANGE | RATES | PHASE` (those are by hand and win, their own cancel rules stay), and the eye is not OFF, it does what a start does through the shared
`pc_eye_auto_arm`: status `PRESET | MEASURING` (or 0 with Auto setup off), and `pc_eye_auto_preset` when the eye is RUNNING (a paused or finished eye keeps its acquisition: the preset would
restart the scope under it). `pc_eye_ctrl` uses the same helper, so a start and a re-arm cannot drift apart. No wire field, no protocol minor; the simulator does the same in
`_cmd_eye_set_cfg`.

**What stays.** The rates in force stay (as since 0.4.6), `rate_hand` and the hand flags are cleared by the defaults as before, hand-set settings in the same request cancel as before,
a defaults request that the merge refuses writes nothing and arms nothing, and defaults on an eye that is off only change the settings (the next start arms Auto setup).

**Tests.** `test_session.c` `test_eye_defaults_rearm`: a 500 kb/s / 5 Mb/s bus (synthetic frames at 200 MS/s, not a recording) read by Auto setup after a start (levels, 5 Mb/s, phase data, threshold about 1 V); the
touch path (`ui_eye_defaults_req` + `pc_eye_cfg_apply` + `pc_eye_defaults_rearm`) with the trigger left on Normal: status `PRESET | MEASURING`, trigger Auto, preset applied, then the next captures reach
`PRESET | LEVELS | TRIGGER`, phase data, 5 Mb/s, threshold and hysteresis from the bus; the host's `EYE_SET_CFG` defaults the same; defaults with levels in the same request arm nothing; a paused eye is armed
and its acquisition untouched; Auto setup off stays 0. Before the change 15 of these checks fail (status 0x21 stays, trigger 2, phase nominal). mcp: `test_canfd_eye_sim.py`
`test_defaults_on_a_running_eye_run_auto_setup_again` (simulator, same rules).

**Not verified.** Nothing ran on the scope: the on-device Eye defaults button's confirm dialog, the screen after it and the real acquisition restart are untested; on a real bus the rate read takes
about the same captures as after a start (a few seconds).
