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
