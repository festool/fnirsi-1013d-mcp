# Glow kernel A/B (CAN FD eye display)

**Decision (owner, 2026-12-20): kernel k replaces the installed kernel b in fw 0.4.10.** The A/B itself changed no firmware;
the result is applied in `eye_render` (`eye_core.c`) and `canfd_eye.glow`: H [1 6 1]/8 x V [1 2 1]/4 (sum 32), rounded to
nearest, a measured cell at least 1. Reason (table below, 8 Mb/s long wire, 300 captures): the eye opening against Dots goes
from -5 % to -2 % in height and from -10 % to -5 % in width, the rail stripes stay hidden (peak / valley 1.3), the horizontal
sigma falls from 0.71 to 0.50 cells (crisper edges), painted area +87 % -> +69 %; cost +2 shift-add ops per cell and one
select, no multiplier. Map, counters and verdict are the raw samples' (unchanged), Dots / Lines / Classic unchanged
(Classic golden hash). `canfd_eye.glow` is asserted equal to the script's k on every run. What follows is the analysis
that led to the decision; "installed" below means kernel b, the one up to fw 0.4.9.

Question: which display kernel should the eye's Glow use? Raw data: 300 real captures of an 8 Mb/s CAN FD bus on a long wire
(200 MS/s, 16382 samples, differential CH1 - CH2, x10 probe), `fnirsi-test/glowdata/8M_longwire_2026-12-20/cap_0000..0299.npz`
(not copied here). Folded with the Python eye engine (bit-exact with eye_core.c) with Auto setup on (Th 1201 mV, mask 1201 +- 343 mV,
data phase shown): one map, 293 waveforms tested, 32 mask hits (1 failed waveform), map max 4403. Only the display changes:
the map, counters and verdict are those of the raw samples, and the exposure (top of the log scale, 2720, eye_norm of the
unfiltered map) is the same for every kernel. The code -> mV table comes from each capture's own channel metadata; the codes are
the capture's calibrated float codes rounded to the 8-bit code the engine takes (`CH1_volts` = 36.24 mV per code x code - 4639 mV,
checked against `canfd_eye.code_mv_lut`).

Reproduce (the script is `mcp/tools/glow_ab.py`; needs the `dev` extra for matplotlib):

    cd mcp && uv run python tools/glow_ab.py --data <dir with cap_*.npz> --out ../docs/plans/glow-ab

Files: `sheet.png` (every variant as the scope shows it, 2 x 2 px per cell, one sheet), `crops.png` (rail stripes and an edge
shoulder, 64 x 64 cells each), `profile.png` (vertical profile over the rails, as displayed), `metrics.md` / `metrics.json`.

## What the picture is

The Dots map carries **horizontal stripes**: the 8-bit ADC at this probe setting steps 36 mV per code while a map cell is 23 mV
(span 4600 mV over 200 rows), so only every second or third row is ever hit and a rail is a comb of lit rows with dark rows
between (the two nearest rails the script finds, rows 59 and 62, are two stripes of one trace, 69 mV apart). That is what the
glow is for: it must bridge a gap of 2 to 3 rows without eating the real eye opening. **a** is Dots, **b** the installed
kernel, **c** to **g** the candidates asked for. **h** to **k** were not asked for (they test two things the first run showed:
what keeps the stripes, and what the rounding rule costs).

## Results

Rails: rows 59 and 62 (the two nearest rails in the phase window 0.55 .. 0.75 UI, 69 mV apart); exposure top 2720; map 364 x 200 cells, 23.0 mV per cell, 5.49 pm per column.

