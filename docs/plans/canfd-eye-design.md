# CAN FD eye diagram and mask test: design (phase P4, branch canfd-p4, caps bit 30)

Status: design plus the first implementation on branch `canfd-p4` (based on `ui-control-p1`, merged with
`integration` = P1 + P2 1.34 + REBOOT 1.36; minor stays 36 after merge; eye detected by cap bit 30 only). Nothing
here has run on a scope. Tags: [F] fact from this repository's source, [I] inference, [E] estimate to be measured,
[U] **user-configurable default, source unverified** (no primary standard text was available to the author; the
values come from a secondary summary of commercial instrument manuals and from general CAN practice and must be
checked against ISO 11898-1 / -2 and the transceiver datasheet before anyone treats them as limits).

Inputs: owner request (gap-analysis C sections 4-6: standalone CAN FD feature, eye diagram, Pass/Fail mask, MCP, the
eye has to grow point by point while the acquisition runs), hardware facts from `AGENTS.md`.

## 1. What it is

A display variant of the Scope ("CAN FD eye", `display_mode` 6) that replaces the trace area with a cumulative eye
diagram of a CAN / CAN FD bus. Every capture the scope takes while the view is shown is cut into bits with a clock
recovered from its own edges, folded onto a two-bit-wide window and added to a 2D hit-count map. The map is repainted
on every UI pass, so the eye fills in while the acquisition runs; a keep-out mask around the sample point is tested on
every folded sample and the counters (waveforms tested / failed, bits tested / failed, mask hits, PASS / FAIL) update
with each capture. The same engine is a pure C module (`firmware/scope/eye_core.c`), host-tested, with a bit-exact
Python reference (`mcp/src/fnirsi1013d/canfd_eye.py`) used by the simulator, the MCP tools and the PNG renderer.

What it is not: a protocol analyser. There is no serial trigger and no frame decoder; the bit-rate phases are told
apart by the lengths of the runs between edges (section 4.3), not by decoding BRS / DLC.

## 2. Hardware limits and what bit rates are feasible

Facts [F]: 8-bit ADC, about 2 LSB noise, about 30 MHz analogue bandwidth, 200 MSa/s per channel with both channels at
once, at most 16,382 samples per channel per capture, edge / pulse-width / Nth-edge / time-out triggers only.

| Bit rate | UI | Samples per UI at 200 MSa/s | Bits in one 16,382-sample record (200 / 100 / 50 MSa/s) | Verdict [I] |
|---|---|---|---|---|
| 125 kbps | 8 us | 1600 | 10 / 20 / 41 | fine; use 20-50 MSa/s so a record holds a whole frame |
| 250 kbps | 4 us | 800 | 20 / 41 / 82 | fine; 50 MSa/s |
| 500 kbps (nominal) | 2 us | 400 | 41 / 82 / 164 | good; 50-100 MSa/s holds a frame's arbitration |
| 1 Mbps (nominal) | 1 us | 200 | 82 / 164 / 328 | good |
| 2 Mbps (data) | 500 ns | 100 | 164 / 328 / 655 | good; 30 MHz is 15x the fundamental of a 1010 pattern |
| 5 Mbps (data) | 200 ns | 40 | 410 / - / - | **marginal**: 200 MSa/s only; the 30 MHz front end (10-90 % rise about 12 ns for a first-order response [I]) is 6 % of a UI and smooths fast ringing, so the eye looks *better* than it is; the sample-point window is an estimate, not a compliance result |
| 8 Mbps (data) | 125 ns | 25 | 655 | not recommended: edges and ringing are mostly the scope's own response |

Other limits that go into every result:

- Timing resolution: samples are 5 ns apart, but a bit period is not a multiple of 5 ns in general, so successive bits
  land at different phases and the folded eye fills in (equivalent-time effect). Edge times are interpolated linearly
  between the two samples around the threshold; with about 2 LSB noise on a 2 V swing over about 20-40 ns the
  crossing time error is of the order of 1 ns [E].
- Differential mode uses two channels: CH1 = CANH, CH2 = CANL, difference in the host / firmware after each channel's
  own calibration (code -> mV table per channel). Gain and offset differences are calibrated out; the CH1 / CH2
  sampling skew is **not measured** [U] and adds a small common-mode-to-differential error on edges.
