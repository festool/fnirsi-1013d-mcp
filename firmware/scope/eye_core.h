//----------------------------------------------------------------------------------------------------------------------------------
// eye_core.h - CAN / CAN FD eye diagram and mask test engine (phase P4, docs/plans/canfd-eye-design.md).
//
// Integer only, no globals, no hardware: builds for the scope and on the host (host_tests/test_eye.c, eye_cli.c). The
// Python reference mcp/src/fnirsi1013d/canfd_eye.py implements the same arithmetic step by step and must give the same
// map, column statistics and counters for the same input (mcp/tests/test_canfd_eye.py runs both).
//
// Per capture (eye_add_capture): codes -> mV through a table per channel, edges by a hysteresis comparator with the
// threshold crossing interpolated (Q16 samples), segments between bus-idle gaps, bit-rate phases told apart by run
// lengths (no frame decoder), a constant-frequency clock fitted per run, every sample of a run of the phase shown folded
// into a 2-UI map, tested against the mask and the limit lines and added to per-phase-column statistics.
//----------------------------------------------------------------------------------------------------------------------------------

#ifndef EYE_CORE_H
#define EYE_CORE_H

#include <stdint.h>

//Map geometry: 182 phase columns per UI, 2 UI shown (-0.5 .. 1.5 UI), 200 rows (row 0 = v_max)
#define EYE_UI_COLS        182
#define EYE_W              (2 * EYE_UI_COLS)
#define EYE_H              200
#define EYE_HALF_COLS      (EYE_UI_COLS / 2)

#define EYE_MAX_SAMPLES    16384
#define EYE_MAX_EDGES      2048
#define EYE_MIN_RUN_EDGES  3
#define EYE_IDLE_BITS      8          //an interval longer than 8 nominal bits ends a segment (bus idle)
#define EYE_KMAX_N         10         //longest run (bits) compatible with the nominal rate
#define EYE_KMAX_D         5          //longest run compatible with the data rate
#define EYE_TOL_DIV        5          //compatible: |d - k T| <= T / 5
#define EYE_LOOKAHEAD      4          //edges skipped at most to stay on the grid (a glitch that crosses the threshold)
#define EYE_FIT_LIM_DIV    64         //recovered T within T / 64 of the configured one, else the fixed T
#define EYE_MIN_T_SAMPLES  4          //runs with fewer samples per UI are not folded
#define EYE_FEW_SPU        10         //warn below 10 samples per UI
#define EYE_NOEDGE_CAPS    32         //canfd-render: once a waveform was tested, NO_EDGES needs 32 captures in a row without edges

//Memory the caller provides (bytes)
#define EYE_MEM_MAP        (EYE_W * EYE_H * 2)
#define EYE_MEM_WORK       (EYE_MAX_SAMPLES * 2)
#define EYE_MEM_EDGES      (EYE_MAX_EDGES * 8)
#define EYE_MEM_COLS       (EYE_UI_COLS * 12)

//Configuration values (EYE_* CFG body, caps bit 30 CANFD_EYE, docs/plans/canfd-eye-design.md section 7.1)
#define EYE_PHASE_NOMINAL  0
#define EYE_PHASE_DATA     1
#define EYE_PROBE_DIFF     0
#define EYE_PROBE_CH1      1
#define EYE_PROBE_CH2      2
#define EYE_CLOCK_RECOVERED 0
#define EYE_CLOCK_FIXED    1
#define EYE_SYNC_BOTH      0
#define EYE_SYNC_RISING    1
#define EYE_SYNC_FALLING   2
#define EYE_MASK_OFF       0
#define EYE_MASK_RECT      1
#define EYE_MASK_HEX       2
#define EYE_PERSIST_INF    0
#define EYE_CRIT_HITS      0
#define EYE_CRIT_WAVEFORMS 1
#define EYE_FLAG_STOP_ON_FAIL 0x01
//canfd-render auto setup (docs/plans/canfd-eye-render.md "Auto setup"): flags bit 1 = Auto setup off (0 = on, the
//default). Set under EYE_M_PERSIST (with the display byte: no clearing); EYE_M_CRITERION sets bit 0 only.
#define EYE_FLAG_AUTO_OFF  0x02
//fw 0.4.7, read only (reported in GET_CFG, ignored in a request): bit 2 = the mask centre / half height were set by hand
//(MASK request that moved them away from the probe's defaults; Auto setup then keeps the mask and only warns), bit 3 = the
//phase was chosen by hand (a PHASE request that changed it without a RATES in the same request; Auto setup then keeps it).
//Both 0 = Auto setup may set them: the mask centre on the measured threshold with a half height of EYE_AUTO_MASK_HH_PCT of
//the swing, the phase to data once the data rate is confirmed on the bus. The defaults clear both.
#define EYE_FLAG_MASK_HAND  0x04
#define EYE_FLAG_PHASE_HAND 0x08
//fw 0.4.11, read only like bits 2 and 3: bit 4 = the display range (v_min / v_max) was set by hand (a RANGE request that moved
//it away from the probe's defaults; Auto setup then keeps it). 0 = Auto setup sets the range from the measured levels: half
//a swing, at least EYE_AUTO_RANGE_MIN_MARGIN_MV, beyond each level, in 100 mV steps. The defaults clear it; it is not saved.
#define EYE_FLAG_RANGE_HAND 0x10
//fw 0.4.16 (protocol 1.40), the mask mode: bit 5 = Auto-Track (reference mask: centred on the measured threshold, half height 15 % of the
//swing, moved by Auto setup and the level watch: the 0.4.7 .. 0.4.15 behaviour). 0 = ISO Fixed (the default, always at boot): the
//keep-out zone is the worst-case receive threshold range 0.5 .. 0.9 V of the differential probe, an absolute voltage no Auto setup,
//level watch, rate or level change moves (docs/plans/canfd-eye-render.md section 21). Settable under EYE_M_PERSIST (with display and
//Auto setup off); a change resets the mask centre / half height to the new mode's values, clears the map and the counters. Not saved.
#define EYE_FLAG_MASK_REL   0x20
#define EYE_FLAGS_ALL      (EYE_FLAG_STOP_ON_FAIL | EYE_FLAG_AUTO_OFF | EYE_FLAG_MASK_HAND | EYE_FLAG_PHASE_HAND | EYE_FLAG_RANGE_HAND | EYE_FLAG_MASK_REL)
//fw 0.4.16: ISO Fixed mask vertical extent, differential probe: 0.5 .. 0.9 V (centre 700 mV, half height 200 mV) [worst-case receive
//thresholds: ISO 11898-2:2016 Table 8 (5.4) recessive <= +0.5 V, dominant >= +0.9 V, read in a third-party copy; 2024 edition not read]; the single-ended probes see half of it around a 2.5 V common mode [U]
#define EYE_ISO_VC_MV      700
#define EYE_ISO_HH_MV      200
#define EYE_AUTO_RANGE_MIN_MARGIN_MV 300  //fw 0.4.11: Auto setup's display range keeps at least this far from either level
#define EYE_AUTO_MASK_HH_PCT 15       //Auto setup's mask half height, % of the measured swing (the default 300 mV on a 2 V swing)
//CFG byte 63 (was reserved 0): the auto setup's status, read only (a request's byte 63 is ignored). The start writes
//PRESET | MEASURING (auto setup on) or 0 (off); the engine measures the bus levels on the captures that follow.
#define EYE_AUTO_PRESET    0x01       //the acquisition preset was applied at the last start
#define EYE_AUTO_MEASURING 0x02       //the bus levels are being measured (each capture until two levels are found); P3: stays set, with
                                      //LEVELS, while the data rate is read from the bus (fw 0.4.6)
#define EYE_AUTO_LEVELS    0x04       //threshold, hysteresis, band and range were set from the measured levels
#define EYE_AUTO_NO_SIGNAL 0x08       //EYE_AUTO_NOSIG_CAPS captures without two levels (still measuring until GIVEUP)
#define EYE_AUTO_MASK_WARN 0x10       //the mask does not fit the measured levels (within a tenth of the swing of one)
#define EYE_AUTO_TRIGGER   0x20       //the trigger level was set between the two levels of the trigger channel
#define EYE_AUTO_CANCELLED 0x40       //levels, range, probe or defaults set by hand while measuring: measuring ended (P3: with LEVELS
                                      //still set: the data rate was set by hand while it was read)
#define EYE_AUTO_RATE_FAIL 0x80       //P3: the data rate could not be read from the bus (few data edges, no standard rate, or it
                                      //differs from one set by hand); data_bps is left as configured
