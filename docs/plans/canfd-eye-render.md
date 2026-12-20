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

**Persistence (research only, not implemented; the configuration stays RAM only, defaults at boot)**: the settings record
(SD sector 709, 256 words, version + checksum over words 2..255, `settings_check.c` validates every field) is the only
place the firmware already saves to at power-off and restores at boot. Words 204..206 look unused (202 / 203 trigger Type,
207 filter, 208..216 spectrum / phosphor / UI / Bode, 217..223 measures, 224..255 life record; to be confirmed by a grep
before use), enough for rates (two 3-bit indices), probe, phase, clock, sample point and flags; the 64-byte CFG would not
fit, so only the few fields worth keeping. A change needs a settings-save tracking hook (settings_seq), a restore with a
range check in `srec_check_fields`, and a fresh checksum; since the version word stays, an older firmware ignores the words
(it keeps unknown words). Risks: a bad or stale word must not reject the whole record (it would reset every setting, as
the checksum / field check refuses it whole), so the new words are validated on restore only and fall back to the defaults
without failing the record (as words 202..223 do); the power-off ISR write is the only save (a crash or battery pull loses
the change); a saved data rate would hide a bus change (the P3 estimate still corrects it unless the saved rate counts as
hand-set); SPI flash (the commented-out `sys_spi_flash_write(0x001FD000)` path) is not used by this firmware and would
wear and risk the boot area, a FAT file would need f_open at boot (about 4 s was measured for a similar probe, section
on quiet boot) and a FAT partition that may be absent. Recommendation: sector 709 words 204..206.

Also to decide after the bench: re-centre the default mask on the measured threshold when it was never changed (today a
warning only).

**To check on the panel**: the preset on the real FPGA (200 MS/s with 16382 samples, the Auto trigger's rate, the
trigger level written after a fold), the levels on a real bus (CANH / CANL single-ended and differential, idle bus,
bus off), the line's position and colour, and that the Setup row and the touch Start take the same path.

Tests: `host_tests/test_eye.c` `test_auto_setup` (two-level cases, levels, engine on rendered frames: trigger code
178, no-signal at 8 / 64, merge and wire), `host_tests/test_session.c` `test_eye_auto_preset` (preset on the mock HAL,
resume, off, probe CH2, byte 63 ignored in a request), `host_tests/test_ui.c` (row, toggle, texts),
`mcp/tests/test_canfd_eye.py` (C = Python: five bus cases, no signal, the pure functions, merge),
`mcp/tests/test_canfd_eye_sim.py` (simulator preset and levels, cancel, tools, scope_capture keeps RUN).

## 11. Rate presets (owner request, fw 0.4.6; not benched)

**Why**: the settings that depend on the bit rates (sample points, sample-point tolerance, mask width) were fixed values for
500 kb/s / 2 Mb/s, and Defaults put the rates back to 2 Mb/s too, so an 8 Mb/s bus needed hand tuning and a Defaults tap
brought the grid mismatch back. Now a rate pair has a preset, the preset is applied as one set, and a value the user
changed stays.

**Table** (`eye_preset_for`, `eye_core.c`; Python `preset_for`; values [U], engineering starting points, not from ISO 11898 /
CiA 601; the measured window and `sp_rec` are the reference once a signal is there):

| data rate (class) | UI at 200 MS/s | sp_data | tolerance | mask half width | corner |
|---|---|---|---|---|---|
| <= 1.5 Mb/s (the nominal rate when no data phase) | 200 samples | 80 % | 1000 ppm | 15 % | 5 % |
| 2 Mb/s (<= 3) | 100 | 75 % (the old fixed default) | 1000 ppm | 15 % | 5 % |
| 4 Mb/s (<= 4.5) | 50 | 70 % | 1500 ppm | 13 % | 4.5 % |
| 5 Mb/s (<= 6.5) | 40 | 70 % | 2000 ppm | 12 % | 4 % |
| 8 Mb/s (above) | 25 | 65 % | 3000 ppm | 10 % | 3 % |

