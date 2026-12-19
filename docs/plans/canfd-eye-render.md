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

- **Lines** (fold, map content only): consecutive samples of a run are joined with an integer DDA line (minor-axis
  cell q_k = floor((2ka + n) / (2n))); every crossed cell gets +1, the start cell excluded so a sample is counted
  once; the first sample of a run is a dot; rows beyond the map clamp to just outside it. This is the "vectors"
  model of digital persistence scopes. Counters, mask hits, limit hits, eye height / width, TIE and the sample-point
  window are computed from the samples, as before: identical in both modes (tested); only `map.max` differs.
- **Tone**: log2 in Q8 (CLZ plus a 64-entry table) of count against a top value = the 99.5th percentile of lit cells
  (128-bin histogram over log2), capped at `map_max`. One hit maps to step 1, the top to step `EYE_LEVELS` (32,
  compile-time constant). Bit 2 LINEAR uses count / top instead.
- **Palette**: 32 steps from a 256-entry RGB565 table; heat (Keysight-like: dark blue, cyan, green, yellow, red, white
  core), green phosphor, teal (black, teal, cyan, green, lime, white top). Luma and value are monotonic (tested). Red
  shades are not used for anything but the heat core; mask hits are magenta `0xF81F`.
- **Vertical spread** (render only): [1 2 1] / 4 over rows. At 1 V/div with a 10x probe the ADC code is about 40 mV,
  so CH1 - CH2 lands on every other 20 mV row; the spread fills the gaps. Bit 3 SHARP turns it off.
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
| 3 | no vertical spread |
| 4 | Classic render (switching it clears the map only, effect MAP_CLEARED) |
| 5 | no decision guides (Graded) |

Render, palette, intensity and guides are separate bits (orthogonal). Touch: setup row "Display" cycles Graded heat,
green, teal, Classic and row "Guides" toggles on / off (the page has one free slot, so render and palette share a
row), both through `pc_eye_cfg_apply`. MCP: `scope_canfd_eye_config(render, palette, intensity, guides)`, echoed in the config; `scope_canfd_eye_image` paints in the
configured mode, pixel for pixel as the C renderer (test).

## 4. Persistence

Unchanged: 1 / 5 / 20 s first-order decay with dither, or infinite (cumulative, saturating at 65535). The log tone map
with a percentile top keeps a decaying map's contrast stable. Lines put more counts into the map per capture
(lit cells 1.1-2.1x), which shortens the time to saturation in infinite mode; saturation is tested (no u16 overflow).

## 5. Cost (host x86, -O2; ARM to bench via `pass_ms`)

| | Classic | Graded |
|---|---|---|
| fold per capture, 2M / 5M | 80 / 104 us | 153 / 190 us |
| render per frame | 46-48 us | 118 us + 33 us percentile |

Estimate on the F1C100s: Classic 2-3 ms, Graded 6-8 ms per frame; fold about 1 -> 3 ms per capture, against a UI pass
of 30-60 ms. `eye_core.o` text 19,696 B (GCC10 -O3).

## 6. Real-device observations explained

- Thick green line at the threshold in the MCP image: the 4-px usable-SP bar of the Python renderer, now a thin bracket.
- Horizontal banding of the rails: 40 mV ADC codes on 20 mV rows (section 2, vertical spread).
- About 7 % of captures used at 5 Mb/s: the record (about 80 us) is shorter than a 64-byte data phase (110 us or more),
  so most captures lack a started-and-ended data run. Suggestions only, not done: fold partial data runs, a longer
  record or a lower sample rate, a trigger on BRS.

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

`pass_ms` with Graded at 5M and 8M, readability of faint steps and labels, legend placement against the numbers,
the Display row, the CTRL label following a host rate change, "Accumulating..." vs "No edges".

Tests: `host_tests/test_eye.c` (Classic golden hash = old code, step / log / saturation / line cells, results
identical in both modes), `host_tests/test_ui.c`, `mcp/tests/test_canfd_eye.py` (C = Python pixels). Comparison PNGs:
`work/p4_eye_png_new/` (per scenario `*_compare.png`; `ab_classic_graded_2M_5M_8M.png` the same seeded captures
folded in both modes with waveforms, captures, p99.5 top and map max in the captions; `lut_32_64_128.png` the same map
and top at 32 / 64 / 128 steps; `gamma_0.6_1.0_1.3.png`).