| kernel | peak / valley (counts) | peak level / valley level | max level, cells at level 32, cells >= 28 | open height (cells, mV) | open width (cols, pm) | lit cells (measured cells dark) | rail FWHM (rows) | sigma H, V (cells) |
|---|---|---|---|---|---|---|---|---|
| (a) Dots (no glow) | inf | 21 / 0 | 32, 58, 1374 | 88, 2024 mV (+0 %) | 91, 500 pm (+0 %) | 9390 (+0 %; 0) | 1 | 0.00, 0.00 |
| (b) isotropic 3x3 [1 2 1]x[1 2 1]/16 (installed until fw 0.4.9) | 1.3 | 20 / 19 | 31, 0, 352 | 84, 1932 mV (-5 %) | 82, 451 pm (-10 %) | 17591 (+87 %; 0) | 5 | 0.71, 0.71 |
| (c) H [1 6 1]/8 x V [1 2 1]/4 | 1.3 | 20 / 19 | 31, 0, 381 | 84, 1932 mV (-5 %) | 82, 451 pm (-10 %) | 17591 (+87 %; 0) | 5 | 0.50, 0.71 |
| (d) H [.15 .7 .15] x V [.25 .5 .25] | 1.3 | 20 / 19 | 31, 0, 383 | 84, 1932 mV (-5 %) | 82, 451 pm (-10 %) | 17591 (+87 %; 0) | 5 | 0.55, 0.71 |
| (e) V 5-tap [1 4 6 4 1]/16 x H [1 2 1]/4 | 1.0 | 20 / 20 | 30, 0, 242 | 82, 1886 mV (-7 %) | 77, 423 pm (-15 %) | 19915 (+112 %; 0) | 5 | 0.71, 1.00 |
| (f) integer 3x3 [3 11 3; 5 20 5; 3 11 3]/64 | 1.2 | 20 / 19 | 31, 0, 322 | 84, 1932 mV (-5 %) | 82, 451 pm (-10 %) | 17591 (+87 %; 0) | 5 | 0.59, 0.73 |
| (g) H [1 2 1]/4 x V [1 3 4 3 1]/12 | 1.0 | 20 / 20 | 30, 0, 234 | 82, 1886 mV (-7 %) | 77, 423 pm (-15 %) | 19915 (+112 %; 0) | 5 | 0.71, 1.08 |
| (h) extra: H [1 2 1]/4 x V [1 6 1]/8 | 3.0 | 21 / 16 | 32, 14, 810 | 84, 1932 mV (-5 %) | 82, 451 pm (-10 %) | 17591 (+87 %; 0) | 1 | 0.71, 0.50 |
| (i) extra: H [1 6 1]/8 x V [1 6 1]/8 | 3.0 | 21 / 16 | 32, 18, 840 | 84, 1932 mV (-5 %) | 82, 451 pm (-10 %) | 17591 (+87 %; 0) | 1 | 0.50, 0.50 |
| (j) extra: (b) rounded to nearest, measured cell >= 1 | 1.3 | 20 / 19 | 31, 0, 352 | 86, 1978 mV (-2 %) | 83, 456 pm (-9 %) | 15987 (+70 %; 0) | 5 | 0.71, 0.71 |
| (k) extra: (c) rounded to nearest, measured cell >= 1 (installed since fw 0.4.10) | 1.3 | 20 / 19 | 31, 0, 381 | 86, 1978 mV (-2 %) | 86, 473 pm (-5 %) | 15828 (+69 %; 0) | 5 | 0.50, 0.71 |

Reading the columns: *peak / valley* is the ratio of the two stripe rows' mean displayed count to the darkest row between them
(1.0 = the stripes are gone; Dots has a dark row, valley 0). *Max level, cells at level 32, cells >= 28* describe the hot end
of the 32-step palette (Dots reaches the top step in 58 cells; a normalised glow never does, because a sample's count is
spread over nine cells while the exposure is set by the unfiltered map). *Open height / width* is the largest vertical run of
unlit cells between lit ones, and the number of centre-copy columns whose run is at least half the Dots height: what the
screen shows as the open eye, with the mask not counted (cell = 23 mV, 5.5 pm). *Lit cells* is the painted area. *Rail FWHM*
is the rows at half the peak of the strongest rail's mean profile. *sigma* is the weight spread of the kernel in cells.

## Findings

1. **The kernel's support, not its weights, sets the opening.** With the current rule (every cell next to a measured one is
   lit, because the count is rounded up) b, c, d and f all light the same 3 x 3 neighbourhood, so they show the same opening
   (-5 % height, -10 % width against Dots, +87 % painted area), whatever the weights. e and g (5 rows) light more and lose more
   (-7 % / -15 %, +112 %).
2. **All of b to g hide the stripes** (peak / valley 1.0 to 1.3, brightness 20 / 19 steps against Dots 21 / 0). e and g remove
   the last ripple (1.0) at the price of the wider support and one more map row in the pass; b, c, d, f leave 20 to 30 % ripple
   that is one palette step. h and i (vertical [1 6 1]) keep the stripes (3.0): wrong direction for this data.
3. **Horizontal taps change the edge, not the stripes.** c and d (sigma H 0.50 / 0.55 against 0.71) draw edges and the data
   transitions crisper; look at the edge shoulder crops. The vertical sigma (0.71) is what b, c, d have in common, and it is
   what removes the stripes.
4. **Rounding to nearest instead of up gives back opening at no cost.** j and k keep the weights of b and c but leave a cell
   dark when only the faint tail of a sample reaches it. The opening loss falls from -5 % height / -10 % width to -2 % / -9 %
   (j) and -2 % / -5 % (k); the painted area from +87 % to +70 / +69 %; the stripes stay hidden (1.3). Rounding alone would
   erase a lone hit (a count of 1 has a centre weight of 4 / 16, which rounds to 0), so the measured cell itself is kept at
   least 1 (one compare-and-select per cell); the script models that and reports 0 measured cells dark for every variant.