- Throughput: the eye accumulates one capture per UI pass. With a 16k record, both channels read (about 10 ms at
  0.3 us per byte [F]) plus folding and painting, the expected rate is about 5-20 captures/s [E], i.e. some hundreds to
  a few thousand bits per second. A commercial eye tester folds millions of UIs per second; a rare event (1e-6) will
  not be seen here in reasonable time. The result block says how many UIs were tested so this is visible.
- Vertical: 8 bits over the 8 divisions of the chosen V/div; at 500 mV/div one code is about 20 mV [I]. Clipping is
  counted (`warn` bit 1).

## 3. Settings (what a commercial eye / mask test offers, mapped to this scope)

All voltages are at the probe tip in mV (the probe factor of each channel is applied).

| Setting | Values | Default | Notes |
|---|---|---|---|
| Nominal bit rate | 10 kbps .. 2 Mbps | 500 kbps | arbitration phase |
| Data bit rate | 0 (none) or nominal .. 10 Mbps | 2 Mbps | CAN FD data phase; 0 or = nominal: classic CAN |
| Phase shown | nominal, data | nominal | the eye and the mask test use the bits of this phase only |
| Probe mode | differential CH1 - CH2, single-ended CH1, single-ended CH2 | differential | CH1 = CANH, CH2 = CANL |
| Clock | recovered (per run, least squares), fixed (configured rate) | recovered | section 4.4 |
| Sync edges | both, rising only, falling only | both | which edges define the bit boundary (CAN controllers resynchronise on recessive -> dominant, i.e. rising in differential mode [U]) |
| Threshold / hysteresis | mV | 700 / 100 (diff.) [U] | edge detection |
| Indeterminate band | low .. high mV | 500 .. 900 (diff.) [U] | the receiver's undefined input range; used for the sample-point window |
| Display range | min .. max mV | -1000 .. 3000 (diff.) | 200 rows |
| Sample point | per mille of the UI, nominal / data | 800 / 750 [U] | conventional values; where the mask is centred |
| Mask | off, rectangle, hexagon; half width (UI), corner inset (UI), centre (mV), half height (mV), margin % | hexagon, 0.150 UI, 0.050 UI, 700 mV, 300 mV, 0 % [U] | margin scales width and height together (-50 .. +100 %) |
| Limit lines | upper / lower mV, each off or on | off | hits above / below anywhere in the UI |
| Persistence | infinite, 1 s, 5 s, 20 s | infinite | display only; counters and statistics are always cumulative since the last reset |
| Pass / fail criterion | mask hits > limit, or failed waveforms > limit | hits, limit 0 | |
| Test length | continuous, or N tested waveforms | continuous | DONE with a verdict after N |
| Stop on fail | off / on | off | stop accumulating at the first FAIL |
| Sample-point tolerance | ppm of samples in the band | 1000 | section 4.7 |

Single-ended defaults are derived from the differential ones with a 2.5 V common mode [U]: CANH threshold 2850 mV,
band 2750 .. 2950, range 1500 .. 4500, mask centre 2850 / half height 150; CANL threshold 2150, band 2050 .. 2250,
range 500 .. 3500, mask centre 2150 / half height 150. The common mode of a real bus is not fixed at 2.5 V.

Why the mask is a keep-out shape at the configured sample point and not "the standard mask": the summary this design
started from states that ISO 11898-2 does not define an eye mask [U, unverified secondary source]; commercial tools
ship masks per bit rate and network as files. So the mask here is a user keep-out region, labelled as such on the
screen and in every MCP result ("user mask"), never as compliance.

## 4. Algorithm (per capture; integer only, no floating point, `eye_core.c`)

### 4.1 Voltage

A 256-entry table per channel maps the processed 8-bit code to mV at the probe tip (built from the channel's
uV-per-code and 0 V code, the numbers GET_CHANNEL reports [F: pc_cmds.c `pc_channel_scaling`], times the probe
factor). Differential: v[i] = lut1[ch1[i]] - lut2[ch2[i]]; single-ended: v[i] = lut[chx[i]]. v is int16 mV in a work
buffer (32 KB).

### 4.2 Edges