#define EYE_AUTO_NOSIG_CAPS 8
#define EYE_AUTO_GIVEUP    64         //captures after which measuring ends without levels
#define EYE_AUTO_BINS      512        //level histogram: 16 mV bins from EYE_AUTO_LO_MV (-2048 .. 6144 mV)
#define EYE_AUTO_LO_MV     (-2048)
#define EYE_AUTO_MIN_SEP_MV 300       //the two levels at least 300 mV apart (19 bins), the trigger's 8 codes
#define EYE_AUTO_MIN_SEP_CODES 8
#define EYE_AUTO_MIN_SAMPLES 64
//canfd-render auto setup P3: the data rate from the data phase's edge intervals, after the levels are set. MEASURING stays
//set (with LEVELS) while it is measured. Intervals between consecutive edges of a segment that are not on the nominal grid
//(eye_compatible with the nominal bit, k <= EYE_KMAX_N) and at least 100 ns long are the data phase's (a few at its
//boundaries are not: they stay in the total and cost the fit). Per standard rate above the nominal one {1, 2, 4, 5, 8
//Mb/s}: n1 intervals within a fifth of one bit, nfit within a fifth of k bits (k <= EYE_KMAX_D), and their sum and k
//sum (bit = sum / k). The highest rate with n1 >= max(8, total / 8) and nfit >= 3/4 of the total, once the total is at
//least EYE_RATE_MIN_N, is the estimate; its measured bit must lie within EYE_RATE_SNAP_PPM of the standard one. A hand-
//set data rate (eye_cfg.rate_hand: EYE_M_RATES changed data_bps since the defaults) is checked, never replaced.
#define EYE_RATE_N         5
#define EYE_RATE_MIN_N     64         //intervals before the first decision
#define EYE_RATE_MAX_N     512        //intervals without a rate passing: give up
#define EYE_RATE_GIVEUP    128        //captures after the levels without enough intervals: give up
#define EYE_RATE_SNAP_PPM  50000      //the measured bit within 5 % of the standard rate's
#define EYE_RATE_MIN_PS    100000     //shorter intervals are glitches
#define EYE_RATE_WHY_NONE  0
#define EYE_RATE_WHY_FEW   1          //too few data-phase edges (classic CAN traffic, an idle bus, a short record)
#define EYE_RATE_WHY_SNAP  2          //no standard rate within 5 % of what the intervals say
#define EYE_RATE_WHY_HAND  3          //the estimate differs from the data rate set by hand (kept)
#define EYE_RATE_WHY_REEST 4          //fw 0.4.9: not a failure: the running watch found another data rate and replaced it
#define EYE_RATE_WHY_RELV  5          //fw 0.4.12: not a failure: the level watch found other bus levels and measured them again
//fw 0.4.9, the rate watch: after the first decision (levels set, measuring ended, Auto setup on, a data phase configured) every
//EYE_WATCH_EVERY-th capture feeds a second estimate. A window ends when it decides (eye_rate_pick) or after EYE_RATE_MAX_N
//intervals / EYE_RATE_GIVEUP captures without one. A standard rate other than the configured one in EYE_WATCH_CONFIRM windows
//in a row replaces it (the rate's preset, phase data as at the start, map and counters cleared) when the data rate was not
//set by hand, else only flags it (EYE_AUTO_RATE_FAIL, why HAND: "bus rate differs"); the same rate, or a window without a
//decision, starts the count again. After a change the watch waits EYE_WATCH_COOL captures (the new map must fill first).
#define EYE_WATCH_EVERY    2
#define EYE_WATCH_CONFIRM  2
#define EYE_WATCH_COOL     8
//fw 0.4.12, the level watch: after the first decision every EYE_LVWATCH_EVERY-th capture's histogram gives the two bus levels
//again (the estimate of the start, eye_two_levels). A recessive or dominant level more than EYE_LVWATCH_PCT % of the swing
//(at least EYE_LVWATCH_MIN_MV) from the one the configuration holds (threshold +- 5 x hysteresis) in EYE_LVWATCH_CONFIRM
//windows in a row, within that distance of each other, are measured again as at the start (eye_auto_levels: threshold, band,
//mask, trigger and, unless by hand, range; map and counters cleared); then EYE_LVWATCH_COOL captures of rest. Levels set by
//hand end the watch (the LEVELS status goes with them).
#define EYE_LVWATCH_EVERY   2
#define EYE_LVWATCH_CONFIRM 3
#define EYE_LVWATCH_COOL    8
#define EYE_LVWATCH_PCT     15
#define EYE_LVWATCH_MIN_MV  100
//fw 0.4.13, signal quality (docs/plans/canfd-eye-render.md section 18): a traffic-light grade from four measured metrics (worst of),
//and, as information only, the shape of the rising and falling edges (reflection steps). Every threshold lives in the one
//table eye_qcrit_default (eye_core.c); the ones listed here are the evaluation's own constants.
#define EYE_QM_MARGIN      0          //mask margin, % of the configured mask (it can grow by this much before the first hit)
#define EYE_QM_WIDTH       1          //eye width (the usable sample-point window), per mille of the UI
#define EYE_QM_HEIGHT      2          //eye height, per mille of the measured swing (needs the levels of Auto setup)
#define EYE_QM_TIE         3          //TIE peak to peak, per mille of the UI (lower is better)
#define EYE_QM_N           4
#define EYE_Q_NONE         0          //grades: nothing to judge yet
#define EYE_Q_GOOD         1
#define EYE_Q_WARN         2
#define EYE_Q_BAD          3
#define EYE_Q_REF          4          //fw 0.4.16: a tone only (badge and overlay title of the Auto-Track reference mask), never a grade
#define EYE_Q_MIN_WFM      100        //fewer tested waveforms: the grade is provisional
#define EYE_Q_MIN_TIE_N    20         //fewer TIE edges: no TIE grade
#define EYE_Q_SCALE_MAX    4000       //mask scale (permille) the margin tracking starts from and is capped at
#define EYE_Q_SHOW_MAX_PCT 100        //the screen shows "+100%+" from here (the wire carries the value)
#define EYE_Q_RELAX_BPS    8000000    //from this rate the eye width's good limit is the relaxed one
#define EYE_Q_DOM_LO_MV    1500       //dominant differential level of ISO 11898-2 at 60 ohm [U]: a range label, never a grade
#define EYE_Q_DOM_HI_MV    3000
#define EYE_QV_MARGIN      0x01       //valid bits of eye_quality (the metric was judged)
#define EYE_QV_WIDTH       0x02
#define EYE_QV_HEIGHT      0x04
#define EYE_QV_TIE         0x08
#define EYE_QV_LEVELS      0x10       //the bus levels are known (Auto setup measured them)
#define EYE_QV_HMARGIN     0x20       //fw 0.4.16 (reference values, never graded): horizontal margin in UI / vertical margin in mV / the
#define EYE_QV_VMARGIN     0x40       //margin at which 0.1 % of the folded samples hit the mask
#define EYE_QV_RATE01      0x80
#define EYE_Q_HIST_BINS    200        //fw 0.4.16: histogram of the mask scale per folded sample, 10 permille per bin from 0 to 2000
#define EYE_Q_HIST_BIN_PM  10
#define EYE_Q_RATE01_MIN_N 1000       //folded samples before the 0.1 % point means anything
//fw 0.4.17 (protocol 1.41), INFORMATION ONLY, never in a grade: the ISO 11898-2:2016 "transmitted recessive bit width" tBit(Bus)
//(docs/plans/canfd-eye-render.md section 22). Measured on VDiff for one recessive bit, from the falling edge through 0.5 V
//(dominant to recessive) to the next rising edge through 0.9 V (Figure 5); only single-bit pulses (round(width / UI) == 1) of the
//differential probe count; absolute thresholds, independent of the mask mode. Table 13 (above 1 up to 2 Mbit/s) 435 .. 530 ns,
//Table 14 (above 2 up to 5 Mbit/s) 155 .. 210 ns are limits of the transceiver test circuit (RL 60 ohm, C2 100 pF, TXD edges
//< 10 ns, pattern 5 dominant + 1 recessive): a bus measurement is only a reference against them.
#define EYE_RW_LO_MV       500        //the pulse starts where VDiff falls through this ...
#define EYE_RW_HI_MV       900        //... and ends where it next rises through this (after it was at or above it: armed)
#define EYE_RW_MIN_N       20         //pulses before a value is shown
#define EYE_RW_ACK_MAX     16         //dropped ACK edges (ack filter) remembered per capture; more: the capture adds no pulse
#define EYE_RW_ACK_MARGIN_PS 20000    //a pulse whose interval, widened by this, holds a dropped ACK edge is not counted
#define EYE_RW_TOL_PCT     2          //a limit table applies at a shown rate within this of 2 or 5 Mbit/s
#define EYE_RW_ST_COLLECT  0          //rw_state
#define EYE_RW_ST_OK       1
#define EYE_RW_ST_NA       2
#define EYE_RW_R_NONE      0          //rw_reason
#define EYE_RW_R_FEW       1          //fewer than EYE_RW_MIN_N pulses
#define EYE_RW_R_SINGLE    2          //single-ended probe: the differential voltage is not measured
#define EYE_RW_R_GATE      3          //the validity gate is shut (eye_quality.gate says why)
#define EYE_RW_T_NONE      0          //rw_table: no ISO limit at this rate
#define EYE_RW_T_13        1          //Table 13: above 1 and up to 2 Mbit/s, tBit(Bus) 435 .. 530 ns (tBit(TXD) 500 ns)
#define EYE_RW_T_14        2          //Table 14: above 2 and up to 5 Mbit/s, tBit(Bus) 155 .. 210 ns (tBit(TXD) 200 ns)
#define EYE_RW_C_MEAN      0x01       //rw_cmp: the mean is inside the range
#define EYE_RW_C_RANGE     0x02       //... the smallest and the largest pulse are inside it too
#define EYE_QD_UNKNOWN     0          //dom_range: not known (levels, or a single-ended probe)
#define EYE_QD_INSIDE      1
#define EYE_QD_BELOW       2
#define EYE_QD_ABOVE       3
//Edge shape: a histogram per direction of the signal around the isolated edges (the next edge at least EYE_REFL_AHEAD_PS away,
//the previous one at least EYE_REFL_BEHIND_PS): EYE_REFL_W samples (EYE_REFL_W / 2 before the crossing, nearest sample = column
//EYE_REFL_W / 2) by EYE_REFL_BINS voltage bins of EYE_REFL_BIN_PM per mille of the swing, from -EYE_REFL_LO_BINS bins below the
//low level, 8 bits per cell (all cells halve when one would pass 255). The median per column gives the profile.
#define EYE_REFL_W         80
#define EYE_REFL_BINS      64
#define EYE_REFL_BIN_PM    25
#define EYE_REFL_LO_BINS   12
#define EYE_REFL_AHEAD_PS  150000
#define EYE_REFL_BEHIND_PS 50000
#define EYE_REFL_MIN_N     20         //edges per direction before the profile is read
#define EYE_REFL_FLAT      40         //per mille per sample: a step is flatter than this
#define EYE_REFL_FAST      100        //... and follows a rise of at least this much in one sample
#define EYE_REFL_RISE      150        //the step ends where the profile is this far above its start
#define EYE_REFL_MAX_STEP  900        //a first step below 90 % of the swing ...
#define EYE_REFL_MIN_W_PS  15000      //... lasting at least 15 ns is a reflection step
#define EYE_REFL_RT_GOOD   150        //RT / UI per mille: good below, bad above EYE_REFL_RT_BAD (reference label only)
#define EYE_REFL_RT_BAD    300
#define EYE_REFL_DIST_MAX_BPS 2000000 //fw 0.4.16: a reflection step is only detected at a shown bit rate up to 2 Mb/s: no distance above
#define EYE_REFL_NS_PER_M_RT 10       //round-trip ns per metre of line (2 x 5 ns/m; v = 0.66 c would be 5.05): distance = flat width / this
//fw 0.4.14, the ACK edge filter (docs/plans/canfd-eye-render.md section 19). The last edge of a data region is, in a frame that ends
//inside the record, the edge the receivers drive at the ACK slot on their nominal timing behind the loop delay: off the data
//grid by a random fraction of a UI, yet within the tolerance of eye_compatible (a fifth of a bit) of it. Folded, it left a stub
//(0 V up to the threshold) near 0.85 UI that hit the mask and widened the TIE. With the filter on (eye_state.ack_filter, the
//default) the last edge of a data region is left out of the fold, the TIE and the edge statistics when the region is followed by
//something else in the record (the frame goes on in the nominal phase), or when its residual from the grid of the other edges
//is more than 1 / EYE_ACK_RES_DIV of a bit. What it would have added is counted apart (ack_edges, ack_hits), never graded.
#define EYE_ACK_RES_DIV    10
//fw 0.4.15, the record-start guard (docs/plans/canfd-eye-render.md section 20). A full-depth record (16382 samples = 8191 of the 8192
//ring words) loses its first word: the write goes on for about two words after the last word the record needs and overwrites the
//ring's oldest word, the record's word 0 = samples 0 and 1 (both cores of one word). Those two samples are the signal two words
//after the record's end (not the signal of the record's start), so a record whose start and end levels differ shows a false edge
//at sample 1..2, off the data grid. The engine takes no sample below EYE_REC_GUARD (eye_state.rec_guard) of a record into the edge
//detection, the level measurement (Auto setup, level watch), the edge profiles, the fold, the TIE or the mask test; times stay on
//the record's own axis. 2 samples = one word at every legacy rate; the 16-bit layout has one sample per word (one more is dropped).
#define EYE_REC_GUARD      2
//fw 0.4.14, the validity gate of the signal quality: why the badge says COLLECTING or N/A instead of a grade
#define EYE_QG_OK          0
#define EYE_QG_FEW         1          //COLLECTING: fewer than EYE_Q_GATE_WFM waveforms (or EYE_Q_MIN_TIE_N edges) folded
#define EYE_QG_AUTO        2          //COLLECTING: Auto setup is still measuring the bus levels
#define EYE_QG_COOL        3          //COLLECTING: a re-estimate of the rate or a re-measure of the levels just ran (cooldown)
#define EYE_QG_RATE        4          //N/A: the bit rate does not match the bus (rate fit failed, or the data rate was not confirmed)
#define EYE_QG_NODATA      5          //N/A: the data phase was asked for and Auto setup saw too few data edges
#define EYE_QG_CLIP        6          //N/A: samples outside the display range or at the ADC's end codes
#define EYE_QG_NOSIG       7          //fw 0.4.19, N/A: no signal (EYE_NS_CLOSE captures in a row without edges or below the swing floor); the first reason
#define EYE_QG_N           8
#define EYE_Q_GATE_WFM     10         //fewer tested waveforms: COLLECTING (between this and EYE_Q_MIN_WFM: provisional)
#define EYE_Q_GATE_HOLD    5          //captures a clip warning keeps the gate shut
#define EYE_Q_GATE_RATE_N  3          //captures in a row with a rate-fit warning before the gate shuts (one odd run is not a mismatch)
//fw 0.4.19 (protocol 1.42), the no-signal gate (docs/plans/canfd-eye-render.md section 24). A capture "has a signal" when it holds at least 2 edges
//and its excursion (max - min of the probe's mV, the guard samples left out) reaches the floor: 900 mV on the differential probe (the receiver's
//dominant threshold, ISO 11898-2:2016 Table 8: a record that never reaches it holds no dominant bit), 400 mV single-ended [fw]. EYE_NS_CLOSE
//captures without a signal in a row (the count of the "No edges" warning, EYE_NOEDGE_CAPS) shut the gate, the first capture with a signal opens it.
//Healthy bench sets: at most 1 capture in a row without; the dead bus (noise 0.03 .. 0.14 V) none with. Never touches a counter, the verdict or a value.
#define EYE_NS_SWING_DIFF_MV 900
#define EYE_NS_SWING_SE_MV   400
#define EYE_NS_CLOSE         32
//fw 0.4.19, CAN_H (CH1) and CAN_L (CH2) levels and the common mode (H + L) / 2, per state of VDiff, INFORMATION ONLY (differential probe only).
//A sample's state: dominant at or above EYE_LN_DOM_MV, recessive within EYE_LN_REC_LO_MV .. EYE_LN_REC_HI_MV, swapped (CAN_H below CAN_L) at or
//below EYE_LN_NEG_MV (ISO 11898-2:2016 Table 8 thresholds 0.9 / 0.5 V). Only samples of a run of one state, further than a guard (a quarter of the
//shown bit, at least EYE_LN_GUARD_MIN samples) from either end of the run, count: the edges and the ringing after them are left out; a sample at an
//ADC end code (0 / 255) on either channel too. Per state: count, sums of H, L and H + L (mV), extremes and 20 mV histograms (the p5 / p95).
#define EYE_LN_DOM_MV      900
#define EYE_LN_REC_HI_MV   500
#define EYE_LN_REC_LO_MV   (-500)
#define EYE_LN_NEG_MV      (-900)
#define EYE_LN_MIN_N       256        //settled samples of a state before its values are shown
#define EYE_LN_BIN_MV      20
#define EYE_LN_BINS        256
#define EYE_LN_GUARD_MIN   2
#define EYE_LN_REC         0          //state index
#define EYE_LN_DOM         1
#define EYE_LN_ST_COLLECT  0          //ln_state
#define EYE_LN_ST_OK       1
#define EYE_LN_ST_NA       2
#define EYE_LN_R_NONE      0          //ln_reason
#define EYE_LN_R_FEW       1
#define EYE_LN_R_SINGLE    2
#define EYE_LN_V_REC       0x01       //ln_valid: the state has EYE_LN_MIN_N settled samples
#define EYE_LN_V_DOM       0x02
//The ISO 11898-2:2016 ranges (Table 5: recessive CAN_H and CAN_L 2.0 .. 3.0 V; Table 2 at RL 50 .. 65 ohm: dominant CAN_H 2.75 .. 4.5 V, CAN_L 0.5 ..
//2.25 V) and the tolerance the instrument's absolute accuracy asks for [fw]: a mean within EYE_LN_TOL_MV of a range counts as inside it
#define EYE_LN_ISO_REC_LO  2000
#define EYE_LN_ISO_REC_HI  3000
#define EYE_LN_ISO_HDOM_LO 2750
#define EYE_LN_ISO_HDOM_HI 4500
#define EYE_LN_ISO_LDOM_LO 500
#define EYE_LN_ISO_LDOM_HI 2250
#define EYE_LN_TOL_MV      100
#define EYE_LN_OUT_H_REC   0x01       //ln_out: a mean outside its range by more than the tolerance
#define EYE_LN_OUT_L_REC   0x02
#define EYE_LN_OUT_H_DOM   0x04
#define EYE_LN_OUT_L_DOM   0x08
//Per state on the wire / in eye_quality.ln[state][]: for H, L and CM (5 each): mean, min, max, p5, p95 (mV); index = 5 x line + EYE_LN_F_*
#define EYE_LN_F_MEAN      0
#define EYE_LN_F_MIN       1
#define EYE_LN_F_MAX       2
#define EYE_LN_F_P5        3
#define EYE_LN_F_P95       4
#define EYE_LN_LINE_H      0
#define EYE_LN_LINE_L      5
#define EYE_LN_LINE_CM     10
#define EYE_LN_FIELDS      15
//fw 0.4.19, the event log (information only): a capture with mask hits, the no-signal gate shutting after a signal was seen, or an abrupt level
//change (the dominant differential or a common mode off the reference by EYE_EV_STEP_MV; the reference is everything counted before, needs
//EYE_EV_REF_N reference and EYE_EV_CAP_N own settled samples) is one event in a ring of EYE_EV_N, newest first; only while the gate is ok or
//collecting. The worst capture (most hits) keeps its raw record (EYE_MAX_SAMPLES x 2 codes). Times are ms from the first capture after the reset
//(eye_state.now_ms, the caller's tick). The capture's smallest mask scale starts at EYE_EV_SCALE_START (twice the mask: the margin shows at most +100 %).
#define EYE_EV_N           16
#define EYE_EV_HITS        0x01       //eye_event.kind
#define EYE_EV_NOSIG       0x02
#define EYE_EV_LEVEL       0x04
#define EYE_EV_STEP_MV     250
#define EYE_EV_REF_N       4096
#define EYE_EV_CAP_N       64
#define EYE_EV_SCALE_START 2000
#define EYE_EV_V_MARGIN    0x01       //eye_event.valid
#define EYE_EV_V_DOM       0x02
#define EYE_EV_V_REC       0x04
#define EYE_EV_V_CM        0x08
//fw 0.4.19, the install-check hints: codes, most severe first (the order of the codes), at most EYE_HINT_MAX; pointers, never a verdict
//(docs/plans/canfd-eye-render.md section 24: every threshold with its source tag)
#define EYE_HINT_NONE      0
#define EYE_HINT_NOSIG     1          //gate: no signal
#define EYE_HINT_RATE      2          //gate: rate mismatch / no data phase
#define EYE_HINT_SWAP      3          //CAN_H below CAN_L in the dominant state: probes or lines swapped
#define EYE_HINT_LEVEL     4          //a line level outside its ISO range (eye_quality.ln_out says which)
#define EYE_HINT_TERM_HI   5          //dominant differential at or above EYE_HINT_TERM_HI_MV: a termination missing
#define EYE_HINT_LOAD_LO   6          //dominant differential below EYE_HINT_LOAD_LO_MV: extra termination / heavy load
#define EYE_HINT_CM        7          //common-mode noise (spread) or an offset between the states
#define EYE_HINT_REFL      8          //a reflection step (stub or long line)
#define EYE_HINT_EVENTS    9          //events logged: the fault comes and goes
#define EYE_HINT_N         10
#define EYE_HINT_MAX       4
#define EYE_HINT_TERM_HI_MV 2700      //[meas] midway between 2.38 V (two terminations) and 2.97 V (one removed); ISO 2016 Table 2 upper limit 3.0 V at 50 .. 65 ohm
#define EYE_HINT_LOAD_LO_MV 2000      //[2016] Table 2 nominal 2.0 V (minimum 1.5 V = EYE_HINT_LOAD_MIN_MV)
#define EYE_HINT_LOAD_MIN_MV 1500
#define EYE_HINT_CM_SPREAD_MV 200     //[meas] healthy bench sets 40 .. 100 mV (p5 .. p95), the noisy set 300 mV
#define EYE_HINT_CM_SHIFT_MV 250      //[meas] healthy sets: the two states' common modes within 60 mV
#define EYE_HINT_REFL_MIN_PM 100      //[fw] the first step at least a tenth of the swing (a smaller one is the profile's noise)
#define EYE_HINT_REFL_MIN_DM 30       //[meas] at 2 Mb/s and below the estimated distance at least 3.0 m (the 1.52 m line shows 1.5 m)
//Acquisition preset (pc_cmds.c pc_eye_ctrl): 200 MS/s (time/div index 28, 500 ns/div), filter off, the longest
//record, a short pretrigger, Auto trigger mode (records keep coming without traffic or with a wrong level: the eye
//aligns on its own clock, not on the trigger), the trigger channel's dominant edge, RUN
#define EYE_PRESET_TIMEBASE 28
#define EYE_PRESET_TOTAL   16382
//fw 0.4.9: the pretrigger follows the nominal rate: 8 nominal bits of idle bus in front of the trigger edge (the engine
//calls a segment started only when the first edge is more than EYE_IDLE_BITS nominal bits into the record, so a frame's
//start is folded as a start and not as a ghost run) plus a few samples for the trigger and the threshold crossing not
//being the same instant. UI samples at 200 MS/s: 125 kb/s 1600, 250 kb/s 800, 500 kb/s 400, 1 Mb/s 200. The record is
//16382 samples: the pretrigger is at most half of it, so 125 kb/s gets 8192 (5 bits) and not the 12800 it would need
//(docs/plans/canfd-eye-render.md section 14).
#define EYE_PRESET_SAMPLE_HZ    200000000u
#define EYE_PRESET_PRE_MARGIN   16
#define EYE_PRESET_PRE_MAX      8192
uint32_t eye_preset_pretrigger(uint32_t nominal_bps);        //even, 8 UI + margin, at most EYE_PRESET_PRE_MAX
//canfd-render: display style (CFG byte 62, set under EYE_M_PERSIST; 0 = Graded, heat ramp, log intensity, guides on,
//measured samples only (one cell per sample, no lines) painted with glow. The defaults (eye_cfg_defaults) are that plus EYE_DISP_NOGUIDES (0x20): the guides are OFF by
//default since ui-restyle v6, Eye defaults restores that). Trace: Glow 0, Dots SHARP,
//Lines LINES | SHARP (LINES without SHARP: lines with glow, MCP only). The counters and results do not depend
//on it; the map does only through EYE_DISP_LINES (switching it, or CLASSIC with LINES set, clears the map).
#define EYE_DISP_PAL       0x03       //palette: 0 heat (Keysight-like hues), 1 phosphor green, 2 teal (single family, luminance rising)
#define EYE_PAL_HEAT       0
#define EYE_PAL_MONO       1
#define EYE_PAL_LUMA       2
#define EYE_PAL_COUNT      3
#define EYE_DISP_LINEAR    0x04       //intensity linear in the count up to map_max instead of logarithmic
#define EYE_DISP_SHARP     0x08       //Graded: no glow (each measured cell alone); 0 = glow, a 3 x 3 kernel around each cell when painting
#define EYE_DISP_CLASSIC   0x10       //the renderer before canfd-render: one map cell per sample, eye_render_classic
#define EYE_DISP_NOGUIDES  0x20       //Graded: no decision guides (Dom / Th / Rec, mask extent, SP); drawing only
#define EYE_DISP_LINES     0x40       //Graded: consecutive samples of a run joined by 1-cell lines in the map (drawn, not measured)
#define EYE_DISP_ALL       0x7F
#define EYE_FOLD_LINES(d)  (((d) & (EYE_DISP_LINES | EYE_DISP_CLASSIC)) == EYE_DISP_LINES)
#define EYE_LIMIT_HI_OFF   32767
#define EYE_LIMIT_LO_OFF   (-32768)