5. **Saturation**: Dots paints 58 cells at the top step (the white core of the rails); every glow shows none, because the
   normalised kernel lowers the peak below the exposure set by the unfiltered map. Max level 30 to 31 of 32. If the white
   core matters, h and i keep it (14 to 18 cells at 32) but only because they keep the stripes.

## Cost (ARM, per map cell, dense; the firmware runs the vertical sums once per row)

| kernel | taps (V + H) | passes | multiplies / cell (folded) | shift-add ops / cell (est.) | note |
|---|---|---|---|---|---|
| (a) | 1 | 0 | 0 | 0 | none: the measured cell only |
| (b) | 3 + 3 (separable) | 2 | 4 | 9 | shifts and adds only; eye_render until fw 0.4.9 |
| (c) | 3 + 3 (separable) | 2 | 4 | 11 | 6 = (x << 2) + (x << 1): two more shifts |
| (d) | 3 + 3 (separable) | 2 | 4 | 13 | 14 = (x << 4) - (x << 1); denominator 80 = 5 x 16: one multiply by a reciprocal, or use /64 weights [3 10 3] x [1 2 1] (sum 64) |
| (e) | 3 + 5 (separable) | 2 | 5 | 14 | 6 = 4 + 2; five rows of the map live in the pass (one more than b) |
| (f) | 3 x 3 (not separable) | 1 | 6 | 20 | rank 2: nine weights, no row sharing; 20 = 16 + 4, 11 = 8 + 2 + 1 |
| (g) | 3 + 5 (separable) | 2 | 5 | 14 | 3 = 2 + 1; denominator 48 = 3 x 16: a multiply by a reciprocal, or /64 [1 4 5 4 1]-like weights |
| (h) | 3 + 3 (separable) | 2 | 4 | 11 | vertical 6 = 4 + 2; denominator 8 x 4 = 32: shift |
| (i) | 3 + 3 (separable) | 2 | 4 | 13 | both passes 6 = 4 + 2; denominator 64: shift |
| (j) | 3 + 3 (separable) | 2 | 4 | 9 | as (b); (v + 8) >> 4 instead of (v + 15) >> 4, plus one compare-and-select for a measured cell |
| (k) | 3 + 3 (separable) | 2 | 4 | 11 | as (c) with rounding to nearest and the measured-cell floor |


Multiplies are the count if the weights were multiplied (symmetry folded); every kernel here is done in shifts and adds, so no
multiplier is needed except d and g, whose denominators (80, 48) are not powers of two (use /64 weights, for example
[3 10 3] x [1 2 1], or a reciprocal multiply). From the existing host measurement (docs/plans/canfd-eye-render.md section 5:
render per frame dots 83 us, glow 136 us, so the kernel is about 53 us on the host, 3 ms on the F1C100s at the 60 x estimate
used there), scaling by the ops column gives roughly: b 3 ms, c / h / k 3.7, d / i 4.3, e / g 4.7, f 6.7 ms per frame
on top of the 5 ms of Dots (an estimate from the table, not measured on the scope). The Graded render runs once per UI pass of
30 to 60 ms.

## Recommendation (made before the decision above; the owner chose k)

**k**: H [1 6 1]/8 x V [1 2 1]/4, rounded to nearest, a measured cell at least 1. It keeps the installed kernel's stripe
suppression (the vertical part is the same [1 2 1], peak / valley 1.3), draws the horizontal structure crisper (sigma H 0.50
against 0.71), and gives back most of the eye opening (-2 % height, -5 % width against Dots; the installed kernel loses -5 % and
-10 %). Cost +2 shift-add ops per cell and one select, no multiplier, no extra row buffer. If a fully smooth rail is wanted,
**g** removes the last ripple (1.0) but loses -7 % / -15 % of the opening and needs a 5-row pass; **f** has no advantage for
its 20 ops; **e** and **g** are the blurrier ones. If the change is to be smaller still, **j** (the installed weights with the
rounding rule) is the one-line change. Map, counters and verdict stay untouched: this is display only.

## Limits

One bus, one record set (8 Mb/s, long wire, x10 probe, 36 mV per code), one map after 300 captures: the stripe spacing
depends on the probe and the V/div (at x1 and 1 V/div a code is much finer than a cell and there are no stripes to hide),
so the kernels are judged on the worst case here. The opening metric is the dark run between lit cells, not the engine's eye
height (which comes from the band statistics and is unchanged by the display). The cost figures are operation counts scaled from
one host measurement, not scope timings. The pictures are the map only (no grid, labels or guides). A sparse bus (a few
captures) was not looked at: there the rounding rule decides how many cells around a lone sample are painted.