Hysteresis comparator: the state becomes high above threshold + hysteresis / 2 and low below threshold - hysteresis / 2.
Every time v crosses the threshold itself (sign of v - threshold changes between samples i - 1 and i) the crossing time
is interpolated, t = (i - 1) + (thr - v[i-1]) / (v[i] - v[i-1]), in Q16 samples, and remembered; when the comparator
state flips, the last remembered crossing is the edge (time, polarity). A crossing the comparator does not confirm (a
noise wiggle inside the hysteresis) is not an edge. At most 2048 edges per capture (more: the capture is counted as
`overflow` and only the first 2048 are used).

### 4.3 Segments and bit-rate phases (no frame decoder)

Interval d between consecutive edges, nominal bit time Tn and data bit time Td in Q16 samples:

- k(d, T) = round(d / T); d is *compatible* with T when 1 <= k <= 10 and |d - k T| <= 0.2 T.
- An interval longer than 8 Tn ends a segment (bus idle between frames; inside a stuffed frame no run is longer than
  6 bits [U: CAN bit stuffing, from general knowledge]). A segment knows whether it began after such an idle gap
  (the SOF is in the record) and whether it ended with one.
- Each interval is classified **N-only** (compatible with Tn, not with Td, or k_d > 5), **D-only** (compatible with Td
  with k_d <= 5, not with Tn), **both** or **neither**. With R = Tn / Td > 2 a single data bit is always D-only (it
  rounds to 0 nominal bits); with R = 4 a 4-bit data run equals one nominal bit and is "both".
- Data region: from the first D-only interval to the last D-only interval of the segment. Nominal regions: the edges
  before the data region, without the interval next to it (the BRS bit, where the rate switches), **only if the
  segment began after an idle gap**; the edges after it, without the interval next to it, only if the segment ended
  with an idle gap. A segment without D-only intervals is nominal if it has an N-only interval or an idle gap on
  either side, else it is dropped (ambiguous). Data rate 0 or equal to nominal: everything is nominal.
- The data region starts at the first D-only interval that is followed by a data-compatible one and ends at the last
  D-only interval preceded by one: a lone D-only interval inside a nominal phase is a glitch, not a rate switch.
- Inside a region the intervals are walked with that region's T. An edge off the grid is skipped when one of the next
  `EYE_LOOKAHEAD` (4) edges is back on it (a glitch that crosses the threshold adds two such edges); otherwise the run
  ends there and a new run starts after it. Runs with fewer than 3 edges are dropped.

This is conservative: bits next to the rate switch and partial frames at the record ends are left out rather than
folded with the wrong clock. The cost is fewer bits per capture. A full CAN FD frame decoder (BRS / ESI / DLC, stuff
count, CRC field, ID filter) would select the phases exactly; it needs the frame format checked against
ISO 11898-1:2015 and is left for later (section 10).

### 4.4 Clock per run

k_e: bit index of each edge in the run, k_0 = 0, k_{e+1} = k_e + round(d_e / T). With "sync edges" rising or falling
only those edges enter the fit (all edges still define the run).

- Fixed: T_fit = T (configured), phase phi = mean(t_e - k_e T).
- Recovered: least-squares line t_e = phi + k_e T_fit over the run (int64 sums). If |T_fit - T| > T / 64 (1.6 %) or
  the run has fewer than two distinct k, the fixed T is used and `warn` bit 3 (rate mismatch) is set.

TIE per edge: r_e = t_e - (phi + k_e T_fit); the RMS and peak-to-peak are kept over all runs since the reset. The
recovered T_fit gives the measured bit rate; its mean deviation from the configured one is reported in ppm,
`rate_ppm` = mean of (T / T_fit - 1) x 10^6 over the runs that passed the 1.6 % check (positive = the bus is faster than
configured). Per-run
fitting is a constant-frequency clock per run (a CDR with a very low loop bandwidth); it removes the transmitter's
crystal offset but not the jitter, which is what an eye should show.

### 4.5 Folding

