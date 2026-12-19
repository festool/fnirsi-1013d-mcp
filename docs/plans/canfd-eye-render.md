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
  - Glow (display only): each cell is painted with the 3 x 3 kernel [1 2 1] x [1 2 1] / 16 of the map, rounded up.
    Exactly the cells within one cell of a measured cell are lit (tested in C and Python: lit set = 3 x 3 dilation of
    the measured cells, no other cell), a single hit is a faint 3 x 3 spot at step 1, overlaps grade up on the log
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

0 = Graded heat, log, Glow, guides on; RAM only, so every boot starts there. Trace is three values in two bits: Glow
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

- Short dark strokes right of the crossing, rising from the recessive rail to about 0.5-0.7 V and stopping (5 Mb/s,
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
pretrigger 1500, trigger mode **Auto** (records keep coming with no traffic or a wrong level: the eye aligns on its
own recovered clock, not on the trigger), source CH1 rising (diff and CH1: CANH rises into dominant) or CH2 falling
(probe CH2: CANL falls), time/div index 28 (500 ns/div) at 200 MS/s (divider 0), RUN. The trigger level is left for P2.

**P2 levels** (`eye_core.c`, pure functions, Python mirror bit-exact through `eye_cli`): every capture while MEASURING
builds a 512-bin histogram of the probe's mV (16 mV bins from -2048 mV) and a 256-bin histogram of the trigger
channel's codes. `eye_two_levels`: window sums over 5 bins, the larger peak, the second one maximising window x
distance^2 at least 300 mV (19 bins; trigger: 8 codes) away, holding >= 1/32 of the samples, with a valley (the lowest
window between them at most half the second); each level = the centroid of the 9 bins around its peak. Recessive /
dominant then give (`eye_auto_levels`): threshold midway (50 % of the swing), hysteresis 10 % of the swing (20 .. 2000
mV), band = threshold +- 10 %, range half a swing beyond each level rounded out to 100 mV; the trigger level midway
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

**P3 (proposal, not done)**: estimate data_bps from the captures (the shortest stable edge interval in the data
phase, its histogram of multiples, snapped to the usual rates 1 / 2 / 4 / 5 / 8 Mb/s) and propose it, not set it;
the nominal rate the same way from the arbitration phase. Also to decide after the bench: re-centre the default mask
on the measured threshold when it was never changed (today a warning only).

**To check on the panel**: the preset on the real FPGA (200 MS/s with 16382 samples, the Auto trigger's rate, the
trigger level written after a fold), the levels on a real bus (CANH / CANL single-ended and differential, idle bus,
bus off), the line's position and colour, and that the Setup row and the touch Start take the same path.

Tests: `host_tests/test_eye.c` `test_auto_setup` (two-level cases, levels, engine on rendered frames: trigger code
178, no-signal at 8 / 64, merge and wire), `host_tests/test_session.c` `test_eye_auto_preset` (preset on the mock HAL,
resume, off, probe CH2, byte 63 ignored in a request), `host_tests/test_ui.c` (row, toggle, texts),
`mcp/tests/test_canfd_eye.py` (C = Python: five bus cases, no signal, the pure functions, merge),
`mcp/tests/test_canfd_eye_sim.py` (simulator preset and levels, cancel, tools, scope_capture keeps RUN).