//States, verdicts, warnings (RESULT body bytes 0, 1, 3)
#define EYE_ST_OFF         0
#define EYE_ST_RUNNING     1
#define EYE_ST_PAUSED      2
#define EYE_ST_DONE        3
#define EYE_V_NONE         0
#define EYE_V_PASS         1
#define EYE_V_FAIL         2
#define EYE_W_FEW_SPU      0x01
#define EYE_W_CLIPPED      0x02
#define EYE_W_NO_EDGES     0x04
#define EYE_W_RATE         0x08
#define EYE_W_CH_OFF       0x10
#define EYE_W_OVERFLOW     0x20

//Interval classes (eye_classify)
#define EYE_C_NEITHER      0
#define EYE_C_N_ONLY       1
#define EYE_C_D_ONLY       2
#define EYE_C_BOTH         3

typedef struct
{
  uint32_t nominal_bps;
  uint32_t data_bps;
  uint8_t  phase;
  uint8_t  probe;
  uint8_t  clock;
  uint8_t  sync_edge;
  int16_t  threshold_mv;
  uint16_t hysteresis_mv;
  int16_t  band_lo_mv;
  int16_t  band_hi_mv;
  int16_t  v_min_mv;
  int16_t  v_max_mv;
  uint16_t sp_nominal_pm;
  uint16_t sp_data_pm;
  uint8_t  mask_shape;
  uint8_t  persist;
  uint16_t mask_hw_pm;
  uint16_t mask_corner_pm;
  int16_t  mask_vc_mv;
  uint16_t mask_hh_mv;
  int16_t  mask_margin_pct;
  int16_t  limit_hi_mv;
  int16_t  limit_lo_mv;
  uint8_t  criterion;
  uint8_t  flags;
  uint16_t fail_limit;
  uint32_t test_waveforms;
  uint16_t sp_tol_ppm;
  uint8_t  display;                 //canfd-render: CFG byte 62 (was reserved 0), EYE_DISP_*; drawing only
  uint8_t  auto_status;             //canfd-render: CFG byte 63 (was reserved 0), EYE_AUTO_*; read only
  uint8_t  rate_hand;               //canfd-render P3, not on the wire: data_bps was changed by hand (EYE_M_RATES) since the
                                    //defaults; Auto setup then only checks it against the bus
} eye_cfg;