Samples from the first to the last edge of a run are folded. Phase of a sample in Q32 UI (wraps at 1 UI): the first
sample's phase is computed once (floor division), then a per-sample step 2^48 / T_fit is added; a wrap is the next
bit. 182 phase columns per UI; the map shows 2 UI (-0.5 .. 1.5 UI, 364 columns): every sample is added at its phase
and once more one UI to the left or right, the standard two-edge eye. Row = (v_max - v) x 200 / (v_max - v_min);
samples outside the range are counted as clipped and not drawn. Cells are uint16, saturating at 65535.

### 4.6 Mask and limits

Mask in (phase, mV): centred at the sample point sp of the phase shown and the mask centre voltage vc, half width w,
corner inset c (rectangle: c = 0), half height h, all scaled by (100 + margin) %. With dx = phase - sp wrapped to
(-0.5, 0.5] UI and dy = v - vc, a sample is inside when |dy| <= h and |dx| h <= (w - c) h + c (h - |dy|) (a hexagon
with vertical sides at +-w at the centre line tapering to +-(w - c) at +-h). sp +- w must stay inside (0, 1) UI.
Limit lines: v > upper or v < lower is a limit hit. Counters per capture: hits, the bits (UIs) with at least one hit,
the bits tested (UIs between the first and last edge of each run).

### 4.7 Statistics and the sample-point window

Per phase column of one UI (182 columns): min of samples at or above the threshold, max of samples below it, number
of samples inside the indeterminate band, number of samples. From these (computed on demand, 182 steps):

- Eye height = max over columns of (min_high - max_low): the worst-case vertical opening at its best phase, and the
  column where it is reached (eye centre).
- Sample-point window = the longest run of columns where the share of samples in the band is at
  most the tolerance (default 1000 ppm): earliest phase after the edge where ringing has settled out of the band to the
  latest phase before the next edge's spread reaches it. A column without samples does not break the run (with a bit
  time near a multiple of the sample period the samples sit at few fixed phases), but a run starts and ends at columns
  with samples. Eye width = its length in UI.
- Recommended sample point = the conventional value of the phase [U] clamped into the window shrunk by 5 % UI on each
  side; also the window's centre. The guide on screen and in MCP reads e.g. "SP usable 62.1-88.5 %, recommended 75.0 %".
