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

0 = Graded heat, log, Glow, guides on; saved with the core settings since fw 0.4.8 (section 13), so a boot starts as the last session ended. Trace is three values in two bits: Glow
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

- **해결됨 (0.4.14)** (ACK edge filter, section 19). Short dark strokes right of the crossing, rising from the recessive rail to about 0.5-0.7 V and stopping (5 Mb/s,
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