//canfd-render auto setup P3: what the data-rate estimate has seen since the levels were set (eye_rate_add)
typedef struct
{
  uint32_t total;                   //data-phase intervals
  uint32_t n1[EYE_RATE_N];          //within a fifth of one bit of the standard rate
  uint32_t nfit[EYE_RATE_N];        //within a fifth of k bits, k <= EYE_KMAX_D
  uint32_t sk[EYE_RATE_N];          //sum of k over those
  int64_t  sd[EYE_RATE_N];          //sum of the intervals (ps) over those
} eye_rate_acc;

typedef struct
{
  int32_t  t;                       //crossing time, Q16 samples
  uint8_t  pol;                     //1 rising (to the high state), 0 falling
  uint8_t  cls;                     //class of the interval to the next edge (EYE_C_*)
  uint8_t  use;                     //1: on the run's bit grid (fit and fold), 0: skipped (a glitch's edges)
  uint8_t  k1;                      //fw 0.4.19: a rising edge one bit after the falling edge before it, both on the grid (the bit recovery's one-bit recessive run)
} eye_edge;

typedef struct
{
  int16_t  min_hi;                  //lowest sample at or above the threshold (32767: none)
  int16_t  max_lo;                  //highest sample below it (-32768: none)
  uint32_t band;                    //samples inside the indeterminate band
  uint32_t total;
} eye_col;