- Honest caveats carried with the result: the window is measured at one node (the scope's), relative to the bit
  boundary recovered from both (or the selected) edge directions, with the scope's bandwidth; the real constraint on a
  network's sample point also involves the propagation delay and the transmitter delay compensation of the
  controllers, which an eye at one point cannot see.

### 4.8 Pass / fail

Waveform = one capture with at least one tested bit in the phase shown. Failed waveform = one with at least one mask or
limit hit. Verdict FAIL when (criterion hits) total hits > limit, or (criterion waveforms) failed waveforms > limit;
else PASS once a waveform was tested; NONE before. Test length N: after N tested waveforms the state is DONE (no
more accumulation; the verdict stays). Stop on fail: the state becomes DONE at the first FAIL.

### 4.9 Persistence

Infinite: the map only grows (cumulative). 1 / 5 / 20 s: every UI pass multiplies every cell by k^dt (Q16, dithered
like the phosphor view, `phos_map.c` style), so old points fade. Only the map decays; counters and statistics are
cumulative since the last reset in every mode.

## 5. Memory budget (firmware, .bss in DDR; 32 MB DDR, phosphor already takes 582 KB)

| Buffer | Size |
|---|---|
| Density map 364 x 200 x u16 | 145,600 B |
| Voltage work buffer 16,384 x i16 | 32,768 B |
| Edges 2048 x 8 B (time Q16, polarity, class) | 16,384 B |
| Column statistics 182 x 12 B | 2,184 B |
| Code -> mV tables 2 x 256 x i16 | 1,024 B |
| Runs (max 128 x 24 B) | 3,072 B |
| State, configuration, result | < 1 KB |
| **Total** | **about 201 KB** (exact numbers: `eye_core.h` `EYE_MEM_*`; the GCC 10 image's .bss growth is in work/build notes) |

Code (measured, `build/obj`, default toolchain): `eye_core.o` 16,722 B text (the earlier 6-8 KB estimate was low),
`eye_view.o` 3,896 B text and 198,688 B .bss (all static buffers above); GCC 10: 15,838 B and 3,904 B. GCC 10 image,
integration 74da4b0 -> this branch after the merge: 849,408 -> 871,424 B (+22,016); .elf text +21,872, data +120,
.bss +198,688 B.

CPU per capture [E, to be measured on the bench]: conversion and edges about 16k x 20-40 cycles, folding about 16k x 2
map updates x 30-60 cycles plus the mask test: 2-6 ms at 600 MHz with the D-cache on (fw 0.2.48 [F]); painting 364 x
200 cells as 2 x 2 pixel blocks about 5-15 ms. The capture readout itself (about 10 ms for two 16k channels) and the
rest of the UI pass dominate.

## 6. Screen (UI layout)

- Entered from the host (`scope_canfd_eye_control(action="start")`, EYE_CTRL) and, since branch `canfd-ui`, by touch
  (section 6.1).
- Trace area (728 x 400 at x 2, y 49). Since branch canfd-render the default is the **Graded** view (measured samples,
  log-scaled step palette, decision guides; lines between samples optional; `docs/plans/canfd-eye-render.md`); the text below is the
  **Classic** view it keeps as a choice: the map as 2 x 2 pixel blocks through a heat palette (square-root brightness
  of count / max), the time grid at every 0.25 UI with the bit boundaries (0, 1 UI) brighter, the threshold line, the
  indeterminate band as two dim lines, the mask outline (yellow; red while it has hits) at the sample point, a white
  tick at the recommended sample point.
- Top-left two text lines over the plot: `CAN FD data 2.000 Mb/s  SP 75.0 %  user mask` and
  `Wfm 123/2 fail  Bits 20480/3  Hits 17  FAIL` (PASS green, FAIL red, "no data" grey). Bottom-left one line:
  `Eye H 1.62 V  W 0.71 UI  SP usable 62.1-88.5 %  rec. 75.0 %  TIE 1.2 ns rms`.
- Warnings in the plot's top middle, one line, as the guidelines want: "Few samples per bit: raise the sample rate",
  "No edges: check threshold and probe mode", "CH2 off: differential needs CH1 and CH2", "Signal clipped: increase V/div".
- Top bar, right bar first page, RUN / STOP unchanged: the eye follows the acquisition (RUN accumulates, STOP freezes).
- Trigger: any edge trigger works because folding does not need the trigger position. For frame-aligned captures the
  recommended setting is Nth edge, N = 1, Idle time longer than 10 nominal bits (e.g. 50 us at 500 kbps), rising, CH1:
  the first edge after bus idle is the SOF [I; the exact Nth / idle semantics on the hardware are unverified].

### 6.1 Touch entry and controls (branch canfd-ui; host-tested, not benched)

- **Entry**: the Scope's CTRL page, Display fold-out, third choice "CAN FD eye" after Normal and X-Y (the fold-out has
  no fourth variant: Phosphor is a switch, not a choice). Chosen there because the eye shows the Scope's own RUN
  acquisition with the same top bar, trigger and ACQ (a variant in `docs/ui-guidelines.md` section 1), and the main
  menu's eight rows fill the column (a ninth row would re-pitch every row). Normal or X-Y in the same fold-out, a
  main-menu mode row, roll and SET_VIEW MODE leave the eye. Starting runs `pc_hal_eye_ctrl(EYE_A_START)`, the function
  EYE_CTRL start runs: the rule (Frequency response closed, spectrum ended, roll off; X-Y and the phosphor switch kept
  for the way back) is `ui_eye_ctrl_plan` in `ui_eye.c`, shared with the host-test mock.
- **Eye screen**: four 84 x 44 buttons at the bottom right of the plot (x 372..726, y 432): Pause / Resume (Done, grey
  and inert, after a finished test length), Reset (map and counters; a finished test runs again), Setup, Exit (Scope
  view). The numbers line moved up to y 412. Every other touch in the plot does nothing. The CTRL page's analysis slot
  (Trace style in Scope) reads "Eye setup" with the shown phase's rate and opens the same page. AUTO SET is unchanged
  (the Scope's; "measure levels and bit rate" is not built).
- **Setup page**: a full-screen page in the Settings screen's look (header, Back, 382 x 48 rows, - / + buttons 80 x 44).
  Bus: Nominal rate (125k, 250k, 500k, 1M), Data rate (off = classic CAN, 1M, 2M, 4M, 5M, 8M; never below the nominal
  rate), Phase shown (grey without a data phase), Probe (CH1 - CH2, CH1, CH2; the probe's default levels, range and
  mask centre / height come with it), Clock (recovered / fixed). Eye and mask: Threshold (50 mV, inside the range),
  Sample point (2.5 % of the phase shown, 10..95 %), Mask (off, rectangle, hexagon), Mask margin (10 %, -50..100 %).
  Eye defaults restores the probe mode's defaults after a confirmation. A host rate off the ladders steps to its
  neighbour. Persistence, limits, criterion, test length, hysteresis and band stay host-only.
- **One configuration**: every touch change is an EYE_SET_CFG request (fields + mask, `ui_eye_step`) applied by
  `pc_eye_cfg_apply`, the function `h_eye_set_cfg` calls: same check (a mask that would leave the bit is refused with
  detail 38 on the screen and to the host), same write, same clearing; the page re-reads after every step, so the last
  writer wins and GET_CFG shows a touch change at once. A host request closes the page as Back does (PC_UI_YIELD).
- **Not verified on the panel**: touch coordinates, the fonts' look, the readability of the buttons over the map (they
  cover its lowest 16 px), whether the cards row and slider return cleanly after Exit. There are no screenshots: the
  repository cannot render firmware screens on the host; `tools/screenshots.py` lists the manual states
  `canfd-eye-display`, `canfd-eye` and `canfd-eye-setup` for the bench.

## 7. Protocol extension (MCP): caps bit 30, no minor of its own

Numbering (after the merge with `integration`): **minor stays 36 after merge; eye detected by cap bit 30 only.** P2
is 1.34 (caps 28/29), REBOOT is 1.36 (cap 31); 1.35 was reserved for this branch and stays unused (no build speaks
1.35). This phase adds capability bit **30 `CANFD_EYE`**, commands in the unused family **0x06xx**, and the
read-only `display_mode` value **6 = CAN FD eye** (GET_STATUS 43, GET_VIEW 8); SET_VIEW MODE still writes 0..3 (any
SET_VIEW MODE leaves the eye view). `PC_PROTO_MINOR` is 36. Hosts must gate the eye on caps bit 30, never on the
minor (`docs/protocol.md` section 14 row 79, `firmware/AGENTS.md` section 112).

| Cmd | Name | Request | Response | Flags |
|---|---|---|---|---|
| 0x0600 | EYE_GET_CFG | empty | CFG body (64 B) | F_MODAL (read) |
| 0x0601 | EYE_SET_CFG | CFG body with mask | CFG body, effects | main loop |
| 0x0602 | EYE_CTRL | 4 B: action (0 status, 1 start / resume, 2 pause, 3 reset, 4 exit), 3 x 0 | RESULT body (96 B) | main loop, closes menus |
| 0x0603 | EYE_GET_RESULT | empty | RESULT body (96 B) | F_MODAL |
| 0x0604 | EYE_READ_MAP | 8 B: what (0 map rows, 1 column statistics), 0, u16 first_row, u16 nrows, u16 0 | 16 B header + data | F_MODAL |

### 7.1 CFG body (64 bytes, little-endian)

| Off | Type | Field | Mask bit |
|---|---|---|---|
| 0 | u32 | mask (request) / accepted mask (response: 0x00001FFF) | - |
| 4 | u32 | effects (response; request 0): bit 0 MAP_CLEARED, bit 1 COUNTS_CLEARED | - |
| 8 | u32 | nominal_bps 10,000 .. 2,000,000 | 0 RATES |
| 12 | u32 | data_bps 0, or nominal .. 10,000,000 | 0 RATES |
| 16 | u8 | phase 0 nominal, 1 data (needs data_bps > nominal) | 1 PHASE |
| 17 | u8 | probe 0 diff CH1 - CH2, 1 CH1, 2 CH2 | 2 PROBE |
| 18 | u8 | clock 0 recovered, 1 fixed | 3 CLOCK |
| 19 | u8 | sync_edge 0 both, 1 rising, 2 falling | 3 CLOCK |
| 20 | i16 | threshold_mv | 4 LEVELS |
| 22 | u16 | hysteresis_mv 0 .. 2000 | 4 LEVELS |
| 24 | i16 | band_lo_mv | 4 LEVELS |
| 26 | i16 | band_hi_mv (> band_lo) | 4 LEVELS |
| 28 | i16 | v_min_mv | 5 RANGE |
| 30 | i16 | v_max_mv (>= v_min + 200) | 5 RANGE |
| 32 | u16 | sp_nominal_pm 100 .. 950 (per mille of the UI) | 6 SAMPLE_POINT |
| 34 | u16 | sp_data_pm 100 .. 950 | 6 SAMPLE_POINT |
| 36 | u8 | mask_shape 0 off, 1 rectangle, 2 hexagon | 7 MASK |
| 37 | u8 | persist 0 infinite, 1 1 s, 2 5 s, 3 20 s | 9 PERSIST |
| 38 | u16 | mask_hw_pm half width 10 .. 450 | 7 MASK |
| 40 | u16 | mask_corner_pm 0 .. half width | 7 MASK |
| 42 | i16 | mask_vc_mv | 7 MASK |
| 44 | u16 | mask_hh_mv 10 .. 5000 | 7 MASK |
| 46 | i16 | mask_margin_pct -50 .. 100 | 7 MASK |
| 48 | i16 | limit_hi_mv (32767 = off) | 8 LIMITS |
| 50 | i16 | limit_lo_mv (-32768 = off) | 8 LIMITS |
| 52 | u8 | criterion 0 mask hits, 1 failed waveforms | 10 CRITERION |
| 53 | u8 | flags bit 0 stop on fail (10 CRITERION); bit 1 Auto setup off (canfd-render, `docs/plans/canfd-eye-render.md` section 10; 0 = on, the default; 9 PERSIST, clears nothing); other bits E_BAD_ARG 53 | 10 / 9 |
| 54 | u16 | fail_limit | 10 CRITERION |
| 56 | u32 | test_waveforms 0 continuous | 10 CRITERION |
| 60 | u16 | sp_tol_ppm 0 .. 50,000 | 11 SP_TOL |
| 62 | u8 | display (canfd-render, `docs/plans/canfd-eye-render.md`): bits 0-1 palette heat / green / teal, 2 linear, 3 no glow (Dots), 4 Classic, 5 no guides (set in the defaults: guides are off by default), 6 Graded lines (0 = measured samples with glow); a change of the fold clears the map | 9 PERSIST |
| 63 | u8 | Auto setup status, read only (canfd-render; was reserved 0; ignored in a request): 0x01 preset applied, 0x02 measuring, 0x04 levels set, 0x08 no signal, 0x10 mask does not fit, 0x20 trigger level set, 0x40 cancelled by a hand-set level / range / probe / defaults | - |

Mask bit 12 DEFAULTS is an action: all fields to the defaults of the probe mode in the request (or the current one),
applied before the other bits. Bits 0-5 clear the map and the counters (effects 0 and 1); bits 6-8 and 10 clear the
counters only; 9 and 11 clear nothing. Errors, checked before anything is applied: E_BAD_LEN detail 0 (not 64 bytes),
E_BAD_ARG detail 0 (unknown mask bit), 4 (effects not 0), else the offset of the first bad field in the merged result
(e.g. 16 phase data without a data rate, 26 band_hi <= band_lo, 38 the mask outside the UI at the sample point).

### 7.2 RESULT body (96 bytes)

| Off | Type | Field |
|---|---|---|
| 0 | u8 | state 0 off (view not shown), 1 running, 2 paused, 3 done |
| 1 | u8 | verdict 0 none, 1 pass, 2 fail |
| 2 | u8 | phase (as CFG) |
| 3 | u8 | warn: bit 0 few samples per UI (< 10), 1 clipped, 2 no edges in the last capture, 3 rate mismatch (fixed T used), 4 channel off, 5 edge overflow |
| 4 | u32 | captures seen |
| 8 | u32 | waveforms tested |
| 12 | u32 | waveforms failed |
| 16 | u32 | UIs tested |
| 20 | u32 | UIs failed |
| 24 | u32 | mask hits |
| 28 | u32 | limit hits |
| 32 | u64 | samples folded |
| 40 | u32 | edges used in fits |
| 44 | u32 | runs fitted |
| 48 | u32 | sample period of the last capture, ps |
| 52 | u32 | UI of the phase shown, ps (configured) |
| 56 | i32 | measured bit-rate deviation, ppm (mean T_fit of recovered runs vs configured; 0 with fixed clock) |
| 60 | u32 | TIE RMS, ps |
| 64 | u32 | TIE peak-to-peak, ps |
| 68 | i16 | eye height mV (-32768 unknown) |
| 70 | u16 | eye width per mille of the UI |
| 72 | u16 | SP window start, per mille (65535 none) |
| 74 | u16 | SP window end, per mille |
| 76 | u16 | SP recommended, per mille |
| 78 | u16 | SP configured, per mille |
| 80 | u16 | eye centre (column of the best opening), per mille |
| 82 | u16 | samples per UI x 10 |
| 84 | u16 | map width 364 |
| 86 | u16 | map height 200 |
| 88 | u32 | largest map cell |
| 92 | u32 | sequence (steps with every capture folded; lets a host see updates) |

### 7.3 EYE_READ_MAP

what 0: header {u16 width, u16 height, u16 first_row, u16 nrows, u32 max, u32 seq} then nrows x 364 x u16 counts,
row 0 = v_max. nrows is limited to what fits a response (91 rows of 728 B); a host reads the 200 rows in 3 requests.
what 1: the same header (first_row 0, nrows 182) then 182 x {i16 min_high, i16 max_low, u32 band, u32 total}
(min_high 32767 / max_low -32768 when the column has no such sample). E_BAD_ARG detail 0 what > 1, 2 first_row >= 200.

### 7.4 EYE_CTRL

start: show the eye view (closes the Spectrum / Frequency response views and the phosphor drawing as the main menu's
Scope row does; roll is switched off as for the Spectrum, effect reported in warn), state running; from paused:
resume. pause: state paused (the view stays, captures are not folded). reset: map, counters and statistics cleared,
state kept. exit: back to the Scope view (state off; the data stays readable until the next start or reset). E_BAD_ARG
detail 0 for an action > 4; E_STATE detail 0 a host single capture is pending and start would switch roll off.

## 8. MCP tools (tier 1 writes, tier 0 reads)

| Tool | What |
|---|---|
| `scope_canfd_eye_config` | read / set the CFG (bit rates, phase, probe, clock, levels, range, sample points, mask, limits, persistence, criterion, test length); `defaults=true` applies the probe mode's defaults; returns the decoded config and effects |
| `scope_canfd_eye_control` | action start / pause / reset / exit / status; returns the result |
| `scope_canfd_eye_result` | counters, verdict, eye height / width, TIE, sample-point window and recommendation, caveats |
| `scope_canfd_eye_image` | the density map as a PNG (axes in UI and mV, mask, threshold, band, SP marks) plus the numbers |

The simulator models the commands with the same engine (Python reference) fed by synthetic CAN FD traffic.

## 9. Validation

- `firmware/scope/host_tests/test_eye.c`: edges with hysteresis, the fit, phase classification for R = 4, 2.5, 10 and
  classic CAN, folding columns, mask geometry, counters and verdicts, statistics.
- `eye_cli` (host build of the core) against `canfd_eye.py` on the same synthetic captures: identical map, column
  statistics and counters (mcp test `test_canfd_eye.py`).
- PNGs from `python -m fnirsi1013d.canfd_eye demo` (clean, noisy, jitter, ringing, wrong bit rate) to look at.

## 10. Open / unverified / next

- [U] every voltage default and the conventional sample points; the claim that ISO 11898-2 has no eye mask.
- [U] CAN stuffing / frame facts used in 4.3 (max run 5-6 bits in a frame, at least 11 recessive bits between frames).
- [E] capture rate and CPU numbers; CH1 / CH2 skew; the Nth edge + idle trigger as SOF trigger.
- Touch entry and setup page: done on branch canfd-ui (section 6.1), not benched.
- Next: AUTO SET for the eye (levels and bit rate), a frame decoder for exact phases and an ID filter, saving the eye
  (SAVE PIC works already), averaging the TIE per edge direction.