The nominal sample point is 80 % for every nominal rate. 500 kb/s / 2 Mb/s equals the fixed defaults, so `eye_cfg_defaults`
and the Classic golden / verdict tests are unchanged. Reasons: the transceiver and bus delay is a fixed time, so it is a
larger part of a short UI (earlier sample point); the 30 MHz front end's rise time (about 12 ns [U]) is 1 % of a 1 Mb/s UI
and 10 % of an 8 Mb/s one, so more samples sit on the edges (larger tolerance, narrower mask). The simulator (ringing 0.2,
jitter 2 ns, noise 12 mV) opens the eye at every rate with the old fixed values too (width 0.97 .. 0.78 UI at 1 .. 8 Mb/s,
window 16 .. 115 to 989 .. 895 per mille), so the table is a convention, not a fit to measured data. Not in the table (not
rate dependent): threshold, hysteresis, band, range, mask centre / height (probe defaults and Auto setup's levels),
acquisition filter (Auto setup turns it off), display style. There is no eye-width pass limit; the mask is it.

**Rule**: `eye_preset_follow` on every rate change (EYE_SET_CFG with RATES, the touch rate rows, Auto setup's rate estimate):
a setting that still equals the OLD rates' preset moves to the NEW rates' preset; one that differs stays. "Set by hand" is
"differs from the preset of the rates in force" (`eye_preset_hand`): no flag and no wire byte, so every writer, a reboot and
the host see the same state. A value written equal to the preset is therefore not by hand (per-item restore = write the
preset's value; `restore_preset` in MCP). Written together (RATES with a setting in one request) the rates go first and the
setting as sent decides. A merged result that fails `eye_cfg_check` is refused as before (for example a hand-set wide mask
that no longer fits around an earlier sample point).

**Defaults** (EYE_SET_CFG mask 12, the setup page's Eye defaults, MCP `defaults=true`): the rates in force are kept; every
other field goes to the probe mode's default and the five rate-dependent ones to the preset; `rate_hand` ends (Auto setup
follows the bus again); the map and counters clear; the confirmation dialog stays. Earlier firmware put the rates back to
500 kb/s / 2 Mb/s: a host that wants that sends RATES with the request. A DEFAULTS | RATES request counts a data rate that
differs from the one in force as set by hand.

**Preview** (touch): a - / + on Nominal rate or Data rate shows the dialog "Preset for 500 kb/s / 8 Mb/s" (sample points,
tolerance, mask width and corner the new rates bring, and which settings stay because they are by hand) with Cancel / Apply
(`ui_eye_preset_dialog`, pure and host-tested; the merge is `eye_cfg_merge`, the same as Apply runs). Apply sends the one
RATES request; Cancel changes nothing. A step that changes none of the five applies at once. The Sample point and Mask rows
show `(hand)` after a value that is not the preset's; the page's info line is the legend. No per-item restore on the page (no
room next to the rows): the whole page's Eye defaults, per item through MCP.

**MCP**: `scope_canfd_eye_config` fills the dependent settings when only `data_bps` / `nominal_bps` is given; the answer's
`preset` has `values`, `applied` (name -> [before, after], what this call moved), `by_hand` (value and the preset's value),
plus a caveat; `restore_preset` takes the five names or `all`; `scope_canfd_eye_result` `config.preset_by_hand`.
Firmware before 0.4.6 reports no `preset`.

**Start from off is a new test** (finding of the same request, fixed in 0.4.6): the eye screen counted on after Exit and
Start. By design `Exit` keeps the data readable ("until the next start or reset", `canfd-eye-design.md` section 7.4), but
nothing cleared it at the next start; only Auto setup clears when it finds the levels (a second or two later, and only
when it finds them or the rate changes; with Auto setup off never). So after Exit -> Start the old Wfm count showed
until then. Now `ui_eye_ctrl_plan` clears map and counters on a start from off (both touch and EYE_CTRL start, one function);
a resume from paused keeps them; Reset and Exit as before.

Tests: `test_eye.c` `test_presets` (table, follow, by hand, per-item restore by value, Defaults), the engine case in
`test_auto_rate`; `test_ui.c` (dialog texts and widths, `(hand)` rows, no dialog for a neutral step, plan: clear on start from
off); `test_session.c` (wire: presets, Defaults keep the rates, start clears); `mcp/tests/test_canfd_eye.py` (table, merge =
the C rules; Auto setup's case C = Python); `test_canfd_eye_sim.py` (tool answers, restore, defaults, estimate -> preset, new test on
start).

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
edges. A bus with classic frames (all at the nominal rate) fills it. To change that, the pretrigger would have to cover 8
nominal bits (3200 samples at 500 kb/s); not done.

Tests: `test_eye.c` `test_auto_hand_marks` (marks, mask following, engine), `test_auto_levels` (mask), `test_auto_rate` (phase
flip, kept by hand); `test_ui.c` (note texts, 88-character combinations); `test_session.c` (flags 2 / 3 over the wire);
`mcp/tests` (merge like C, C = Python for the three flag cases, simulator: mask / phase follow, kept by hand, defaults, tools).