//fw 0.4.13: the last evaluation of the signal quality (eye_quality_update, after every capture; cleared with the counters)
typedef struct
{
  uint8_t  grade;                   //EYE_Q_*: the worst grade of the metrics that could be judged (EYE_Q_NONE: none)
  uint8_t  provisional;             //fewer than EYE_Q_MIN_WFM waveforms tested
  uint8_t  decider;                 //EYE_QM_* of the metric that decides (0xFF: none)
  uint8_t  valid;                   //EYE_QV_*
  uint8_t  mgrade[EYE_QM_N];        //grade per metric (EYE_Q_NONE: not judged)
  uint8_t  hand;                    //bit per metric: the criterion was set by hand
  uint8_t  dom_range;               //EYE_QD_*
  uint8_t  dom_low;                 //the probe is CH2 (CANL): the dominant level is the lower one
  uint8_t  gate;                    //fw 0.4.14: EYE_QG_*; not EYE_QG_OK: grade, decider and mgrade are EYE_Q_NONE (COLLECTING / N/A)
  uint8_t  ref;                     //fw 0.4.16: the mask is the Auto-Track reference one: the grade is shown neutral ("REF"), not as a standard grade
  int16_t  hmargin_pm;              //fw 0.4.16 reference (valid HMARGIN): the mask's half width can grow by this much (per mille of the UI) before a hit
  int16_t  vmargin_mv;              //... the half height by this much (valid VMARGIN); negative: hits
  int8_t   rate01_pct;              //... the scale at which 0.1 % of the folded samples hit, % of the mask, -100 .. +100 (valid RATE01)
  int16_t  margin_pct;              //mask margin (valid MARGIN): the mask can grow by this much % before the first hit; < 0: hits
  uint16_t width_pm;                //eye width, per mille of the UI (valid WIDTH)
  int16_t  height_mv;               //eye height in mV (valid HEIGHT)
  int16_t  height_pm;               //... per mille of the swing (valid HEIGHT and LEVELS)
  uint32_t tie_pp_ps;               //TIE peak to peak (valid TIE)
  uint16_t tie_pp_pm;               //... per mille of the UI
  int16_t  dom_mv, rec_mv;          //measured levels (valid LEVELS)
  int16_t  good[EYE_QM_N], warn[EYE_QM_N];     //the criteria in force (units of the metric)
  uint32_t wfm_tested, wfm_failed;
  uint8_t  filter;                  //fw 0.4.14: the ACK edge filter is on
  uint32_t ack_edges, ack_hits;     //fw 0.4.14: left out by the filter since the counters were cleared (not in any grade)
  //fw 0.4.17, the recessive bit width tBit(Bus), information only (wire bytes 128..159)
  uint8_t  rw_state;                //EYE_RW_ST_*
  uint8_t  rw_reason;               //EYE_RW_R_*
  uint8_t  rw_table;                //EYE_RW_T_*: the ISO limit table that applies at the shown rate
  uint8_t  rw_cmp;                  //EYE_RW_C_* (with a table and pulses)
  uint32_t rw_n;                    //single-bit pulses counted since the counters were cleared
  uint32_t rw_min_ps, rw_mean_ps, rw_max_ps;
  uint32_t rw_ui_ps;                //the shown UI the pulses were sorted by
  uint16_t rw_lo_ns, rw_hi_ns;      //the table's range (0 without a table)
  uint32_t rw_nr;                   //fw 0.4.19 (wire byte 156): single recessive bits whose VDiff never fell below EYE_RW_LO_MV (did not reach recessive)
  //fw 0.4.19 (protocol 1.42), information only: the CAN_H / CAN_L levels and the common mode (wire bytes 160..235)
  uint8_t  ln_state;                //EYE_LN_ST_*
  uint8_t  ln_reason;               //EYE_LN_R_*
  uint8_t  ln_valid;                //EYE_LN_V_*
  uint8_t  ln_out;                  //EYE_LN_OUT_*
  uint32_t ln_n[2];                 //settled samples [recessive, dominant]
  uint32_t ln_swap;                 //settled samples with CAN_H more than 0.9 V below CAN_L
  int16_t  ln[2][EYE_LN_FIELDS];    //[state][EYE_LN_LINE_* + EYE_LN_F_*], mV
  //the hints (wire 236..243) and the event log header (244..279) and the worst record's header
  uint8_t  hint_n;
  uint8_t  hint[EYE_HINT_MAX];
  uint32_t ev_total, ev_first_ms, ev_last_ms, ev_now_ms;
  uint8_t  ev_count;
  uint8_t  wr_valid;
  uint16_t wr_n;
  uint32_t wr_hits, wr_capture, wr_ps, wr_t_ms;
} eye_quality;

//One event of the log (wire: 24 bytes, docs/protocol.md row 85)
typedef struct
{
  uint32_t t_ms;                    //since the first capture after the reset
  uint32_t capture;                 //eye_state.captures at the event
  uint32_t hits;                    //mask / limit hits in that capture
  int16_t  margin_pct;              //the capture's smallest mask margin (valid EYE_EV_V_MARGIN), at most +100
  int16_t  dom_mv, rec_mv;          //the capture's mean dominant / recessive VDiff (valid EYE_EV_V_DOM / V_REC)
  int16_t  cm_mv;                   //its common mode, the dominant one when that was measured (valid EYE_EV_V_CM)
  uint8_t  kind;                    //EYE_EV_*
  uint8_t  valid;                   //EYE_EV_V_*
} eye_event;

//The statistics of one state of VDiff (see EYE_LN_*)
typedef struct
{
  uint32_t n;
  int64_t  sh, sl, ss;              //sums of CAN_H, CAN_L, CAN_H + CAN_L (mV)
  int32_t  hmin, hmax, lmin, lmax, smin, smax;
  uint32_t hh[EYE_LN_BINS], hl[EYE_LN_BINS], hs[EYE_LN_BINS];   //20 mV bins of H and L, 40 mV bins of H + L
} eye_ln;

//The edge shape, read from the histograms (eye_refl_read): index 0 = Rec -> Dom, 1 = Dom -> Rec. Information only.
typedef struct
{
  uint8_t  ok[2];                   //profile read (at least EYE_REFL_MIN_N edges)
  uint8_t  rt_ok[2];                //10 % and 90 % crossed inside the window
  uint8_t  step[2];                 //a reflection step was found (first step < EYE_REFL_MAX_STEP and wide enough)
  uint8_t  rt_label[2];             //EYE_Q_GOOD / WARN / BAD by RT / UI (EYE_Q_NONE without rt_ok)
  uint32_t n[2];                    //edges counted
  uint32_t rt_ps[2];                //10-90 % rise time
  uint16_t rt_ui_pm[2];             //... per mille of the UI of the phase shown
  uint16_t step_pm[2];              //first step, per mille of the swing (0 without a step plateau)
  uint32_t width_ps[2];             //its flat width
  uint16_t dist_dm[2];              //estimated distance to the reflection, decimetres (flat width in ns / 10 ns per metre round trip, EYE_REFL_NS_PER_M_RT)
  uint8_t  dist_ok;                 //fw 0.4.16: the shown bit rate is at most EYE_REFL_DIST_MAX_BPS (steps are only detected there)
} eye_refl;

typedef struct
{
  uint16_t *map;                    //EYE_W x EYE_H, row-major (map[row * EYE_W + x])
  int16_t  *work;                   //EYE_MAX_SAMPLES mV
  eye_edge *edges;                  //EYE_MAX_EDGES
  eye_col  *cols;                   //EYE_UI_COLS

  eye_cfg  cfg;

  uint8_t  state, verdict, warn, last_warn;
  uint32_t captures, wfm_tested, wfm_failed, uis_tested, uis_failed, mask_hits, limit_hits;
  uint64_t samples;
  uint32_t edges_used, runs, seq, map_max;
  uint32_t sample_ps, t_shown_q16;
  uint32_t nedges;                  //edges of the last capture

  //TIE (ps) and the recovered rate (ppm) since the reset
  int64_t  tie_sum;
  uint64_t tie_sq;
  int32_t  tie_min, tie_max;
  uint32_t tie_n;
  int64_t  ppm_sum;
  uint32_t ppm_n;

  //Per capture
  uint32_t cap_uis, cap_hits;

  //canfd-render: captures in a row with fewer than 2 edges (the NO_EDGES warning)
  uint32_t noedge_run;

  //canfd-render auto setup: captures measured since the counters were cleared; the trigger level found (raw code of
  //the trigger channel, CH2 with probe CH2, else CH1) and 1 until the caller wrote it
  uint32_t auto_caps;
  uint8_t  auto_trig_code;
  uint8_t  auto_trig_new;

  //canfd-render auto setup P3: the data-rate estimate (cleared with the counters), captures since the levels, and why it
  //failed (EYE_RATE_WHY_*; cleared when a configuration without the failure bit is set, for the screen's line)
  eye_rate_acc rate;
  uint32_t rate_caps;
  uint8_t  rate_why;

  //fw 0.4.9: the rate watch (EYE_WATCH_*): the window's estimate, its captures, the windows in a row that disagreed, the
  //captures to wait; cleared with the counters
  eye_rate_acc watch;
  uint32_t watch_caps;
  uint8_t  watch_miss;
  uint8_t  watch_cool;

  //fw 0.4.12: the level watch: the disagreeing windows in a row, the sums of their levels (mV), the captures to wait
  uint8_t  lvw_n;
  uint8_t  lvw_cool;
  int32_t  lvw_lo;
  int32_t  lvw_hi;

  //fw 0.4.13, signal quality: the smallest scale (permille of the configured mask) at which a folded sample is inside it,
  //the grades of the last evaluation (hysteresis), the criteria set by hand, the detail overlay, the last evaluation, the bus
  //levels Auto setup measured (valid for the probe they were measured with) and the edge-shape histograms
  uint16_t q_scale_pm;
  //fw 0.4.16, reference margins (cleared with the counters): the smallest half width (Q16 UI) at which a sample is inside the mask at its
  //height, the smallest half height (mV) at its width (INT32_MAX: none), and the histogram of the mask scale of every folded sample
  int32_t  q_hw_q16;
  int32_t  q_hh_mv;
  uint32_t q_hist[EYE_Q_HIST_BINS];
  uint32_t q_hist_n;
  uint8_t  q_prev[EYE_QM_N];
  uint8_t  q_hand;
  uint8_t  q_overlay;
  int16_t  q_crit[EYE_QM_N][2];
  eye_quality q;
  int16_t  lvl_lo, lvl_hi;
  uint8_t  lvl_ok, lvl_probe;
  int16_t  refl_lo;
  uint16_t refl_sw;
  int32_t  refl_k;
  uint32_t refl_n[2];
  uint8_t  refl_h[2][EYE_REFL_W][EYE_REFL_BINS];

  //fw 0.4.14: the ACK edge filter (on / off: kept when the counters are cleared, never saved), what it left out since the counters
  //were cleared, and the captures a clip / rate-fit warning still holds the quality gate (cleared with the counters)
  uint8_t  ack_filter;
  uint32_t ack_edges, ack_hits;
  uint8_t  q_hold[2];

  //fw 0.4.15: the record-start guard in samples (EYE_REC_GUARD; not on the wire, never saved; a host test may set 0)
  uint8_t  rec_guard;

  //fw 0.4.17: the recessive bit width accumulator (cleared with the counters): pulses, smallest, largest (ps), sum (ps)
  uint32_t rw_n, rw_min, rw_max;
  uint64_t rw_sum;
  uint32_t rw_nr;                   //fw 0.4.19: single recessive bits that did not reach recessive

  //fw 0.4.19: the caller's millisecond tick at the capture (eye_view.c: timer0ticks; a host test sets it); the event log's clock
  uint32_t now_ms;
  //the no-signal gate (cleared with the counters): captures in a row without a signal, the gate is shut, a signal was seen, this capture shut it
  uint8_t  ns_run, ns_closed, ns_seen, ns_edge;
  //this capture's smallest mask scale (permille; EYE_EV_SCALE_START at the start of a capture), the CAN_H / CAN_L statistics per state (EYE_LN_REC /
  //EYE_LN_DOM), settled samples with CAN_H below CAN_L, and this capture's own sums per state (for the event log)
  uint16_t cap_scale_pm;
  eye_ln   ln[2];
  uint32_t ln_swap;
  uint32_t ln_cap_n[2];
  int64_t  ln_cap_sh[2], ln_cap_sl[2], ln_cap_ss[2];
  //the event log: the zero of its clock, the totals, the ring (newest first) and the worst capture's raw record
  uint8_t  ev_t0_set;
  uint32_t ev_t0, ev_total, ev_first_ms, ev_last_ms, ev_now_ms;
  uint8_t  ev_count;
  eye_event ev_ring[EYE_EV_N];
  uint8_t  wr_valid;
  uint16_t wr_n;
  uint32_t wr_hits, wr_capture, wr_ps, wr_t_ms;
  uint8_t  wr_ch[2][EYE_MAX_SAMPLES];
} eye_state;

typedef struct
{
  uint8_t  state, verdict, phase, warn;
  uint32_t captures, wfm_tested, wfm_failed, uis_tested, uis_failed, mask_hits, limit_hits;
  uint64_t samples;
  uint32_t edges_used, runs, sample_ps, ui_ps;
  int32_t  rate_ppm;
  uint32_t tie_rms_ps, tie_pp_ps;
  int16_t  eye_height_mv;
  uint16_t eye_width_pm, sp_lo_pm, sp_hi_pm, sp_rec_pm, sp_cfg_pm, centre_pm, spu_x10;
  uint16_t map_w, map_h;
  uint32_t map_max, seq;
} eye_result;

#define EYE_CFG_LEN        64
#define EYE_RESULT_LEN     96

//EYE_SET_CFG mask bits (caps bit 30 CANFD_EYE, design section 7.1) and effects
#define EYE_M_RATES        0x0001
#define EYE_M_PHASE        0x0002
#define EYE_M_PROBE        0x0004
#define EYE_M_CLOCK        0x0008
#define EYE_M_LEVELS       0x0010
#define EYE_M_RANGE        0x0020
#define EYE_M_SAMPLE_POINT 0x0040
#define EYE_M_MASK         0x0080
#define EYE_M_LIMITS       0x0100
#define EYE_M_PERSIST      0x0200
#define EYE_M_CRITERION    0x0400
#define EYE_M_SP_TOL       0x0800
#define EYE_M_DEFAULTS     0x1000
#define EYE_M_ALL          0x1FFF
#define EYE_M_CLEARS_MAP   (EYE_M_RATES | EYE_M_PHASE | EYE_M_PROBE | EYE_M_CLOCK | EYE_M_LEVELS | EYE_M_RANGE | \
                            EYE_M_DEFAULTS)
#define EYE_M_CLEARS_COUNTS (EYE_M_CLEARS_MAP | EYE_M_SAMPLE_POINT | EYE_M_MASK | EYE_M_LIMITS | EYE_M_CRITERION)
#define EYE_E_MAP_CLEARED    0x01
#define EYE_E_COUNTS_CLEARED 0x02

//EYE_CTRL actions
#define EYE_A_STATUS       0
#define EYE_A_START        1
#define EYE_A_PAUSE        2
#define EYE_A_RESET        3
#define EYE_A_EXIT         4
#define EYE_PM_NONE        0xFFFF
#define EYE_HEIGHT_NONE    (-32768)

//Integer helpers shared with the Python reference (b > 0): rounding half away from zero, floor
int64_t  eye_div_round(int64_t a, int64_t b);
int64_t  eye_floor_div(int64_t a, int64_t b);
uint64_t eye_isqrt64(uint64_t v);

//Code -> mV table of a channel at the probe tip: GET_CHANNEL's uV per code x 256 and 0 V code x 256, the probe index
//0..6 (0.5x .. 1000x); mv = round((code x 256 - zero_q8) x uv_q8 x probe x 2 / (65536 x 1000 x 2)), clamped to i16
void     eye_code_lut(int16_t *lut, uint32_t uv_q8, int32_t zero_q8, uint8_t probe);

//Bit period in Q16 samples: 10^12 x 2^16 / (bps x sample_ps), floor
uint32_t eye_bit_q16(uint32_t bps, uint32_t sample_ps);

//Configuration: defaults per probe mode, the check (-1 = valid, else the CFG body offset of the first bad field), the
//wire format (64 bytes; mask and effects at 0..7 are the caller's)
void     eye_cfg_defaults(eye_cfg *c, uint8_t probe);              //ISO Fixed mask (fw 0.4.16)
//fw 0.4.16: the mask centre / half height of a mask mode for c->probe and c->threshold_mv: ISO Fixed (rel = 0) 700 / 200 mV differential,
//2850 / 100 (CH1), 2150 / 100 (CH2); Auto-Track (rel = 1) the probe's pre-0.4.16 defaults (700 / 300, the threshold / 150)
void     eye_cfg_mask_defaults(eye_cfg *c, uint8_t rel);
int      eye_cfg_check(const eye_cfg *c);
void     eye_cfg_pack(const eye_cfg *c, uint8_t *p);
void     eye_cfg_unpack(eye_cfg *c, const uint8_t *p);
uint16_t eye_cfg_sp_pm(const eye_cfg *c);                   //the sample point of the phase shown

//canfd-render rate presets (docs/plans/canfd-eye-render.md section 11): the settings that depend on the bit rates, one set per
//rate pair. A rate change (RATES, Auto setup's data-rate estimate) moves every one of them that still equals the preset
//of the OLD rates to the preset of the NEW rates; one that differs was set by hand and stays. There is no flag: "set by hand"
//is "differs from the preset of the rates in force" (eye_preset_hand), so it holds across every writer and a reboot. The
//Defaults action keeps the rates and sets all five to their presets. At 500 kb/s / 2 Mb/s the preset is the old fixed
//default (sample points 80 / 75 %, tolerance 1000 ppm, mask half width 15 %, corner 5 %). Voltages are not here: they
//come from the probe's defaults and Auto setup's measured levels, not from the rate.
typedef struct
{
  uint16_t sp_nominal_pm, sp_data_pm, sp_tol_ppm, mask_hw_pm, mask_corner_pm;
} eye_preset;

#define EYE_PRE_SP_NOMINAL 0x01
#define EYE_PRE_SP_DATA    0x02
#define EYE_PRE_SP_TOL     0x04
#define EYE_PRE_MASK_HW    0x08
#define EYE_PRE_MASK_CORNER 0x10
#define EYE_PRE_ALL        0x1F

void     eye_preset_for(uint32_t nominal_bps, uint32_t data_bps, eye_preset *p);
void     eye_preset_apply(eye_cfg *c);                                  //all five to the preset of c's rates
void     eye_preset_follow(eye_cfg *c, uint32_t old_nominal, uint32_t old_data);   //the rates of c are new; see above
uint8_t  eye_preset_hand(const eye_cfg *c);                             //EYE_PRE_* of the settings that differ from the preset

//fw 0.4.8 settings persistence (docs/plans/canfd-eye-render.md section 13): the core settings in the three unused words 204..206
//of the SD settings record (sector 709), packed at the power-off save and restored at boot. Each word has its own marker in
//bits 15..12 (0xE, 0xD, 0xC; a record that never held them has 0 there) and every field is range checked on restore, a bad
//one leaves that item at its default (never part of the record check: srec_check_fields does not look at them).
//  word 0 (204)  0xE | nominal rate (3 bits, EYE_PERSIST_NOM_*) | data rate (4 bits, EYE_PERSIST_DAT_*) | phase | probe (2) |
//                clock | rate_hand (the data rate was chosen by hand; 0 = Auto's or the default: Auto re-estimates it)
//  word 1 (205)  0xD | display byte (7) | phase_hand | stop on fail | Auto setup off | persistence (2)
//  word 2 (206)  0xC | nominal sample point (6) | data sample point (6): 100 + 25 x n pm, 63 = the preset of the rates
//Not stored: levels, range, mask (Auto measures them at every start), limits, criterion, mask shape and size, the tolerance
//and the mask-hand mark. A rate that is not in the tables (EYE_PERSIST_NOM_N / DAT_N entries) is not stored: both rates
//then come back as the defaults.
#define EYE_PERSIST_WORDS   3
#define EYE_PERSIST_NOM_N   5
#define EYE_PERSIST_DAT_N   9
#define EYE_PERSIST_M0      0xE000
#define EYE_PERSIST_M1      0xD000
#define EYE_PERSIST_M2      0xC000
#define EYE_PERSIST_SP_PRESET 63
void     eye_persist_pack(const eye_cfg *c, uint16_t *w);                     //w[EYE_PERSIST_WORDS]
void     eye_persist_restore(const uint16_t *w, eye_cfg *c);                  //c: the configuration the words give (defaults for what they do not)
//EYE_SET_CFG: merge the request's masked fields into the current configuration (DEFAULTS first: the probe of the
//request when PROBE is masked, else the current one) and check the result. Returns -1 and fills *out / *effects (the
//clearing the caller must do, EYE_E_*), or the E_BAD_ARG detail: 0 an unknown mask bit, 4 effects not 0, else the
//offset of the first bad field. Nothing is written on an error.
int      eye_cfg_merge(const eye_cfg *cur, uint32_t mask, uint32_t req_effects, const eye_cfg *req, eye_cfg *out,
                       uint32_t *effects);

//State: buffers given by the caller, configuration, clearing
void     eye_init(eye_state *s, uint16_t *map, int16_t *work, eye_edge *edges, eye_col *cols);
void     eye_set_cfg(eye_state *s, const eye_cfg *c);       //no clearing: the caller decides (eye_clear_*)
void     eye_clear_map(eye_state *s);
void     eye_clear_counts(eye_state *s);                    //counters, verdict, statistics, TIE

//One capture: CH1 and CH2 codes (n samples each; the probe mode picks), the sample period, code -> mV tables. Returns
//the samples folded. Does nothing unless the state is EYE_ST_RUNNING.
uint32_t eye_add_capture(eye_state *s, const uint8_t *ch1, const uint8_t *ch2, uint32_t n, uint32_t sample_ps,
                         const int16_t *lut1, const int16_t *lut2);

//Building blocks (exported for the tests)
uint32_t eye_edges(const int16_t *v, uint32_t n, int16_t thr, uint16_t hyst, eye_edge *e, uint32_t max, int *overflow);
int      eye_compatible(int32_t d, int32_t t, int32_t kmax);
uint8_t  eye_classify(int32_t d, uint32_t tn, uint32_t td);
int      eye_mask_inside(int32_t dx_q16, int32_t dy_mv, int32_t w_q16, int32_t c_q16, int32_t h_mv);

//canfd-render auto setup: two levels of a histogram h[nb] (nb <= EYE_AUTO_BINS). Window sums over 5 bins; the larger
//peak p1; the other p2 maximises window x distance^2 at least min_sep bins away; p2's window must hold >= 1/32 of the
//samples and the lowest window between them at most half of p2's. Each level is the centroid of the 9 bins around its
//peak in Q4 bins (bin i's centre = 16 i + 8). Returns 1 with lo < hi, 0 when the histogram has no such two levels.
int      eye_two_levels(const uint16_t *h, uint32_t nb, uint32_t min_sep, int32_t *lo_q4, int32_t *hi_q4);
//The configuration the measured levels give (mV): threshold midway, hysteresis and the band's half width a tenth of
//the swing (hysteresis 20 .. 2000), range half a swing (at least EYE_AUTO_RANGE_MIN_MARGIN_MV) beyond each level in 100 mV steps unless EYE_FLAG_RANGE_HAND; the mask is not changed
//(fw 0.4.16: except in Auto-Track, EYE_FLAG_MASK_REL, when it was not set by hand: centre = threshold, half height 15 % of the swing),
//EYE_AUTO_MASK_WARN when it (half height with its margin) comes within a tenth of the swing of either level.
//Returns the status bits (EYE_AUTO_LEVELS | maybe MASK_WARN), 0 when the result would not pass eye_cfg_check.
uint8_t  eye_auto_levels(const eye_cfg *cur, int32_t lo_mv, int32_t hi_mv, eye_cfg *out);

//canfd-render auto setup P3: the standard data rates (ascending), the intervals of one capture's edges e[0..m) into *a, and
//the decision from what *a holds. eye_rate_pick returns 1 with *bps (the highest standard rate above the nominal one that
//explains the intervals) and *err_ppm (its measured bit's deviation), -1 when that deviation is above EYE_RATE_SNAP_PPM
//(*bps and *err_ppm filled), 0 when no rate does (or fewer than EYE_RATE_MIN_N intervals).
extern const uint32_t eye_rate_std[EYE_RATE_N];
void     eye_rate_add(eye_rate_acc *a, const eye_edge *e, uint32_t m, uint32_t sample_ps, uint32_t nominal_bps);
int      eye_rate_pick(const eye_rate_acc *a, uint32_t nominal_bps, uint32_t *bps, int32_t *err_ppm);

//Results computed from the counters and the column statistics
void     eye_result_get(const eye_state *s, eye_result *r);
void     eye_result_pack(const eye_result *r, uint8_t *p);

//fw 0.4.13, signal quality (docs/plans/canfd-eye-render.md section 18). eye_quality_update runs after every capture (and
//eye_clear_counts empties the result): the four metrics (EYE_QM_*) are judged against the criteria in force (eye_qcrit_get: the
//table of eye_qcrit_default for the rate shown, or the pair set by hand), each with a hysteresis against its last grade, the
//grade is the worst of them and the metric that decides is named. Display only: nothing here changes a counter, the verdict or
//the map. eye_quality_get adds the edge shape read from the histograms; eye_quality_pack is the wire body (160 bytes from 1.41, 128 before).
#define EYE_QUALITY_LEN    664       //fw 0.4.19 (protocol 1.42): bytes 160..663 the line levels, hints, event log (row 85); 1.41 answered 160 (128..159 the recessive bit width), 1.38 .. 1.40 128
#define EYE_QUALITY_LEN_141 160
#define EYE_QSET_LEN       16
#define EYE_QS_OVERLAY     0x01       //SET_QUALITY mask bits: the overlay on / off, one criterion, all criteria back to the table
#define EYE_QS_CRITERION   0x02
#define EYE_QS_DEFAULTS    0x04
#define EYE_QS_FILTER      0x08       //fw 0.4.14 (protocol 1.39): the ACK edge filter on / off (byte 3 of the request); clears map and counters
#define EYE_QS_ALL         0x0F
void     eye_qcrit_default(uint8_t metric, uint32_t bps, int16_t *good, int16_t *warn);   //the table's pair for a rate
void     eye_qcrit_get(const eye_state *s, uint8_t metric, int16_t *good, int16_t *warn); //by hand or the table
int      eye_qcrit_check(uint8_t metric, int32_t good, int32_t warn);                      //-1 valid, else the E_BAD_ARG detail
void     eye_qcrit_set(eye_state *s, uint8_t metric, int16_t good, int16_t warn);          //by hand (checked by the caller)
void     eye_qcrit_defaults(eye_state *s);                                                //all back to the table
uint8_t  eye_qgrade(int32_t v, int32_t good, int32_t warn, int32_t hyst, uint8_t prev);   //one metric: good > warn higher is better
void     eye_quality_update(eye_state *s);
void     eye_refl_read(const eye_state *s, eye_refl *r);
void     eye_quality_get(const eye_state *s, eye_quality *q, eye_refl *r);
void     eye_quality_pack(const eye_state *s, uint8_t *p);                                 //EYE_QUALITY_LEN bytes
//fw 0.4.19: the install-check hints of a quality body (q.gate, the line statistics, ev_total) and its edge shape (Rec -> Dom): codes, most severe first
uint8_t  eye_hints(const eye_quality *q, const eye_refl *r, uint8_t *out);                 //returns the count (at most EYE_HINT_MAX)
//The event ring: entry k (0 = newest), 0 when there is none; the worst capture's raw record: the codes of channel ch (0 CH1, 1 CH2), NULL when none is kept
int      eye_event_get(const eye_state *s, uint32_t k, eye_event *e);
const uint8_t *eye_worst_record(const eye_state *s, uint32_t ch, uint32_t *n);

//Mask outline for drawing: up to 6 vertices in map coordinates x Q4 (x 0 .. EYE_W x 16, y 0 .. EYE_H x 16), the
//vertices of the copy centred in the shown UI (0 .. 1 UI). Returns the vertex count (0: no mask).
uint32_t eye_mask_outline(const eye_state *s, int32_t *x_q4, int32_t *y_q4);
//Row of a voltage (Q4, may lie outside the map)
int32_t  eye_row_q4(const eye_state *s, int32_t mv);

//Display: decay every cell by k16 (65536 = none) with a dither seed
void     eye_decay(eye_state *s, uint32_t k16, uint32_t seed);

//canfd-render (docs/plans/canfd-eye-render.md): colour-graded persistence.
//eye_palette: EYE_LEVELS steps (pal[1] .. pal[EYE_LEVELS], pal[0] unused, pal holds 256) of the palette chosen by
//display; step 1 is barely above the black background, brightness rises with the step.
//eye_norm: the top of the scale for a frame. Log: log2(1 + count) x 256 above one hit (Q8) at the 99.5th percentile of
//the lit cells (a 128-bin histogram of that value, no sort; capped at map_max), so a few very dense cells do not push
//everything else down; linear: map_max - 1. 0: every lit cell is step 1.
//eye_level: the step of a count, 1 hit = step 1, at or above the top = EYE_LEVELS.
//eye_render paints every lit cell as a 2 x 2 pixel block and leaves empty cells alone (draw the grid first: it stays
//under the traffic). Unless EYE_DISP_SHARP (glow), the count painted is (fw 0.4.10) the kernel H [1 6 1] / 8 x V [1 2 1] / 4 of
//the map, rounded to nearest, a measured cell at least 1: lit within one cell of a measured cell where the neighbours weigh
//enough, never beyond (the 8-bit codes of CH1 - CH2 land on every other 20 mV row at 1 V/div, which stripes the rails, and
//40 samples per UI leave columns between them; before 0.4.10: [1 2 1] x [1 2 1] / 16 rounded up). Display only.
//Inside the drawn mask outline: empty cells EYE_FILL_565, lit cells EYE_HIT_565 while the mask has hits.
#ifndef EYE_LEVELS
#define EYE_LEVELS         32         //palette steps (16 .. 255; the comparison PNGs show 32 and 128)
#endif
#define EYE_NORM_PERMILLE  995
#define EYE_HIT_565        0xF81F     //magenta
#define EYE_FILL_565       0x2100     //the mask's inside where it is empty: dim amber (0x20 0x20 0x00)
void     eye_palette(uint16_t *pal, uint8_t display);
uint32_t eye_log2_q8(uint32_t v);                           //log2(v) x 256, v 1 .. 65536 (64-entry mantissa table)
uint32_t eye_norm(const eye_state *s, uint8_t display);
uint32_t eye_level(uint32_t count, uint32_t top, uint8_t display);
void     eye_render(const eye_state *s, uint16_t *dst, uint32_t stride, const uint16_t *pal);

//Classic (EYE_DISP_CLASSIC, the renderer before canfd-render, kept unchanged): every cell painted as a 2 x 2 block
//through a 256-entry palette (entry 0 = empty cell) with square-root brightness of count / map_max
void     eye_render_classic(const eye_state *s, uint16_t *dst, uint32_t stride, const uint16_t *pal);

#endif
