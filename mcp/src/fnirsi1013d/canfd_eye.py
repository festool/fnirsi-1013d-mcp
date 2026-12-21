"""CAN / CAN FD eye diagram and mask test: Python reference of the firmware engine, synthetic traffic, PNG rendering.

Caps bit 30 CANFD_EYE (phase P4, protocol row 79, no minor of its own; docs/plans/canfd-eye-design.md). ``EyeEngine`` follows ``firmware/scope/eye_core.c`` integer
step by integer step (edges, run-length phase classes, per-run clock fit, 2-UI fold, mask, counters, statistics), so the
same captures give the same map, column statistics and counters (mcp/tests/test_canfd_eye.py runs both). The
simulator answers the EYE_* commands with it; the MCP tools decode the wire bodies (``EyeConfig``, ``EyeResult``) and
render the map (``render_png``).

``synth_capture`` makes CAN FD-*like* traffic for tests and the simulator: frames with an arbitration part at the
nominal rate, a rate switch inside the BRS bit, a stuffed data phase, an ACK slot and idle gaps. Field lengths are
approximations, not a conformant ISO 11898-1 frame (no CRC, no exact field layout); good enough for the eye, which only
looks at run lengths.

Every voltage default here is a user-configurable default whose source is unverified ([U] in the design doc).

Run ``python -m fnirsi1013d.canfd_eye demo --out DIR`` for PNGs of a few scenarios.
"""

from __future__ import annotations

import argparse
import dataclasses
import io
import json
import math
import struct
import sys
import zlib
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import numpy as np

# --- geometry and limits (eye_core.h) ------------------------------------------------------------------------------------

UI_COLS = 182
MAP_W = 2 * UI_COLS
MAP_H = 200
HALF_COLS = UI_COLS // 2
MAX_SAMPLES = 16384
MAX_EDGES = 2048
MIN_RUN_EDGES = 3
IDLE_BITS = 8
KMAX_N = 10
KMAX_D = 5
TOL_DIV = 5
LOOKAHEAD = 4
FIT_LIM_DIV = 64
MIN_T_SAMPLES = 4
FEW_SPU = 10
NOEDGE_CAPS = 32   # canfd-render: once a waveform was tested, NO_EDGES needs 32 captures in a row without edges

PHASE_NOMINAL, PHASE_DATA = 0, 1
PROBE_DIFF, PROBE_CH1, PROBE_CH2 = 0, 1, 2
CLOCK_RECOVERED, CLOCK_FIXED = 0, 1
SYNC_BOTH, SYNC_RISING, SYNC_FALLING = 0, 1, 2
MASK_OFF, MASK_RECT, MASK_HEX = 0, 1, 2
CRIT_HITS, CRIT_WAVEFORMS = 0, 1
FLAG_STOP_ON_FAIL = 0x01
#: canfd-render auto setup (docs/plans/canfd-eye-render.md "Auto setup"): flags bit 1 = Auto setup off (0 = on, the
#: default), set under M_PERSIST (no clearing); M_CRITERION sets bit 0 only
FLAG_AUTO_OFF = 0x02
#: fw 0.4.7, read only (reported in GET_CFG, ignored in a request): bit 2 = mask centre / half height set by hand (Auto
#: setup keeps the mask), bit 3 = phase chosen by hand (Auto setup keeps it). 0 = Auto setup may set them
FLAG_MASK_HAND = 0x04
FLAG_PHASE_HAND = 0x08
#: fw 0.4.11, read only: bit 4 = the display range was set by hand (moved away from the probe's defaults); Auto setup keeps it
FLAG_RANGE_HAND = 0x10
#: fw 0.4.16 (protocol 1.40): bit 5 = the mask mode, set under M_PERSIST. 0 = ISO Fixed (the default, always at boot): the keep-out
#: zone is the absolute receive-threshold window 0.5 .. 0.9 V of the differential probe, which nothing moves. 1 = Auto-Track (a
#: reference): the 0.4.7 .. 0.4.15 mask, centred on the measured threshold, moved by Auto setup and the level watch. Not saved.
FLAG_MASK_REL = 0x20
FLAGS_ALL = (FLAG_STOP_ON_FAIL | FLAG_AUTO_OFF | FLAG_MASK_HAND | FLAG_PHASE_HAND | FLAG_RANGE_HAND | FLAG_MASK_REL)
#: ISO Fixed mask, differential probe: centre 700 mV, half height 200 mV (0.5 .. 0.9 V); single-ended: half of it around 2.5 V
ISO_VC_MV, ISO_HH_MV = 700, 200
AUTO_RANGE_MIN_MARGIN_MV = 300   # fw 0.4.11: Auto setup's display range keeps at least this far from either level
AUTO_MASK_HH_PCT = 15    # Auto setup's mask half height, % of the measured swing
#: CFG byte 63 (was reserved 0): the auto setup's status, read only (EYE_AUTO_*)
AUTO_PRESET, AUTO_MEASURING, AUTO_LEVELS, AUTO_NO_SIGNAL = 0x01, 0x02, 0x04, 0x08
AUTO_MASK_WARN, AUTO_TRIGGER, AUTO_CANCELLED = 0x10, 0x20, 0x40
#: P3: the data rate could not be read from the bus (few data edges, no standard rate, or it differs from one set by
#: hand); data_bps is left as configured. MEASURING stays set (with LEVELS) while the rate is measured.
AUTO_RATE_FAIL = 0x80
AUTO_STATUS_NAMES = ((AUTO_PRESET, "preset"), (AUTO_MEASURING, "measuring"), (AUTO_LEVELS, "levels"),
                     (AUTO_NO_SIGNAL, "no_signal"), (AUTO_MASK_WARN, "mask_warn"), (AUTO_TRIGGER, "trigger"),
                     (AUTO_CANCELLED, "cancelled"), (AUTO_RATE_FAIL, "rate_fail"))
AUTO_NOSIG_CAPS, AUTO_GIVEUP = 8, 64
#: auto setup P3 (eye_core.h EYE_RATE_*): the data rate from the data phase's edge intervals
RATE_STD = (1_000_000, 2_000_000, 4_000_000, 5_000_000, 8_000_000)
RATE_MIN_N, RATE_MAX_N, RATE_GIVEUP, RATE_SNAP_PPM, RATE_MIN_PS = 64, 512, 128, 50_000, 100_000
RATE_WHY_NONE, RATE_WHY_FEW, RATE_WHY_SNAP, RATE_WHY_HAND, RATE_WHY_REEST, RATE_WHY_RELV = 0, 1, 2, 3, 4, 5
RATE_WHY_NAMES = {RATE_WHY_FEW: "few_data_edges", RATE_WHY_SNAP: "no_standard_rate", RATE_WHY_HAND: "differs_from_hand_set",
                  RATE_WHY_REEST: "re_estimated", RATE_WHY_RELV: "levels_re_measured"}
#: fw 0.4.12, the level watch (eye_core.h EYE_LVWATCH_*): every LVWATCH_EVERY-th capture's histogram gives the two bus levels
#: again; a level more than LVWATCH_PCT % of the swing (at least LVWATCH_MIN_MV) off the configuration's (threshold +- 5 x
#: hysteresis) in LVWATCH_CONFIRM windows in a row, within that distance of each other, is measured again as at the start
LVWATCH_EVERY, LVWATCH_CONFIRM, LVWATCH_COOL, LVWATCH_PCT, LVWATCH_MIN_MV = 2, 3, 8, 15, 100
#: fw 0.4.9, the rate watch (eye_core.h EYE_WATCH_*): after the first decision every WATCH_EVERY-th capture feeds a second
#: estimate; WATCH_CONFIRM windows in a row that name another standard rate replace a rate not set by hand (else only
#: flag it); WATCH_COOL captures of waiting after a change
WATCH_EVERY, WATCH_CONFIRM, WATCH_COOL = 2, 2, 8
#: fw 0.4.13, signal quality (eye_core.h EYE_Q* / EYE_REFL_*; docs/plans/canfd-eye-render.md section 18). Display only: four
#: metrics judged against criteria (worst of), and the shape of the edges as information.
QM_MARGIN, QM_WIDTH, QM_HEIGHT, QM_TIE = 0, 1, 2, 3
QM_N = 4
QM_NAMES = ("mask_margin", "eye_width", "eye_height", "tie")
QM_SHORT = ("Margin", "Width", "Height", "TIE")   # the badge's names
Q_NONE, Q_GOOD, Q_WARN, Q_BAD = 0, 1, 2, 3
Q_REF = 4   # fw 0.4.16: a tone only (the Auto-Track reference mask's badge), never a grade
Q_NAMES = ("none", "GOOD", "WARN", "BAD")
Q_MIN_WFM, Q_MIN_TIE_N, Q_SCALE_MAX, Q_SHOW_MAX_PCT, Q_RELAX_BPS = 100, 20, 4000, 100, 8_000_000
Q_DOM_LO_MV, Q_DOM_HI_MV = 1500, 3000
QV_MARGIN, QV_WIDTH, QV_HEIGHT, QV_TIE, QV_LEVELS = 0x01, 0x02, 0x04, 0x08, 0x10
#: fw 0.4.16, reference values (never graded): horizontal margin, vertical margin, the margin at the 0.1 % hit-rate point
QV_HMARGIN, QV_VMARGIN, QV_RATE01 = 0x20, 0x40, 0x80
Q_HIST_BINS, Q_HIST_BIN_PM, Q_RATE01_MIN_N = 200, 10, 1000
QD_UNKNOWN, QD_INSIDE, QD_BELOW, QD_ABOVE = 0, 1, 2, 3
QD_NAMES = ("unknown", "inside", "below", "above")
#: the criteria: (good, warn, good at Q_RELAX_BPS and above, hysteresis) per metric, in the metric's unit (margin %, width and
#: TIE per mille of the UI, height per mille of the swing; TIE is the one where lower is better). Proposals, not verified.
QCRIT = ((20, 0, 20, 3), (800, 600, 750, 20), (700, 500, 700, 30), (200, 350, 200, 20))
QCRIT_UNITS = ("%", "per mille UI", "per mille of the swing", "per mille UI")
QCRIT_LO = (-100, 0, -1000, 0)
QCRIT_HI = (300, 1000, 1000, 2000)
QUALITY_LEN, QSET_LEN = 664, 16   # fw 0.4.19 (protocol 1.42): 664 bytes (160 from 1.41, 128 from 1.38 to 1.40)
QUALITY_LEN_141 = 160
QUALITY_LEN_OLD = 128
#: fw 0.4.17 (protocol 1.41), information only, never in a grade (eye_core.h EYE_RW_*; docs/plans/canfd-eye-render.md section 22): the
#: ISO 11898-2:2016 "transmitted recessive bit width" tBit(Bus). VDiff falls through RW_LO_MV (dominant to recessive) ... next rises through
#: RW_HI_MV (recessive to dominant), Figure 5; only single-bit pulses (UI / 2 <= width < 3 UI / 2) of the differential probe count
RW_LO_MV, RW_HI_MV, RW_MIN_N, RW_ACK_MAX, RW_ACK_MARGIN_PS, RW_TOL_PCT = 500, 900, 20, 16, 20_000, 2
RW_ST_COLLECT, RW_ST_OK, RW_ST_NA = 0, 1, 2
RW_ST_NAMES = ("collecting", "ok", "n/a")
RW_R_NONE, RW_R_FEW, RW_R_SINGLE, RW_R_GATE = 0, 1, 2, 3
RW_T_NONE, RW_T_13, RW_T_14 = 0, 1, 2
RW_C_MEAN, RW_C_RANGE = 0x01, 0x02
#: (table number, lo ns, hi ns, nominal rate bps, name) of the ISO 11898-2:2016 tBit(Bus) limits: Table 13 (above 1 up to 2 Mbit/s, tBit(TXD)
#: 500 ns) and Table 14 (above 2 up to 5 Mbit/s, tBit(TXD) 200 ns); optional, of the transceiver test circuit
RW_TABLES = {RW_T_13: (13, 435, 530, 2_000_000), RW_T_14: (14, 155, 210, 5_000_000)}
LN_NOTE = ("information only, never graded. CAN_H = CH1, CAN_L = CH2, per state of the differential (dominant at or above 0.9 V, recessive "
           "within +-0.5 V), edges and the quarter bit around them left out; common mode = (CAN_H + CAN_L) / 2, its spread = p95 - p5. The ISO "
           "11898-2:2016 ranges are hints (Table 5 recessive 2.0 .. 3.0 V; Table 2 dominant CAN_H 2.75 .. 4.5 V, CAN_L 0.5 .. 2.25 V at RL 50 .. 65 ohm). "
           "ABSOLUTE ACCURACY IS LIMITED: the zero of the 8-bit ADC has an error of a few codes (about 36 mV per code with 10X probes, so "
           "tens of mV up to about 0.1 V, more with a moved trace), so a mean within 0.1 V of a range limit is not a finding; only a larger "
           "offset or the difference between the states is")
EV_NOTE = ("information only: a capture with mask hits, the no-signal gate shutting after a signal was seen, or an abrupt level change (the "
           "dominant differential or a common mode 250 mV off everything counted before) is one event; at most 16 are kept, newest first; "
           "times are seconds since the counters were cleared (the first capture after Reset / Start / a setting that clears them); the capture "
           "with the most mask hits keeps its raw record (scope_canfd_eye_worst_capture)")
INSTALL_NOTE = ("information only, never graded: pointers to a likely cause of a problem on the bus, most severe first, at most 4; every threshold "
                "carries its source: [2016] the standard, [meas] a bench measurement, [fw] a firmware heuristic (see basis). Not a verdict: a "
                "healthy bus can trip one when the probes or the sampling are off")
RW_NOTE = ("information only, never graded: the ISO 11898-2:2016 limits (Table 13: 435 .. 530 ns above 1 and up to 2 Mbit/s, Table 14: "
           "155 .. 210 ns above 2 and up to 5 Mbit/s; optional) belong to the transceiver test circuit (RL 60 ohm, C2 100 pF, TXD edges "
           "< 10 ns, pattern 5 dominant + 1 recessive), so a bus measurement is only a reference against them. tBit(Bus) is VDiff "
           "from the falling 0.5 V crossing (dominant to recessive) to the next rising 0.9 V crossing (recessive to dominant) of a "
           "single recessive bit; longer recessive runs and pulses at an ACK edge are not counted; not defined for up to 1 Mbit/s, "
           "nor for 8 Mbit/s in the document")
#: fw 0.4.14, the ACK edge filter (eye_core.h EYE_ACK_RES_DIV; docs/plans/canfd-eye-render.md section 19): the last edge of a data
#: region is left out of the fold, the TIE and the edge statistics when the record shows something after the region, or when its
#: residual from the grid of the other edges is over a bit / ACK_RES_DIV; ack_edges / ack_hits count what it would have added
ACK_RES_DIV = 10
#: fw 0.4.15, the record-start guard (eye_core.h EYE_REC_GUARD; docs/plans/canfd-eye-render.md section 20): the first samples of a record
#: (word 0 of a full-depth record, overwritten by the write that runs on after the record's end) are taken into no edge detection,
#: level measurement, edge profile, fold, TIE or mask test; times stay on the record's own axis
REC_GUARD = 2
#: the validity gate of the signal quality (eye_core.h EYE_QG_*): why the badge says COLLECTING or N/A instead of a grade
QG_OK, QG_FEW, QG_AUTO, QG_COOL, QG_RATE, QG_NODATA, QG_CLIP, QG_NOSIG = 0, 1, 2, 3, 4, 5, 6, 7
QG_NAMES = ("ok", "few_waveforms", "auto_setup_measuring", "re_measure_cooldown", "rate_mismatch", "no_data_phase", "clipped", "no_signal")
#: fw 0.4.19, the no-signal gate (eye_core.h EYE_NS_*; plan section 24): a capture is "without signal" when it holds fewer than 2 edges or its
#: whole excursion (max - min, guard samples left out) is below the swing floor: 900 mV on the differential probe (the receiver's dominant
#: threshold, ISO 11898-2:2016 Table 8; a record that never reaches it holds no dominant bit), 400 mV single-ended [fw]. NS_CLOSE such captures in
#: a row (the count of the "No edges" warning) shut the gate; the first capture with a signal opens it again
NS_SWING_DIFF_MV, NS_SWING_SE_MV, NS_CLOSE = 900, 400, 32
#: fw 0.4.19, CAN_H / CAN_L levels and the common mode (eye_core.h EYE_LN_*), information only. The state of a sample is taken from VDiff:
#: dominant at or above 0.9 V, recessive within -0.5 .. +0.5 V, swapped (CAN_H below CAN_L) at or below -0.9 V (ISO 11898-2:2016 Table 8 thresholds);
#: only samples inside a run of one state, further than a guard from either end of the run (a quarter bit), count
LN_DOM_MV, LN_REC_HI_MV, LN_REC_LO_MV, LN_NEG_MV = 900, 500, -500, -900
LN_MIN_N, LN_BIN_MV, LN_BINS, LN_GUARD_MIN = 256, 20, 256, 2
LN_ST_COLLECT, LN_ST_OK, LN_ST_NA = 0, 1, 2
LN_ST_NAMES = ("collecting", "ok", "n/a")
LN_R_NONE, LN_R_FEW, LN_R_SINGLE = 0, 1, 2
LN_V_REC, LN_V_DOM = 0x01, 0x02
#: the ISO 11898-2:2016 ranges (Table 5 recessive CAN_H and CAN_L 2.0 .. 3.0 V; Table 2 dominant CAN_H 2.75 .. 4.5 V, CAN_L 0.5 .. 2.25 V at
#: RL 50 .. 65 ohm) and the tolerance the absolute accuracy of the instrument asks for [fw]: a mean within LN_TOL_MV of a range counts as inside
LN_ISO_REC, LN_ISO_HDOM, LN_ISO_LDOM, LN_TOL_MV = (2000, 3000), (2750, 4500), (500, 2250), 100
LN_OUT_H_REC, LN_OUT_L_REC, LN_OUT_H_DOM, LN_OUT_L_DOM = 0x01, 0x02, 0x04, 0x08
#: the block of one state on the wire / in the object: per line H, L and the common mode CM = (H + L) / 2: mean, min, max, p5, p95 (mV)
LN_FIELDS = ("mean", "min", "max", "p5", "p95")
#: fw 0.4.19, the event log (eye_core.h EYE_EV_*): why an event was logged, the abrupt level change, the minimum of samples
EV_N, EV_HITS, EV_NOSIG, EV_LEVEL = 16, 0x01, 0x02, 0x04
EV_STEP_MV, EV_REF_N, EV_CAP_N, EV_SCALE_START = 250, 4096, 64, 2000
EV_KIND_NAMES = {EV_HITS: "mask_hits", EV_NOSIG: "no_signal", EV_LEVEL: "level_step"}
EV_V_MARGIN, EV_V_DOM, EV_V_REC, EV_V_CM = 0x01, 0x02, 0x04, 0x08
#: fw 0.4.19, the install-check hints (eye_core.h EYE_HINT_*), most severe first (the order of the codes); at most HINT_MAX are shown
HINT_NONE, HINT_NOSIG, HINT_RATE, HINT_SWAP, HINT_LEVEL, HINT_TERM_HI, HINT_LOAD_LO, HINT_CM, HINT_REFL, HINT_EVENTS = range(10)
HINT_MAX = 4
HINT_NAMES = ("none", "no_signal", "rate_mismatch", "lines_swapped", "line_level", "termination_high", "load_heavy", "common_mode",
              "reflection_step", "events")
HINT_TERM_HI_MV, HINT_LOAD_LO_MV, HINT_LOAD_MIN_MV, HINT_CM_SPREAD_MV, HINT_CM_SHIFT_MV = 2700, 2000, 1500, 200, 250
HINT_REFL_MIN_PM, HINT_REFL_MIN_DM = 100, 30
Q_GATE_WFM, Q_GATE_HOLD, Q_GATE_RATE_N = 10, 5, 3
#: wire units per user unit of a criterion: margin %, width UI, height % of the swing, TIE % of the UI
QCRIT_SCALE = (1, 1000, 10, 10)
QS_OVERLAY, QS_CRITERION, QS_DEFAULTS = 0x01, 0x02, 0x04
#: fw 0.4.14 (protocol 1.39): the ACK edge filter on / off (byte 3 of the request); a change clears the map and the counters
QS_FILTER = 0x08
QS_ALL = QS_OVERLAY | QS_CRITERION | QS_DEFAULTS | QS_FILTER
REFL_W, REFL_BINS, REFL_BIN_PM, REFL_LO_BINS = 80, 64, 25, 12
REFL_AHEAD_PS, REFL_BEHIND_PS, REFL_MIN_N = 150_000, 50_000, 20
REFL_FLAT, REFL_FAST, REFL_RISE, REFL_MAX_STEP, REFL_MIN_W_PS = 40, 100, 150, 900, 15_000
REFL_RT_GOOD, REFL_RT_BAD = 150, 300
#: fw 0.4.16: the step is only detected at a shown bit rate up to 2 Mb/s (no distance above); round trip 10 ns per metre of line
REFL_DIST_MAX_BPS, REFL_NS_PER_M_RT = 2_000_000, 10
AUTO_BINS, AUTO_LO_MV, AUTO_MIN_SEP_MV, AUTO_MIN_SEP_CODES, AUTO_MIN_SAMPLES = 512, -2048, 300, 8, 64
#: the acquisition preset a start from off applies (pc_eye_auto_preset): time/div index 28 (500 ns/div, 200 MS/s),
#: 16382 samples, pretrigger preset_pretrigger(nominal_bps) (fw 0.4.9; 1500 before), Auto trigger mode, filter off, RUN
PRESET_TIMEBASE, PRESET_TOTAL = 28, 16382
PRESET_SAMPLE_HZ, PRESET_PRE_MARGIN, PRESET_PRE_MAX = 200_000_000, 16, 8192
LIMIT_HI_OFF, LIMIT_LO_OFF = 32767, -32768
#: canfd-render: CFG byte 62, the display style (drawing only; under M_PERSIST). Palette in bits 0-1.
#: 0 = Graded heat, log, measured samples only painted with glow (a 3 x 3 splat), guides on; the DEFAULTS are DISP_NOGUIDES (guides off, firmware eye_cfg_defaults).
#: Trace: glow 0, dots SHARP, lines LINES | SHARP (LINES alone: lines with glow).
DISP_PAL, DISP_LINEAR, DISP_SHARP, DISP_CLASSIC, DISP_NOGUIDES, DISP_LINES = 0x03, 0x04, 0x08, 0x10, 0x20, 0x40
DISP_ALL = 0x7F
INTERP_NAMES = ("glow", "dots", "lines")
INTERP_BITS = {"glow": 0, "dots": DISP_SHARP, "lines": DISP_LINES | DISP_SHARP}


def interp_name(d: int) -> str:
    return "lines" if d & DISP_LINES else "dots" if d & DISP_SHARP else "glow"


def fold_lines(d: int) -> bool:
    """EYE_FOLD_LINES: Graded with lines (the only display setting the map depends on)."""
    return (d & (DISP_LINES | DISP_CLASSIC)) == DISP_LINES
PAL_HEAT, PAL_GREEN, PAL_TEAL = 0, 1, 2
PALETTE_NAMES = ("heat", "green", "teal")
RENDER_NAMES = ("graded", "classic")
INTENSITY_NAMES = ("log", "linear")

ST_OFF, ST_RUNNING, ST_PAUSED, ST_DONE = 0, 1, 2, 3
V_NONE, V_PASS, V_FAIL = 0, 1, 2
W_FEW_SPU, W_CLIPPED, W_NO_EDGES, W_RATE, W_CH_OFF, W_OVERFLOW = 0x01, 0x02, 0x04, 0x08, 0x10, 0x20
C_NEITHER, C_N_ONLY, C_D_ONLY, C_BOTH = 0, 1, 2, 3
PM_NONE = 0xFFFF
HEIGHT_NONE = -32768

CFG_LEN = 64
RESULT_LEN = 96

PHASE_NAMES = ("nominal", "data")
PROBE_NAMES = ("diff", "ch1", "ch2")
CLOCK_NAMES = ("recovered", "fixed")
SYNC_NAMES = ("both", "rising", "falling")
MASK_NAMES = ("off", "rect", "hexagon")
PERSIST_NAMES = ("infinite", "1s", "5s", "20s")
CRITERION_NAMES = ("hits", "waveforms")
STATE_NAMES = ("off", "running", "paused", "done")
VERDICT_NAMES = ("none", "pass", "fail")
WARN_NAMES = {W_FEW_SPU: "few_samples_per_ui", W_CLIPPED: "clipped", W_NO_EDGES: "no_edges",
              W_RATE: "rate_mismatch_fixed_clock_used", W_CH_OFF: "channel_off", W_OVERFLOW: "edge_overflow"}

#: CFG mask bits (design section 7.1)
M_RATES, M_PHASE, M_PROBE, M_CLOCK, M_LEVELS, M_RANGE = 1 << 0, 1 << 1, 1 << 2, 1 << 3, 1 << 4, 1 << 5
M_SAMPLE_POINT, M_MASK, M_LIMITS, M_PERSIST, M_CRITERION, M_SP_TOL, M_DEFAULTS = (1 << 6, 1 << 7, 1 << 8, 1 << 9,
                                                                                    1 << 10, 1 << 11, 1 << 12)
M_ALL = 0x00001FFF
#: mask bits that clear the map (and the counters), and those that clear the counters only
M_CLEARS_MAP = M_RATES | M_PHASE | M_PROBE | M_CLOCK | M_LEVELS | M_RANGE | M_DEFAULTS
M_CLEARS_COUNTS = M_CLEARS_MAP | M_SAMPLE_POINT | M_MASK | M_LIMITS | M_CRITERION
E_MAP_CLEARED, E_COUNTS_CLEARED = 0x01, 0x02
#: EYE_CTRL actions
A_STATUS, A_START, A_PAUSE, A_RESET, A_EXIT = 0, 1, 2, 3, 4
ACTION_NAMES = ("status", "start", "pause", "reset", "exit")
#: probe factors x 2 (GET_CHANNEL probe index 0..6: 0.5x, 1x, 10x, 20x, 50x, 100x, 1000x)
PROBE_X2 = (1, 2, 20, 40, 100, 200, 2000)


def div_round(a: int, b: int) -> int:
    """eye_div_round: a / b rounded half away from zero (b > 0)."""
    return (a + b // 2) // b if a >= 0 else -((-a + b // 2) // b)


def floor_div(a: int, b: int) -> int:
    return a // b


def preset_pretrigger(nominal_bps: int) -> int:
    """eye_preset_pretrigger: 8 nominal bits of idle bus in front of the trigger edge at 200 MS/s plus 16 samples, even, at
    most half the record (8192)."""
    if nominal_bps < 10000:
        nominal_bps = 500_000
    ui = (PRESET_SAMPLE_HZ + nominal_bps // 2) // nominal_bps
    return min((IDLE_BITS * ui + PRESET_PRE_MARGIN + 1) & ~1, PRESET_PRE_MAX)


def bit_q16(bps: int, sample_ps: int) -> int:
    den = bps * sample_ps
    if not den:
        return 0
    return min((10 ** 12 << 16) // den, 0x7FFFFFFF)


def code_mv_lut(uv_q8: int, zero_q8: int, probe_index: int = 1) -> np.ndarray:
    """Code -> mV at the probe tip, as the firmware's table (GET_CHANNEL uV/LSB x 256 and 0 V code x 256)."""
    px2 = PROBE_X2[probe_index] if 0 <= probe_index < len(PROBE_X2) else 2
    out = np.empty(256, dtype=np.int16)
    for c in range(256):
        v = div_round((c * 256 - zero_q8) * uv_q8 * px2, 65536 * 1000 * 2)
        out[c] = max(-32768, min(32767, v))
    return out


# --- configuration -------------------------------------------------------------------------------------------------------

_CFG_STRUCT = struct.Struct("<IIIIBBBBhHhhhhHHBBHHhHhhhBBHIHBB")
assert _CFG_STRUCT.size == CFG_LEN


@dataclass
class EyeConfig:
    """The CFG body (64 bytes). ``mask`` / ``effects`` are the wire's bytes 0..7."""

    mask: int = 0
    effects: int = 0
    nominal_bps: int = 500_000
    data_bps: int = 2_000_000
    phase: int = PHASE_NOMINAL
    probe: int = PROBE_DIFF
    clock: int = CLOCK_RECOVERED
    sync_edge: int = SYNC_BOTH
    threshold_mv: int = 700
    hysteresis_mv: int = 100
    band_lo_mv: int = 500
    band_hi_mv: int = 900
    v_min_mv: int = -1000
    v_max_mv: int = 3000
    sp_nominal_pm: int = 800
    sp_data_pm: int = 750
    mask_shape: int = MASK_HEX
    persist: int = 0
    mask_hw_pm: int = 150
    mask_corner_pm: int = 50
    mask_vc_mv: int = 700
    mask_hh_mv: int = ISO_HH_MV
    mask_margin_pct: int = 0
    limit_hi_mv: int = LIMIT_HI_OFF
    limit_lo_mv: int = LIMIT_LO_OFF
    criterion: int = CRIT_HITS
    flags: int = 0
    fail_limit: int = 0
    test_waveforms: int = 0
    sp_tol_ppm: int = 1000
    display: int = 0   # canfd-render: CFG byte 62 (DISP_*); a firmware before canfd-render ignores it and reads 0
    auto_status: int = 0   # canfd-render: CFG byte 63 (AUTO_*), read only: the scope ignores it in a request
    rate_hand: int = 0     # canfd-render P3, not on the wire: data_bps was changed by hand (M_RATES) since the defaults

    @classmethod
    def defaults(cls, probe: int = PROBE_DIFF) -> EyeConfig:
        """eye_cfg_defaults: [U] defaults (source unverified); single-ended from the differential values around a 2.5 V
        common mode."""
        c = cls(probe=probe if 0 <= probe <= 2 else PROBE_DIFF)
        if c.probe != PROBE_DIFF:
            sgn = 1 if c.probe == PROBE_CH1 else -1
            c.threshold_mv = 2500 + sgn * 350
            c.hysteresis_mv = 50
            c.band_lo_mv = 2500 + (250 if sgn > 0 else -450)
            c.band_hi_mv = 2500 + (450 if sgn > 0 else -250)
            c.v_min_mv = 1500 if sgn > 0 else 500
            c.v_max_mv = 4500 if sgn > 0 else 3500
        c.mask_defaults(False)   # fw 0.4.16: ISO Fixed
        c.display = DISP_NOGUIDES   # guides off by default (owner decision, with the firmware's eye_cfg_defaults)
        return c

    def mask_defaults(self, rel: bool) -> None:
        """eye_cfg_mask_defaults: the mask centre / half height of a mask mode for this probe and threshold. ISO Fixed: 700 / 200 mV
        differential, 2850 / 100 (CH1), 2150 / 100 (CH2); Auto-Track (rel): the pre-0.4.16 defaults (700 / 300, the threshold / 150)."""
        if self.probe == PROBE_DIFF:
            self.mask_vc_mv, self.mask_hh_mv = (700, 300) if rel else (ISO_VC_MV, ISO_HH_MV)
        else:
            sgn = 1 if self.probe == PROBE_CH1 else -1
            self.mask_vc_mv = self.threshold_mv if rel else 2500 + sgn * (ISO_VC_MV // 2)
            self.mask_hh_mv = 150 if rel else ISO_HH_MV // 2

    def sp_pm(self) -> int:
        return self.sp_data_pm if self.phase == PHASE_DATA else self.sp_nominal_pm

    def check(self) -> int | None:
        """eye_cfg_check: None when valid, else the CFG body offset of the first bad field."""
        if not 10_000 <= self.nominal_bps <= 2_000_000:
            return 8
        if self.data_bps and not self.nominal_bps <= self.data_bps <= 10_000_000:
            return 12
        if self.phase > PHASE_DATA or (self.phase == PHASE_DATA and self.data_bps <= self.nominal_bps):
            return 16
        if self.probe > PROBE_CH2:
            return 17
        if self.clock > CLOCK_FIXED:
            return 18
        if self.sync_edge > SYNC_FALLING:
            return 19
        if self.hysteresis_mv > 2000:
            return 22
        if self.band_hi_mv <= self.band_lo_mv:
            return 26
        if self.v_max_mv - self.v_min_mv < 200:
            return 30
        if not 100 <= self.sp_nominal_pm <= 950:
            return 32
        if not 100 <= self.sp_data_pm <= 950:
            return 34
        if self.mask_shape > MASK_HEX:
            return 36
        if self.persist > 3:
            return 37
        if not 10 <= self.mask_hw_pm <= 450:
            return 38
        if self.mask_corner_pm > self.mask_hw_pm:
            return 40
        if not 10 <= self.mask_hh_mv <= 5000:
            return 44
        if not -50 <= self.mask_margin_pct <= 100:
            return 46
        w = (self.mask_hw_pm * (100 + self.mask_margin_pct)) // 100  # both non-negative here (margin >= -50)
        if self.mask_shape != MASK_OFF and (self.sp_pm() - w < 0 or self.sp_pm() + w > 1000):
            return 38
        if self.limit_hi_mv <= self.limit_lo_mv:
            return 48
        if self.criterion > CRIT_WAVEFORMS:
            return 52
        if self.flags & ~FLAGS_ALL:
            return 53
        if self.sp_tol_ppm > 50_000:
            return 60
        if self.display & ~DISP_ALL or (self.display & DISP_PAL) >= len(PALETTE_NAMES):
            return 62
        return None

    def pack(self) -> bytes:
        return _CFG_STRUCT.pack(self.mask, self.effects, self.nominal_bps, self.data_bps, self.phase, self.probe,
                                self.clock, self.sync_edge, self.threshold_mv, self.hysteresis_mv, self.band_lo_mv,
                                self.band_hi_mv, self.v_min_mv, self.v_max_mv, self.sp_nominal_pm, self.sp_data_pm,
                                self.mask_shape, self.persist, self.mask_hw_pm, self.mask_corner_pm, self.mask_vc_mv,
                                self.mask_hh_mv, self.mask_margin_pct, self.limit_hi_mv, self.limit_lo_mv,
                                self.criterion, self.flags, self.fail_limit, self.test_waveforms, self.sp_tol_ppm,
                                self.display, self.auto_status)

    @classmethod
    def unpack(cls, data: bytes) -> EyeConfig:
        data = bytes(data) + b"\0" * max(0, CFG_LEN - len(data))
        v = list(_CFG_STRUCT.unpack_from(data))
        names = [f.name for f in dataclasses.fields(cls)]
        return cls(**dict(zip(names, v[:len(names)])))

    def describe(self) -> dict[str, Any]:
        def pick(names: tuple, i: int) -> Any:
            return names[i] if 0 <= i < len(names) else i

        return {
            "nominal_bps": self.nominal_bps, "data_bps": self.data_bps, "phase": pick(PHASE_NAMES, self.phase),
            "probe": pick(PROBE_NAMES, self.probe), "clock": pick(CLOCK_NAMES, self.clock),
            "sync_edge": pick(SYNC_NAMES, self.sync_edge), "threshold_mv": self.threshold_mv,
            "hysteresis_mv": self.hysteresis_mv, "band_mv": [self.band_lo_mv, self.band_hi_mv],
            "range_mv": [self.v_min_mv, self.v_max_mv],
            "sample_point_pct": {"nominal": self.sp_nominal_pm / 10, "data": self.sp_data_pm / 10},
            "mask": {"mode": "auto_track" if self.flags & FLAG_MASK_REL else "iso_fixed",
                     "shape": pick(MASK_NAMES, self.mask_shape), "half_width_ui": self.mask_hw_pm / 1000,
                     "corner_ui": self.mask_corner_pm / 1000, "centre_mv": self.mask_vc_mv,
                     "half_height_mv": self.mask_hh_mv, "margin_pct": self.mask_margin_pct,
                     "by_hand": bool(self.flags & FLAG_MASK_HAND),
                     "kind": ("Auto-Track REFERENCE mask: centred on the measured threshold, 15 % of the swing, moved by Auto setup "
                              "(not an absolute criterion)" if self.flags & FLAG_MASK_REL else
                              "ISO Fixed keep-out mask: absolute 0.5 .. 0.9 V receive-threshold window, centred on the sample point "
                              "(instrument-vendor practice, not a standard template)")},
            "limits_mv": {"upper": None if self.limit_hi_mv == LIMIT_HI_OFF else self.limit_hi_mv,
                          "lower": None if self.limit_lo_mv == LIMIT_LO_OFF else self.limit_lo_mv},
            "persistence": pick(PERSIST_NAMES, self.persist), "criterion": pick(CRITERION_NAMES, self.criterion),
            "fail_limit": self.fail_limit, "stop_on_fail": bool(self.flags & FLAG_STOP_ON_FAIL),
            "test_waveforms": self.test_waveforms or "continuous", "sp_tolerance_ppm": self.sp_tol_ppm,
            "display": display_describe(self.display),
            "auto_setup": "off" if self.flags & FLAG_AUTO_OFF else "on",
            "auto_status": auto_status_describe(self.auto_status),
        }


#: EYE_SET_CFG: the fields each mask bit carries (eye_cfg_merge); flags is split: bit 0 under M_CRITERION, bit 1 under
#: M_PERSIST (merge_cfg)
MASK_FIELDS: dict[int, tuple[str, ...]] = {
    M_RATES: ("nominal_bps", "data_bps"), M_PHASE: ("phase",), M_PROBE: ("probe",), M_CLOCK: ("clock", "sync_edge"),
    M_LEVELS: ("threshold_mv", "hysteresis_mv", "band_lo_mv", "band_hi_mv"), M_RANGE: ("v_min_mv", "v_max_mv"),
    M_SAMPLE_POINT: ("sp_nominal_pm", "sp_data_pm"),
    M_MASK: ("mask_shape", "mask_hw_pm", "mask_corner_pm", "mask_vc_mv", "mask_hh_mv", "mask_margin_pct"),
    M_LIMITS: ("limit_hi_mv", "limit_lo_mv"), M_PERSIST: ("persist", "display"),
    M_CRITERION: ("criterion", "fail_limit", "test_waveforms"), M_SP_TOL: ("sp_tol_ppm",),
}


#: EYE_SET_CFG E_BAD_ARG details: 0 / 4 the header, else the CFG body offset of the first bad field (eye_cfg_check)
CFG_ERRORS: dict[int, str] = {
    0: "an unknown mask bit (0x1FFF are accepted)", 4: "effects must be 0 in a request",
    8: "nominal_bps must be 10,000 .. 2,000,000", 12: "data_bps must be 0 or nominal_bps .. 10,000,000",
    16: "phase 'data' needs a data bit rate above the nominal one", 17: "probe must be diff, ch1 or ch2",
    18: "clock must be recovered or fixed", 19: "sync_edge must be both, rising or falling",
    22: "hysteresis must be 0 .. 2000 mV", 26: "the band's upper edge must be above its lower edge",
    30: "the vertical range must span at least 200 mV", 32: "the nominal sample point must be 10 .. 95 %",
    34: "the data sample point must be 10 .. 95 %", 36: "mask shape must be off, rect or hexagon",
    37: "persistence must be infinite, 1s, 5s or 20s",
    38: "mask half width must be 1 .. 45 % of the UI and, with the margin, stay inside the UI around the sample point",
    40: "the hexagon's corner must not exceed the half width", 44: "mask half height must be 10 .. 5000 mV",
    46: "mask margin must be -50 .. 100 %", 48: "the upper limit must be above the lower limit",
    52: "criterion must be hits or waveforms", 53: "flags: only stop_on_fail (bit 0), auto_setup off (bit 1) and the mask mode (bit 5)",
    60: "the sample-point tolerance must be 0 .. 50,000 ppm",
    62: "display: palette heat / green / teal, intensity log / linear, render graded / classic",
}


def display_describe(d: int) -> dict[str, Any]:
    """The display byte (CFG 62) for people: render mode, palette, intensity scale, trace, glow, guides."""
    p = d & DISP_PAL
    return {"render": "classic" if d & DISP_CLASSIC else "graded",
            "palette": PALETTE_NAMES[p] if p < len(PALETTE_NAMES) else p,
            "intensity": "linear" if d & DISP_LINEAR else "log", "interp": interp_name(d),
            "glow": not d & DISP_SHARP, "guides": not d & DISP_NOGUIDES}


def auto_status_describe(st: int, rate: bool = True) -> dict[str, Any]:
    """CFG byte 63 for people: the bits set and the eye screen's line (ui_eye_auto_text). ``rate`` False: the scope's
    firmware predates the data-rate estimate (before 0.4.6): LEVELS then means the levels only."""
    return {"bits": [k for b, k in AUTO_STATUS_NAMES if st & b], "text": auto_status_text(st, rate=rate)}


def auto_rate_state(st: int) -> str:
    """The data-rate estimate (firmware 0.4.6 and later) from CFG byte 63: measuring / ok (the configured rate is the
    bus's: read from it and replaced, or confirmed) / set_by_hand (the estimate was ended by a hand-set rate) / failed /
    n/a (levels not set)."""
    if not st & AUTO_LEVELS:
        return "n/a"
    if st & AUTO_MEASURING:
        return "measuring"
    return "failed" if st & AUTO_RATE_FAIL else ("set_by_hand" if st & AUTO_CANCELLED else "ok")


def auto_status_text(st: int, cfg: EyeConfig | None = None, rate: bool = True) -> str:
    """ui_eye_auto_text without the volts (the levels are in the configuration); '' when there is nothing to say."""
    if st & AUTO_LEVELS:
        t = "levels set from the bus" + (cfg and f" (Th {cfg.threshold_mv} mV, hyst {cfg.hysteresis_mv} mV)" or "")
        t += ", trigger level set" if st & AUTO_TRIGGER else ""
        if rate:
            state = auto_rate_state(st)
            bps = f" ({cfg.data_bps / 1e6:g} Mb/s)" if cfg else ""
            t += {"measuring": ", measuring the data rate", "set_by_hand": ", data rate set by hand",
                  "failed": "; data rate not read from the bus (no data phase seen, no standard rate within 5 %, or it "
                            "differs from the one set by hand): data_bps kept" + bps,
                  "ok": ", data rate matches the bus" + bps}[state]
        return t + ("; the mask does not fit the levels" if st & AUTO_MASK_WARN else "")
    if st & AUTO_NO_SIGNAL:
        return "no signal yet: two bus levels not found" if st & AUTO_MEASURING else "no signal found; levels left as set"
    if st & AUTO_MEASURING:
        return "200 MS/s, 16k record, Auto trigger; measuring bus levels"
    if st & AUTO_CANCELLED:
        return "levels set by hand"
    if st & AUTO_PRESET:
        return "200 MS/s, 16k record, Auto trigger"
    return ""


def cfg_error_text(detail: int) -> str:
    return CFG_ERRORS.get(int(detail), f"bad field at offset {detail}")


# --- rate presets (eye_core.h eye_preset_*) -----------------------------------------------------------------------------
# The settings that depend on the bit rates, one set per rate pair. A rate change moves every one that still equals the
# preset of the OLD rates to the preset of the NEW rates; one that differs was set by hand and stays ("by hand" = differs
# from the preset of the rates in force, no flag). Defaults keep the rates and set all five to their preset. [U] values:
# engineering starting points, not from ISO 11898 / CiA 601 (docs/plans/canfd-eye-render.md section 11).
PRESET_FIELDS = ("sp_nominal_pm", "sp_data_pm", "sp_tol_ppm", "mask_hw_pm", "mask_corner_pm")
PRESET_NAMES = {
    "sp_nominal_pm": "sample_point_nominal_pm", "sp_data_pm": "sample_point_data_pm", "sp_tol_ppm": "sp_tolerance_ppm",
    "mask_hw_pm": "mask_half_width_pm", "mask_corner_pm": "mask_corner_pm",
}
# (sp_data, tol, hw, corner) per data-rate class: up to 1.5 Mb/s, 3, 4.5, 6.5, above (the nominal rate without a data phase)
PRESET_ROWS = (
    (800, 1000, 150, 50),   # <= 1.5 Mb/s
    (750, 1000, 150, 50),   # 2 Mb/s (the former fixed defaults)
    (700, 1500, 130, 45),   # 4 Mb/s
    (700, 2000, 120, 40),   # 5 Mb/s
    (650, 3000, 100, 30),   # 8 Mb/s and above
)


def preset_for(nominal_bps: int, data_bps: int) -> dict[str, int]:
    """eye_preset_for: the five rate-dependent settings for a rate pair."""
    r = data_bps or nominal_bps
    row = 0 if r <= 1_500_000 else 1 if r <= 3_000_000 else 2 if r <= 4_500_000 else 3 if r <= 6_500_000 else 4
    sp_d, tol, hw, corner = PRESET_ROWS[row]
    return {"sp_nominal_pm": 800, "sp_data_pm": sp_d if data_bps else PRESET_ROWS[1][0], "sp_tol_ppm": tol,
            "mask_hw_pm": hw, "mask_corner_pm": corner}


def preset_apply(c: EyeConfig) -> None:
    """eye_preset_apply: all five to the preset of c's rates."""
    for k, v in preset_for(c.nominal_bps, c.data_bps).items():
        setattr(c, k, v)


def preset_follow(c: EyeConfig, old_nominal: int, old_data: int) -> None:
    """eye_preset_follow: c's rates are new; what still equals the old rates' preset moves to the new one."""
    old = preset_for(old_nominal, old_data)
    new = preset_for(c.nominal_bps, c.data_bps)
    for k in PRESET_FIELDS:
        if getattr(c, k) == old[k]:
            setattr(c, k, new[k])


def _auto_phase(c: EyeConfig) -> bool:
    """auto_phase (fw 0.4.7): the data rate is confirmed on the bus, so the data phase has traffic: show it unless the
    phase was chosen by hand. True when the phase changed (the map and counters start again)."""
    if c.phase == PHASE_NOMINAL and not c.flags & FLAG_PHASE_HAND and c.data_bps and c.data_bps > c.nominal_bps:
        c.phase = PHASE_DATA
        return True
    return False


def preset_hand(c: EyeConfig) -> list[str]:
    """eye_preset_hand as field names: the settings that differ from the preset of the rates in force (set by hand)."""
    p = preset_for(c.nominal_bps, c.data_bps)
    return [k for k in PRESET_FIELDS if getattr(c, k) != p[k]]


PRESET_RESTORE_NAMES = tuple(PRESET_NAMES.values())


def preset_describe(c: EyeConfig, before: EyeConfig | None = None) -> dict[str, Any]:
    """What the rate presets mean for a configuration: the rates, the five values, those set by hand (differing from the
    preset) with the preset's value, and with `before` the values this change moved ("applied": name -> [before, after])."""
    p = preset_for(c.nominal_bps, c.data_bps)
    out: dict[str, Any] = {
        "for_rates": {"nominal_bps": c.nominal_bps, "data_bps": c.data_bps},
        "values": {PRESET_NAMES[k]: getattr(c, k) for k in PRESET_FIELDS},
        "by_hand": {PRESET_NAMES[k]: {"value": getattr(c, k), "preset": p[k]} for k in preset_hand(c)},
    }
    if before is not None:
        out["applied"] = {PRESET_NAMES[k]: [getattr(before, k), getattr(c, k)] for k in PRESET_FIELDS
                          if getattr(before, k) != getattr(c, k)}
    return out


def merge_cfg(cur: EyeConfig, req: EyeConfig) -> tuple[EyeConfig | None, int, int | None]:
    """eye_cfg_merge: (merged config, effects E_*, None) or (None, 0, E_BAD_ARG detail). DEFAULTS applies first (the
    request's probe when PROBE is masked), then the other masked fields; the merged result is checked."""
    mask = req.mask
    if mask & ~M_ALL:
        return None, 0, 0
    if req.effects:
        return None, 0, 4
    if mask & (M_CRITERION | M_PERSIST) and req.flags & ~FLAGS_ALL:
        return None, 0, 53
    n = dataclasses.replace(cur, mask=0, effects=0)
    if mask & M_DEFAULTS:
        n = EyeConfig.defaults(req.probe if mask & M_PROBE else cur.probe)
        n.nominal_bps, n.data_bps = cur.nominal_bps, cur.data_bps   # canfd-render: the rates in force stay,
        preset_apply(n)                                             # and what depends on them goes to their preset
        n.auto_status = cur.auto_status   # the status is the engine's, not a setting
    rate_hand = False
    mode_sw = False
    for bit, names in MASK_FIELDS.items():
        if bit == M_MASK and mask & M_PERSIST and (req.flags ^ n.flags) & FLAG_MASK_REL:
            # fw 0.4.16: the mask mode. A change puts the mask centre / half height at the new mode's values and ends "by hand"; a MASK
            # in the same request that still carries the old values (a client that sends the mask it read) is ignored for them
            mode_sw = True
            n.flags = (n.flags & ~FLAG_MASK_REL) | (req.flags & FLAG_MASK_REL)
            n.flags &= ~FLAG_MASK_HAND
            n.mask_defaults(bool(n.flags & FLAG_MASK_REL))
        if mask & bit:
            if bit == M_PHASE and req.phase != n.phase and not mask & M_RATES:
                n.flags |= FLAG_PHASE_HAND   # fw 0.4.7: a phase chosen on its own (with a rate change it is a consequence)
            keep = (bit == M_MASK and mode_sw and req.mask_vc_mv == cur.mask_vc_mv and req.mask_hh_mv == cur.mask_hh_mv)
            if bit == M_MASK and not keep and (req.mask_vc_mv != n.mask_vc_mv or req.mask_hh_mv != n.mask_hh_mv):
                d = EyeConfig.defaults(n.probe)   # fw 0.4.7: moved off the mode's defaults = by hand; back = the mode's again
                d.mask_defaults(bool(n.flags & FLAG_MASK_REL))
                if req.mask_vc_mv == d.mask_vc_mv and req.mask_hh_mv == d.mask_hh_mv:
                    n.flags &= ~FLAG_MASK_HAND
                else:
                    n.flags |= FLAG_MASK_HAND
            if bit == M_RANGE and (req.v_min_mv != n.v_min_mv or req.v_max_mv != n.v_max_mv):
                d = EyeConfig.defaults(n.probe)   # fw 0.4.11: as the mask: off the probe's defaults = by hand, back = Auto's
                if req.v_min_mv == d.v_min_mv and req.v_max_mv == d.v_max_mv:
                    n.flags &= ~FLAG_RANGE_HAND
                else:
                    n.flags |= FLAG_RANGE_HAND
            if bit == M_RATES:
                # canfd-render P3: a data rate that differs from the one in force is set by hand (Auto setup then only
                # checks it); the same value sent again (a nominal-rate change carries both) is not
                rate_hand = req.data_bps != n.data_bps
                if rate_hand:
                    n.rate_hand = 1
                old_nom, old_data = n.nominal_bps, n.data_bps
            for k in names:
                if keep and k in ("mask_vc_mv", "mask_hh_mv"):
                    continue
                setattr(n, k, getattr(req, k))
            if bit == M_RATES:
                preset_follow(n, old_nom, old_data)   # the settings still at the old rates' preset move to the new one
    if mask & M_PERSIST:
        n.flags = (n.flags & ~FLAG_AUTO_OFF) | (req.flags & FLAG_AUTO_OFF)
    if mask & M_CRITERION:
        n.flags = (n.flags & ~FLAG_STOP_ON_FAIL) | (req.flags & FLAG_STOP_ON_FAIL)
    # canfd-render P3: a rate set by hand while the rate is measured (MEASURING with LEVELS) ends that; a failure to read
    # it is moot
    if rate_hand:
        if n.auto_status & (AUTO_MEASURING | AUTO_LEVELS) == AUTO_MEASURING | AUTO_LEVELS:
            n.auto_status = (n.auto_status | AUTO_CANCELLED) & ~AUTO_MEASURING
        n.auto_status &= ~AUTO_RATE_FAIL
    if mask & M_DEFAULTS:
        n.auto_status &= ~AUTO_RATE_FAIL
    # canfd-render auto setup: levels, range, probe or defaults by hand end measuring
    if mask & (M_LEVELS | M_RANGE | M_PROBE | M_DEFAULTS):
        if n.auto_status & AUTO_MEASURING:
            n.auto_status |= AUTO_CANCELLED
        n.auto_status &= ~(AUTO_MEASURING | AUTO_NO_SIGNAL | AUTO_LEVELS | AUTO_MASK_WARN)
    bad = n.check()
    if bad is not None:
        return None, 0, bad
    eff = (E_MAP_CLEARED if mask & M_CLEARS_MAP else 0) | (E_COUNTS_CLEARED if mask & M_CLEARS_COUNTS else 0)
    if fold_lines(n.display) != fold_lines(cur.display):
        eff |= E_MAP_CLEARED   # canfd-render: dots and lines do not mix in one map
    if mode_sw:
        eff |= E_MAP_CLEARED | E_COUNTS_CLEARED   # fw 0.4.16: another mask: the old verdict and margin are not its
    return n, eff, None


# --- auto setup: the bus levels (eye_two_levels / eye_auto_levels) ------------------------------------------------------

def two_levels(h, nb: int, min_sep: int) -> tuple[int, int] | None:
    """eye_two_levels: the two levels of histogram h[nb] in Q4 bins (bin i's centre 16 i + 8), lo < hi; None when
    there are no such two levels (too few samples, one level, the second too small, no valley between)."""
    nb = min(nb, AUTO_BINS)
    h = np.asarray(h, np.int64)[:nb]
    total = int(h.sum())
    if total < AUTO_MIN_SAMPLES:
        return None
    sm = np.convolve(h, np.ones(5, np.int64), "same")       # window sums over i-2 .. i+2
    p1 = int(np.argmax(sm))                                  # the first maximum
    d = np.abs(np.arange(nb) - p1)
    score = np.where(d >= min_sep, sm * d * d, 0)
    if score.max() <= 0:
        return None
    p2 = int(np.argmax(score))
    if int(sm[p2]) * 32 < total:
        return None
    a, b = min(p1, p2), max(p1, p2)
    vmin = int(sm[a + 1:b].min()) if b > a + 1 else 0xFFFFFFFF
    if vmin * 2 > int(sm[p2]):
        return None
    c = []
    for p in (p1, p2):
        j = np.arange(max(p - 4, 0), min(p + 5, nb))
        c.append(div_round(int((h[j] * (16 * j + 8)).sum()), int(h[j].sum())))
    return min(c), max(c)


def auto_levels(cur: EyeConfig, lo_mv: int, hi_mv: int) -> tuple[int, EyeConfig | None]:
    """eye_auto_levels: (status bits AUTO_LEVELS | maybe AUTO_MASK_WARN, the configuration) or (0, None). Threshold
    midway, hysteresis and the band's half width a tenth of the swing (hysteresis 20 .. 2000 mV), range half a swing
    (at least 300 mV) beyond each level in 100 mV steps unless FLAG_RANGE_HAND; the mask is kept (MASK_WARN when it, with its margin, comes within a tenth of
    the swing of either level)."""
    a = hi_mv - lo_mv
    d = div_round(a, 10)
    thr = div_round(lo_mv + hi_mv, 2)
    if a <= 0 or not -32768 <= thr <= 32767:
        return 0, None
    # fw 0.4.11: half a swing beyond each level, at least AUTO_RANGE_MIN_MARGIN_MV, unless the range was set by hand
    vmin = floor_div(lo_mv - max(floor_div(a, 2), AUTO_RANGE_MIN_MARGIN_MV), 100) * 100
    vmax = -floor_div(-(hi_mv + max(floor_div(a + 1, 2), AUTO_RANGE_MIN_MARGIN_MV)), 100) * 100
    n = dataclasses.replace(cur, threshold_mv=thr, hysteresis_mv=min(max(d, 20), 2000),
                            band_lo_mv=max(thr - d, -32768), band_hi_mv=min(thr + d, 32767))
    if not cur.flags & FLAG_RANGE_HAND:
        n.v_min_mv, n.v_max_mv = max(vmin, -32700), min(vmax, 32700)
    if cur.flags & FLAG_MASK_REL and not cur.flags & FLAG_MASK_HAND:
        # fw 0.4.7 / 0.4.16: in Auto-Track a mask nobody set by hand follows the levels: centred on the threshold, half height
        # 15 % of the swing. ISO Fixed (the default) never moves it
        _auto_mask(n, lo_mv, hi_mv)
    if n.check() is not None:
        return 0, None
    st = AUTO_LEVELS
    if _mask_misfit(n, lo_mv, hi_mv):
        st |= AUTO_MASK_WARN
    return st, n


def _auto_mask(n: EyeConfig, lo_mv: int, hi_mv: int) -> None:
    """auto_mask: the Auto-Track mask for levels lo .. hi (mV): centre on the threshold, half height 15 % of the swing."""
    n.mask_vc_mv = div_round(lo_mv + hi_mv, 2)
    n.mask_hh_mv = min(max(div_round((hi_mv - lo_mv) * AUTO_MASK_HH_PCT, 100), 10), 5000)


def _mask_misfit(n: EyeConfig, lo_mv: int, hi_mv: int) -> bool:
    """mask_misfit: the mask (with its margin, as mask_geo) must stay a tenth of the swing clear of both levels."""
    d = div_round(hi_mv - lo_mv, 10)
    if n.mask_shape == MASK_OFF:
        return False
    h = div_round(n.mask_hh_mv * (100 + n.mask_margin_pct), 100)
    return n.mask_vc_mv - h < lo_mv + d or n.mask_vc_mv + h > hi_mv - d


# --- result -------------------------------------------------------------------------------------------------------------

_RES_STRUCT = struct.Struct("<BBBBIIIIIIIQIIIIiIIhHHHHHHHHHII")
assert _RES_STRUCT.size == RESULT_LEN


@dataclass
class EyeResult:
    state: int = 0
    verdict: int = 0
    phase: int = 0
    warn: int = 0
    captures: int = 0
    wfm_tested: int = 0
    wfm_failed: int = 0
    uis_tested: int = 0
    uis_failed: int = 0
    mask_hits: int = 0
    limit_hits: int = 0
    samples: int = 0
    edges_used: int = 0
    runs: int = 0
    sample_ps: int = 0
    ui_ps: int = 0
    rate_ppm: int = 0
    tie_rms_ps: int = 0
    tie_pp_ps: int = 0
    eye_height_mv: int = HEIGHT_NONE
    eye_width_pm: int = 0
    sp_lo_pm: int = PM_NONE
    sp_hi_pm: int = PM_NONE
    sp_rec_pm: int = PM_NONE
    sp_cfg_pm: int = 0
    centre_pm: int = PM_NONE
    spu_x10: int = 0
    map_w: int = MAP_W
    map_h: int = MAP_H
    map_max: int = 0
    seq: int = 0

    def pack(self) -> bytes:
        return _RES_STRUCT.pack(*[getattr(self, f.name) for f in dataclasses.fields(self)])

    @classmethod
    def unpack(cls, data: bytes) -> EyeResult:
        data = bytes(data) + b"\0" * max(0, RESULT_LEN - len(data))
        return cls(*_RES_STRUCT.unpack_from(data))

    def describe(self) -> dict[str, Any]:
        def pm(v: int) -> float | None:
            return None if v == PM_NONE else v / 10

        def pick(names: tuple, i: int) -> Any:
            return names[i] if 0 <= i < len(names) else i

        out: dict[str, Any] = {
            "state": pick(STATE_NAMES, self.state), "verdict": pick(VERDICT_NAMES, self.verdict).upper(),
            "phase": pick(PHASE_NAMES, self.phase),
            "warnings": [n for b, n in WARN_NAMES.items() if self.warn & b],
            "captures": self.captures, "waveforms": {"tested": self.wfm_tested, "failed": self.wfm_failed},
            "bits": {"tested": self.uis_tested, "failed": self.uis_failed},
            "mask_hits": self.mask_hits, "limit_hits": self.limit_hits, "samples_folded": self.samples,
            "edges_used": self.edges_used, "runs": self.runs,
            "sample_period_ns": self.sample_ps / 1000, "ui_ns": self.ui_ps / 1000,
            "samples_per_ui": self.spu_x10 / 10,
            "bit_rate_deviation_ppm": self.rate_ppm,
            "tie_ns": {"rms": self.tie_rms_ps / 1000, "pk_pk": self.tie_pp_ps / 1000},
            "eye_height_mv": None if self.eye_height_mv == HEIGHT_NONE else self.eye_height_mv,
            "eye_width_ui": self.eye_width_pm / 1000,
            "eye_centre_pct": pm(self.centre_pm),
            "sample_point": {"usable_pct": None if self.sp_lo_pm == PM_NONE else [self.sp_lo_pm / 10, self.sp_hi_pm / 10],
                             "recommended_pct": pm(self.sp_rec_pm), "configured_pct": self.sp_cfg_pm / 10},
            "map": {"width": self.map_w, "height": self.map_h, "max": self.map_max}, "seq": self.seq,
        }
        return out


# --- signal quality (fw 0.4.13) -------------------------------------------------------------------------------------------

def qgrade(v: int, good: int, warn: int, hyst: int, prev: int) -> int:
    """eye_qgrade: one metric, higher is better (TIE is passed negated): GOOD at or above ``good``, WARN at or above ``warn``,
    else BAD; against the last grade ``prev`` a better one needs the value ``hyst`` beyond the limit it crosses."""
    raw = Q_GOOD if v >= good else Q_WARN if v >= warn else Q_BAD
    if prev == Q_NONE or raw >= prev:
        return raw
    strict = Q_GOOD if v >= good + hyst else Q_WARN if v >= warn + hyst else Q_BAD
    return min(max(strict, raw), prev)


def qcrit_default(metric: int, bps: int) -> tuple[int, int]:
    """eye_qcrit_default: the table's (good, warn) of a metric at a bit rate."""
    good, warn, fast, _h = QCRIT[metric if 0 <= metric < QM_N else 0]
    return (fast if bps >= Q_RELAX_BPS else good), warn


def qcrit_check(metric: int, good: int, warn: int) -> int | None:
    """eye_qcrit_check: None when valid, else the SET_QUALITY body offset of the first bad field (2, 4 or 6)."""
    if not 0 <= metric < QM_N:
        return 2
    if not QCRIT_LO[metric] <= good <= QCRIT_HI[metric]:
        return 4
    if not QCRIT_LO[metric] <= warn <= QCRIT_HI[metric]:
        return 6
    if (good >= warn) if metric == QM_TIE else (good <= warn):
        return 4
    return None


_Q_HEAD = struct.Struct("<8B4B Bbh hHhhIHH hhIIhhhhhhhh")   # offsets 0..59 (the reflection blocks follow at 60)
_Q_REFL = struct.Struct("<4BIIHHIHB5x")
_Q_RW = struct.Struct("<BBBBIIIIIHHI")                  # offset 128 (fw 0.4.17, protocol 1.41): state, reason, table, cmp, n, min / mean / max ps, ui ps, lo / hi ns; 156: not reached (fw 0.4.19)
_Q_TAIL = struct.Struct("<BBhII")                      # offset 116: gate, filter, hmargin_pm (fw 0.4.16), ack_edges, ack_hits (fw 0.4.14, protocol 1.39)
_Q_LN = struct.Struct("<4B3I30h")                      # offset 160 (fw 0.4.19, protocol 1.42): lines state, reason, valid, out of ISO range, n rec / dom / swapped, rec block, dom block
_Q_HINT = struct.Struct("<B4B3x")                      # offset 236: hint count, hint codes
_Q_EV = struct.Struct("<4IBBH4I")                      # offset 244: events total, first / last / now ms; ring count, worst valid, worst samples, worst hits / capture / sample ps / ms
_Q_EVENT = struct.Struct("<IIIhhhhBBH")                # offset 280, EV_N of them (newest first): ms, capture, hits, margin %, dom mV, rec mV, cm mV, kind, valid, 0
assert _Q_HEAD.size == 60 and _Q_REFL.size == 28 and 60 + 2 * 28 == 116 and 116 + _Q_TAIL.size == QUALITY_LEN_OLD
assert QUALITY_LEN_OLD + _Q_RW.size == QUALITY_LEN_141 == 160
assert QUALITY_LEN_141 + _Q_LN.size == 236 and 236 + _Q_HINT.size == 244 and 244 + _Q_EV.size == 280
assert 280 + EV_N * _Q_EVENT.size == QUALITY_LEN == 664


@dataclass
class EyeEvent:
    """One entry of the event log (fw 0.4.19): when (ms since the first capture after the reset), which capture, the mask hits in it, its
    worst mask margin, the dominant / recessive differential and the common mode of the capture (None when not measured)."""

    t_ms: int = 0
    capture: int = 0
    hits: int = 0
    margin_pct: int = 0
    dom_mv: int = 0
    rec_mv: int = 0
    cm_mv: int = 0
    kind: int = 0
    valid: int = 0

    def describe(self) -> dict[str, Any]:
        return {"t_s": self.t_ms / 1000, "capture": self.capture, "hits": self.hits,
                "kinds": [EV_KIND_NAMES[b] for b in (EV_HITS, EV_NOSIG, EV_LEVEL) if self.kind & b],
                "worst_margin_pct": self.margin_pct if self.valid & EV_V_MARGIN else None,
                "dominant_mv": self.dom_mv if self.valid & EV_V_DOM else None,
                "recessive_mv": self.rec_mv if self.valid & EV_V_REC else None,
                "swing_mv": self.dom_mv - self.rec_mv if self.valid & EV_V_DOM and self.valid & EV_V_REC else None,
                "common_mode_mv": self.cm_mv if self.valid & EV_V_CM else None}


@dataclass
class EyeRefl:
    """The shape of one edge direction (``ReflEdge`` of eye_refl): information only, never part of the grade."""

    ok: int = 0
    rt_ok: int = 0
    step: int = 0
    rt_label: int = 0
    n: int = 0
    rt_ps: int = 0
    rt_ui_pm: int = 0
    step_pm: int = 0
    width_ps: int = 0
    dist_dm: int = 0
    dist_ok: int = 0   # fw 0.4.16 (0 on the wire before 1.40: the host client sets 1 there): the shown bit rate is at most REFL_DIST_MAX_BPS (a step is only detected there)

    def describe(self) -> dict[str, Any]:
        out: dict[str, Any] = {"edges": self.n, "profile": bool(self.ok)}
        if not self.ok:
            return out
        out["rise_time_10_90_ns"] = self.rt_ps / 1000 if self.rt_ok else None
        out["rise_time_pct_ui"] = self.rt_ui_pm / 10 if self.rt_ok else None
        out["rise_time_label"] = Q_NAMES[self.rt_label] if self.rt_ok and self.rt_label else None
        out["reflection_step"] = bool(self.step)
        out["first_step_pct"] = self.step_pm / 10 if self.width_ps else None
        out["flat_width_ns"] = self.width_ps / 1000 if self.width_ps else None
        out["estimated_reflection_distance_m"] = self.dist_dm / 10 if self.step and self.dist_ok else None
        out["distance_available"] = bool(self.dist_ok)
        if self.step and not self.dist_ok:
            out["estimated_reflection_distance_text"] = "n/a (2M only)"
        return out


@dataclass
class EyeQuality:
    """The EYE_GET_QUALITY body (160 bytes from protocol 1.41, 128 before): the grade, its metrics, the criteria in force, the edge shape
    and the recessive bit width."""

    grade: int = Q_NONE
    provisional: int = 0
    decider: int = 0xFF
    valid: int = 0
    overlay: int = 0
    hand: int = 0
    dom_range: int = QD_UNKNOWN
    dom_low: int = 0
    gate: int = 0
    mgrade: list = dataclasses.field(default_factory=lambda: [0] * QM_N)
    margin_pct: int = 0
    width_pm: int = 0
    height_mv: int = 0
    height_pm: int = 0
    tie_pp_ps: int = 0
    tie_pp_pm: int = 0
    scale_pm: int = Q_SCALE_MAX
    dom_mv: int = 0
    rec_mv: int = 0
    wfm_tested: int = 0
    wfm_failed: int = 0
    good: list = dataclasses.field(default_factory=lambda: [0] * QM_N)
    warn: list = dataclasses.field(default_factory=lambda: [0] * QM_N)
    refl: list = dataclasses.field(default_factory=lambda: [EyeRefl(), EyeRefl()])   # [0] Rec -> Dom, [1] Dom -> Rec
    filter: int = 1            # fw 0.4.14: the ACK edge filter is on
    ack_edges: int = 0         # fw 0.4.14: left out by the filter since the counters were cleared (not in any grade)
    ack_hits: int = 0
    ack_known: int = 1         # not on the wire: 0 for a 1.38 firmware (bytes 116.. mean nothing there); the host client sets it
    ref: int = 0               # fw 0.4.16 (protocol 1.40): the mask is the Auto-Track reference one (no standard grade)
    hmargin_pm: int = 0        # fw 0.4.16 reference values (valid QV_HMARGIN / QV_VMARGIN / QV_RATE01): never graded
    vmargin_mv: int = 0
    rate01_pct: int = 0
    mask_known: int = 1        # not on the wire: 0 for a firmware before 1.40 (bytes 12..15 and 118..119 mean nothing there)
    rw_state: int = RW_ST_COLLECT   # fw 0.4.17 (protocol 1.41), the recessive bit width, information only (RW_ST_*)
    rw_reason: int = RW_R_NONE
    rw_table: int = RW_T_NONE
    rw_cmp: int = 0
    rw_n: int = 0
    rw_min_ps: int = 0
    rw_mean_ps: int = 0
    rw_max_ps: int = 0
    rw_ui_ps: int = 0
    rw_lo_ns: int = 0
    rw_hi_ns: int = 0
    rw_known: int = 1          # not on the wire: 0 for a firmware before 1.41 (the body is 128 bytes there)
    rw_nr: int = 0             # fw 0.4.19 (protocol 1.42): single recessive bits whose VDiff never fell below 0.5 V (did not reach recessive), information only
    ln_state: int = LN_ST_COLLECT   # fw 0.4.19 (protocol 1.42): CAN_H / CAN_L levels and the common mode, information only (LN_ST_*)
    ln_reason: int = LN_R_FEW
    ln_valid: int = 0               # LN_V_REC / LN_V_DOM: the state has at least LN_MIN_N settled samples
    ln_out: int = 0                 # LN_OUT_*: a mean outside its ISO 11898-2:2016 range by more than LN_TOL_MV
    ln_n: list = dataclasses.field(default_factory=lambda: [0, 0])       # settled samples [recessive, dominant]
    ln_swap: int = 0                # settled samples with CAN_H more than 0.9 V below CAN_L
    ln: list = dataclasses.field(default_factory=lambda: [[0] * 15, [0] * 15])   # [recessive, dominant] x (H, L, CM) x LN_FIELDS, mV
    hints: list = dataclasses.field(default_factory=list)   # fw 0.4.19: HINT_* codes, most severe first
    ev_total: int = 0               # fw 0.4.19: events since the counters were cleared, the first / last / latest capture's time (ms)
    ev_first_ms: int = 0
    ev_last_ms: int = 0
    ev_now_ms: int = 0
    wr_valid: int = 0               # the worst capture's raw record is kept (hits, capture number, samples, sample period, time)
    wr_samples: int = 0
    wr_hits: int = 0
    wr_capture: int = 0
    wr_ps: int = 0
    wr_t_ms: int = 0
    events: list = dataclasses.field(default_factory=list)   # EyeEvent, newest first, at most EV_N
    ln_known: int = 1          # not on the wire: 0 for a firmware before 1.42 (the body ends at byte 159 or 127 there)

    def pack(self) -> bytes:
        out = bytearray(QUALITY_LEN)
        _Q_HEAD.pack_into(out, 0, self.grade, self.provisional, self.decider, self.valid, self.overlay, self.hand,
                          self.dom_range, self.dom_low, *self.mgrade, self.ref, self.rate01_pct, self.vmargin_mv, self.margin_pct, self.width_pm, self.height_mv,
                          self.height_pm, self.tie_pp_ps, self.tie_pp_pm, self.scale_pm, self.dom_mv, self.rec_mv,
                          self.wfm_tested, self.wfm_failed, *self.good, *self.warn)
        for k, r in enumerate(self.refl):
            _Q_REFL.pack_into(out, 60 + 28 * k, r.ok, r.rt_ok, r.step, r.rt_label, r.n, r.rt_ps, r.rt_ui_pm, r.step_pm,
                              r.width_ps, r.dist_dm, r.dist_ok)
        _Q_TAIL.pack_into(out, 116, self.gate, self.filter, self.hmargin_pm, self.ack_edges, self.ack_hits)
        _Q_RW.pack_into(out, QUALITY_LEN_OLD, self.rw_state, self.rw_reason, self.rw_table, self.rw_cmp, self.rw_n, self.rw_min_ps,
                        self.rw_mean_ps, self.rw_max_ps, self.rw_ui_ps, self.rw_lo_ns, self.rw_hi_ns, self.rw_nr)
        _Q_LN.pack_into(out, QUALITY_LEN_141, self.ln_state, self.ln_reason, self.ln_valid, self.ln_out, self.ln_n[0], self.ln_n[1],
                        self.ln_swap, *self.ln[0], *self.ln[1])
        hints = (list(self.hints) + [0] * HINT_MAX)[:HINT_MAX]
        _Q_HINT.pack_into(out, 236, len(self.hints), *hints)
        _Q_EV.pack_into(out, 244, self.ev_total, self.ev_first_ms, self.ev_last_ms, self.ev_now_ms, len(self.events), self.wr_valid,
                        self.wr_samples, self.wr_hits, self.wr_capture, self.wr_ps, self.wr_t_ms)
        for k, e in enumerate(self.events[:EV_N]):
            _Q_EVENT.pack_into(out, 280 + _Q_EVENT.size * k, e.t_ms, e.capture, e.hits, e.margin_pct, e.dom_mv, e.rec_mv, e.cm_mv, e.kind,
                               e.valid, 0)
        return bytes(out)

    @classmethod
    def unpack(cls, data: bytes) -> EyeQuality:
        data = bytes(data) + b"\0" * max(0, QUALITY_LEN - len(data))
        v = _Q_HEAD.unpack_from(data)
        q = cls(*v[:8], mgrade=list(v[8:12]), ref=v[12], rate01_pct=v[13], vmargin_mv=v[14], margin_pct=v[15], width_pm=v[16],
                height_mv=v[17], height_pm=v[18], tie_pp_ps=v[19], tie_pp_pm=v[20], scale_pm=v[21], dom_mv=v[22], rec_mv=v[23],
                wfm_tested=v[24], wfm_failed=v[25], good=list(v[26:30]), warn=list(v[30:34]))
        q.refl = [EyeRefl(*_Q_REFL.unpack_from(data, 60 + 28 * k)) for k in range(2)]
        q.gate, q.filter, q.hmargin_pm, q.ack_edges, q.ack_hits = _Q_TAIL.unpack_from(data, 116)
        (q.rw_state, q.rw_reason, q.rw_table, q.rw_cmp, q.rw_n, q.rw_min_ps, q.rw_mean_ps, q.rw_max_ps, q.rw_ui_ps, q.rw_lo_ns,
         q.rw_hi_ns, q.rw_nr) = _Q_RW.unpack_from(data, QUALITY_LEN_OLD)
        v = _Q_LN.unpack_from(data, QUALITY_LEN_141)
        q.ln_state, q.ln_reason, q.ln_valid, q.ln_out = v[:4]
        q.ln_n, q.ln_swap = [v[4], v[5]], v[6]
        q.ln = [list(v[7:22]), list(v[22:37])]
        hv = _Q_HINT.unpack_from(data, 236)
        q.hints = list(hv[1:1 + min(hv[0], HINT_MAX)])
        ev = _Q_EV.unpack_from(data, 244)
        q.ev_total, q.ev_first_ms, q.ev_last_ms, q.ev_now_ms = ev[:4]
        q.wr_valid, q.wr_samples, q.wr_hits, q.wr_capture, q.wr_ps, q.wr_t_ms = ev[5:]
        q.events = [EyeEvent(*_Q_EVENT.unpack_from(data, 280 + _Q_EVENT.size * k)[:9]) for k in range(min(ev[4], EV_N))]
        return q

    @property
    def deciding_metric(self) -> str | None:
        return QM_NAMES[self.decider] if self.decider < QM_N else None

    def mask_describe(self) -> dict[str, Any]:
        """The mask mode of the grade: ISO Fixed (absolute, graded) or Auto-Track (a reference: REF, never a standard grade)."""
        return {"mode": "auto_track" if self.ref else "iso_fixed", "reference": bool(self.ref),
                "label": ("REL: Auto-Track reference mask, centred on the measured threshold; not a standard check (REF PASS / REF FAIL)"
                          if self.ref else "ISO: absolute keep-out 0.5 .. 0.9 V centred on the sample point")}

    def reference_describe(self) -> dict[str, Any]:
        """Reference values of the mask (fw 0.4.16, never graded): the margins in the other two directions and the scale at the
        0.1 % hit-rate point. None where the firmware does not report them (before 1.40, no mask, too few samples)."""
        v = self.valid if self.mask_known else 0
        return {"horizontal_margin_ui": self.hmargin_pm / 1000 if v & QV_HMARGIN else None,
                "vertical_margin_mv": self.vmargin_mv if v & QV_VMARGIN else None,
                "margin_at_0_1pct_hit_rate_pct": (f"+{Q_SHOW_MAX_PCT}%+" if self.rate01_pct >= Q_SHOW_MAX_PCT else self.rate01_pct)
                if v & QV_RATE01 else None,
                "note": ("not graded. horizontal: the mask's half width can grow by this much (UI) before a sample hits, at its "
                         "own height; vertical: the half height by this much (mV) at its own width; negative = hits. "
                         "margin_at_0_1pct_hit_rate: the mask scale (as mask_margin_pct, 1 % steps, needs 1,000 folded samples) at "
                         "which 0.1 % of the samples hit")}

    def recessive_width_describe(self) -> dict[str, Any]:
        """The ``recessive_width`` object of the ``quality`` of ``scope_canfd_eye_result`` (fw 0.4.17): the ISO 11898-2:2016 transmitted
        recessive bit width tBit(Bus), INFORMATION ONLY (never part of the grade, the mask, the margin or any other value). ``state``
        ok / collecting / n/a with a ``reason``; ``n``, ``min_ns`` / ``mean_ns`` / ``max_ns`` of the single-bit recessive pulses since the
        counters were cleared, ``ui_ns`` (the shown bit time), ``iso`` (the table that applies at the shown rate, its range and whether
        the mean and the min .. max lie inside it) or None (no ISO limit at that rate; ``ui_ns``, the nominal 1 / rate, is then the reference)."""
        note = RW_NOTE
        if not self.rw_known:
            return {"state": "n/a", "reason": "firmware before protocol 1.41 (fw 0.4.17) does not measure it", "n": None, "min_ns": None,
                    "mean_ns": None, "max_ns": None, "ui_ns": None, "iso": None, "not_reached": None, "note": note}
        st = RW_ST_NAMES[self.rw_state] if self.rw_state < len(RW_ST_NAMES) else str(self.rw_state)
        if self.rw_reason == RW_R_SINGLE:
            reason = "n/a (single-ended): the differential voltage is not measured with a single-ended probe"
        elif self.rw_reason == RW_R_GATE:
            reason = (f"validity gate: {QG_NAMES[self.gate] if self.gate < len(QG_NAMES) else self.gate}"
                      + (f" ({QG_NOTES[self.gate]})" if 0 < self.gate < len(QG_NOTES) else ""))
        elif self.rw_reason == RW_R_FEW:
            reason = f"{self.rw_n} of {RW_MIN_N} single-bit recessive pulses counted"
        else:
            reason = None
        shown = self.rw_state == RW_ST_OK
        iso = None
        if self.rw_table in RW_TABLES:
            tab = RW_TABLES[self.rw_table]
            iso = {"table": f"Table {tab[0]}", "lo_ns": self.rw_lo_ns, "hi_ns": self.rw_hi_ns}
            iso["mean_in_range"] = bool(self.rw_cmp & RW_C_MEAN) if shown else None
            iso["in_range"] = bool(self.rw_cmp & RW_C_RANGE) if shown else None
        ui = self.rw_ui_ps / 1000 if self.rw_ui_ps else None   # also the nominal 1 / rate a measurement is read against
        return {"state": st, "reason": reason, "n": self.rw_n,
                "min_ns": self.rw_min_ps / 1000 if shown else None, "mean_ns": self.rw_mean_ps / 1000 if shown else None,
                "max_ns": self.rw_max_ps / 1000 if shown else None, "ui_ns": ui,
                "iso": iso, "not_reached": self.rw_nr if self.ln_known else None, "note": note}

    def lines_describe(self) -> dict[str, Any]:
        """``quality.lines`` (fw 0.4.19, information only): CAN_H / CAN_L levels and the common mode per state of VDiff, with the ISO 11898-2:2016
        reference ranges as hints (Table 5 recessive, Table 2 dominant at RL 50 .. 65 ohm). mV resolution; the absolute accuracy is limited."""
        if not self.ln_known:
            return {"state": "n/a", "reason": "firmware before protocol 1.42 (fw 0.4.19) does not measure the line levels", "dominant": None,
                    "recessive": None, "note": LN_NOTE}
        state = LN_ST_NAMES[self.ln_state] if self.ln_state < len(LN_ST_NAMES) else str(self.ln_state)
        if self.ln_reason == LN_R_SINGLE:
            reason = "n/a (single-ended): CAN_H and CAN_L are only separated with the differential probe (CH1 = CAN_H, CH2 = CAN_L)"
        elif self.ln_reason == LN_R_FEW:
            reason = (f"collecting: {self.ln_n[1]} dominant / {self.ln_n[0]} recessive settled samples, {LN_MIN_N} of a state needed "
                      "(edges and the quarter bit around them are left out)")
        else:
            reason = None

        def block(idx: int, h_rng: tuple[int, int], l_rng: tuple[int, int], out_h: int, out_l: int) -> dict[str, Any] | None:
            if not self.ln_valid >> idx & 1:
                return None
            r = self.ln[idx]
            line = lambda o: {"mean_mv": r[o], "min_mv": r[o + 1], "max_mv": r[o + 2], "p5_mv": r[o + 3], "p95_mv": r[o + 4]}  # noqa: E731
            h, lo, cm = line(0), line(5), line(10)
            h["iso_range_mv"], h["outside_iso_range"] = list(h_rng), bool(self.ln_out & out_h)
            lo["iso_range_mv"], lo["outside_iso_range"] = list(l_rng), bool(self.ln_out & out_l)
            cm["spread_p5_p95_mv"] = r[14] - r[13]
            return {"samples": self.ln_n[idx], "can_h": h, "can_l": lo, "common_mode": cm, "differential_mv": r[0] - r[5]}

        rec = block(0, LN_ISO_REC, LN_ISO_REC, LN_OUT_H_REC, LN_OUT_L_REC)
        dom = block(1, LN_ISO_HDOM, LN_ISO_LDOM, LN_OUT_H_DOM, LN_OUT_L_DOM)
        shift = abs(self.ln[1][10] - self.ln[0][10]) if rec and dom else None
        return {"state": state, "reason": reason, "dominant": dom, "recessive": rec, "common_mode_shift_mv": shift,
                "swapped_samples": self.ln_swap, "note": LN_NOTE}

    def events_describe(self) -> dict[str, Any]:
        """``quality.events`` (fw 0.4.19, information only): the event log of intermittent faults since the counters were cleared."""
        if not self.ln_known:
            return {"state": "n/a", "reason": "firmware before protocol 1.42 (fw 0.4.19) has no event log", "total": None, "events": [],
                    "note": EV_NOTE}
        return {"state": "ok", "reason": None, "total": self.ev_total, "logged": len(self.events),
                "first_t_s": self.ev_first_ms / 1000 if self.ev_total else None,
                "last_t_s": self.ev_last_ms / 1000 if self.ev_total else None, "now_t_s": self.ev_now_ms / 1000,
                "events": [e.describe() for e in self.events],
                "worst_capture": ({"kept": True, "hits": self.wr_hits, "capture": self.wr_capture, "t_s": self.wr_t_ms / 1000,
                                   "samples": self.wr_samples, "sample_period_ns": self.wr_ps / 1000,
                                   "read_with": "scope_canfd_eye_worst_capture"} if self.wr_valid else {"kept": False}),
                "note": EV_NOTE}

    def install_check_describe(self) -> dict[str, Any]:
        """``quality.install_check``: the state of the install-check hints."""
        if not self.ln_known:
            return {"state": "n/a", "reason": "firmware before protocol 1.42 (fw 0.4.19) has no install check", "note": INSTALL_NOTE}
        if self.gate in (QG_NOSIG,):
            return {"state": "ok", "reason": "no signal: see the first hint", "note": INSTALL_NOTE}
        coll = self.ln_state == LN_ST_COLLECT
        return {"state": "collecting" if coll else "n/a" if self.ln_state == LN_ST_NA else "ok",
                "reason": (self.lines_describe()["reason"] if self.ln_state != LN_ST_OK else None), "note": INSTALL_NOTE}

    def excluded_describe(self, edges_kept: int) -> dict[str, Any] | None:
        """The ``excluded`` object of ``scope_canfd_eye_result`` (fw 0.4.14): what the ACK edge filter left out since the counters
        were cleared. Never graded: the grade uses the numbers after the filter only. None for a firmware without the filter."""
        if not self.ack_known:
            return None
        total = edges_kept + self.ack_edges
        return {"ack_filter": "on" if self.filter else "off", "ack_edges": self.ack_edges, "ack_hits": self.ack_hits,
                "edges_kept": edges_kept, "edges_excluded_pct": round(100 * self.ack_edges / total, 2) if total else None,
                "note": ("ack_edges: the last edge of a data phase that the record shows something after (or that sits off the data "
                         "grid by over a tenth of a bit) is left out of the fold, the mask test, the TIE and the edge counts; "
                         "ack_hits: the mask / limit hits those samples would have added. They are counted apart and never graded"
                         if self.filter else
                         "the ACK edge filter is off: the ACK edges are folded, tested against the mask and counted in the TIE")}

    def describe(self) -> dict[str, Any]:
        """The ``quality`` object of ``scope_canfd_eye_result``: the grade and what decides it, every metric with its value,
        grade and criteria (and whether a criterion was set by hand), the levels, the waveform count and failure rate, the
        edge shape."""
        v = self.valid
        vals = {QM_MARGIN: (self.margin_pct if v & QV_MARGIN else None, "%"),
                QM_WIDTH: (self.width_pm / 1000 if v & QV_WIDTH else None, "UI"),
                QM_HEIGHT: (self.height_pm / 10 if v & QV_HEIGHT else None, "% of the swing"),
                QM_TIE: (self.tie_pp_pm / 10 if v & QV_TIE else None, "% UI pk-pk")}
        divs = {QM_MARGIN: 1, QM_WIDTH: 1000, QM_HEIGHT: 10, QM_TIE: 10}
        metrics: dict[str, Any] = {}
        for m in range(QM_N):
            val, unit = vals[m]
            d = divs[m]
            metrics[QM_NAMES[m]] = {
                "value": val, "unit": unit,
                "grade": Q_NAMES[self.mgrade[m]] if self.mgrade[m] and not self.ref else None,
                "good": self.good[m] / d, "warn": self.warn[m] / d, "criterion": "hand" if self.hand >> m & 1 else "default",
                "direction": "lower is better" if m == QM_TIE else "higher is better"}
        metrics[QM_NAMES[QM_MARGIN]]["shown"] = (None if not v & QV_MARGIN else
                                                 f"+{Q_SHOW_MAX_PCT}%+" if self.margin_pct >= Q_SHOW_MAX_PCT else
                                                 f"{self.margin_pct:+d}%")
        metrics[QM_NAMES[QM_MARGIN]]["mask_scale_at_first_hit"] = round(self.scale_pm / 1000, 3) if v & QV_MARGIN else None
        metrics[QM_NAMES[QM_HEIGHT]]["mv"] = self.height_mv if v & QV_HEIGHT or self.height_mv else None
        metrics[QM_NAMES[QM_TIE]]["ns"] = self.tie_pp_ps / 1000 if v & QV_TIE else None
        lv: dict[str, Any] = {"known": bool(v & QV_LEVELS)}
        if v & QV_LEVELS:
            lv.update({"dominant_mv": self.dom_mv, "recessive_mv": self.rec_mv, "swing_mv": abs(self.dom_mv - self.rec_mv),
                       "dominant_range": QD_NAMES[self.dom_range],
                       "dominant_range_note": ("differential dominant level inside 1.5 .. 3.0 V [unverified: ISO 11898-2 at "
                                               "60 ohm; it depends on the termination]" if self.dom_range == QD_INSIDE else
                                               "differential dominant level outside 1.5 .. 3.0 V (check the termination; "
                                               "[unverified] range of ISO 11898-2 at 60 ohm, not a grade)"
                                               if self.dom_range in (QD_BELOW, QD_ABOVE) else
                                               "not judged: only the differential probe is compared with 1.5 .. 3.0 V")})
        rate = (self.wfm_failed / self.wfm_tested) if self.wfm_tested else None
        grade = Q_NAMES[self.grade] if self.grade else None
        if self.ref and grade:
            grade = "REF"   # fw 0.4.16: the Auto-Track mask is a reference; the GOOD / WARN / BAD it would give is only listed apart
        gate = None
        if self.ack_known:
            if self.gate:
                grade = "COLLECTING" if self.gate in (QG_FEW, QG_AUTO, QG_COOL) else "N/A"
            gate = {"state": "ok" if not self.gate else "collecting" if self.gate in (QG_FEW, QG_AUTO, QG_COOL) else "n/a",
                    "reason": QG_NAMES[self.gate] if self.gate < len(QG_NAMES) else self.gate,
                    "note": QG_NOTES[self.gate] if self.gate < len(QG_NOTES) else None}
        names = ("rec_to_dom", "dom_to_rec")
        mode = self.mask_describe()
        if self.ref:
            for m in range(QM_N):
                metrics[QM_NAMES[m]]["reference_grade"] = Q_NAMES[self.mgrade[m]] if self.mgrade[m] else None
        return {
            "mask": mode,
            "reference_grade": Q_NAMES[self.grade] if self.ref and self.grade else None,
            "grade": grade, "provisional": bool(self.provisional and self.grade),
            "gate": gate,
            "label": quality_label(self) if self.ack_known or not self.gate else "Quality --", "deciding_metric": self.deciding_metric,
            "mask_margin_pct": self.margin_pct if v & QV_MARGIN else None,
            "metrics": metrics, "levels": lv,
            "waveforms": {"tested": self.wfm_tested, "failed": self.wfm_failed,
                          "mask_fail_rate": None if rate is None else round(rate, 4),
                          "provisional_below": Q_MIN_WFM},
            "reflection_info": {"note": ("information only: not part of the grade; the estimated reflection distance is not "
                                         "the bus length. rec_to_dom is the representative edge (its distance is the one to read); "
                                         "dom_to_rec is auxiliary: it carries the transceiver's release knee and over-estimates "
                                         "(measured +30 % on 1.52 m and +11 % on 6.30 m against -1 % / -5 % for rec_to_dom). "
                                         "A step is only detected at a shown bit rate up to 2 Mb/s: above it the distance is n/a"),
                                "assumptions": {"velocity_factor": 0.66, "round_trip_ns_per_m": REFL_NS_PER_M_RT,
                                                "note": "v = 0.66 c gives 5.05 ns/m one way, taken as 5 ns/m: distance = flat width / "
                                                        "(2 x 5 ns/m); the width is the plateau of the first step, not the bus length",
                                                "detected_up_to_bps": REFL_DIST_MAX_BPS},
                                "representative_edge": "rec_to_dom",
                                **{names[k]: self.refl[k].describe() for k in range(2)}},
            "reference_values": self.reference_describe(),
            "recessive_width": self.recessive_width_describe(),
            "lines": self.lines_describe(),
            "events": self.events_describe(),
            "install_check": self.install_check_describe(),
            "install_hints": install_hints_describe(self) if self.ln_known else [],
            "overlay": bool(self.overlay),
            "overlay_page": self.overlay if self.ln_known else int(bool(self.overlay)),
            "criteria_by_hand": [QM_NAMES[m] for m in range(QM_N) if self.hand >> m & 1]}


def _q_margin_text(pct: int) -> str:
    return f"+{Q_SHOW_MAX_PCT}%+" if pct >= Q_SHOW_MAX_PCT else f"{pct:+d}%"


def _q_pct_pm(pm: int) -> str:
    return f"{(pm + 5) // 10 if pm >= 0 else -((-pm + 5) // 10)}%"


def quality_metric_text(q: EyeQuality, m: int) -> str:
    """The deciding metric's value as the badge writes it (ui_eye.c put_metric)."""
    if m == QM_MARGIN:
        return _q_margin_text(q.margin_pct)
    if m == QM_WIDTH:
        v = (max(q.width_pm, 0) + 5) // 10
        return f"{v // 100}.{v % 100:02d} UI"
    if m == QM_HEIGHT:
        return _q_pct_pm(q.height_pm)
    return f"{q.tie_pp_pm // 10}.{q.tie_pp_pm % 10}% UI"


#: what the gate says, per state (the overlay's second line; eye_core.h EYE_QG_*)
QG_NOTES = (None,
            "fewer than 10 waveforms (or 20 edges) folded yet: wait",
            "Auto setup is still measuring the bus levels: wait",
            "the data rate or the bus levels were just measured again: wait for the new eye to fill",
            "the bit rate does not fit the bus (rate fit failed, or the data rate was not confirmed): check the rates",
            "the data phase is shown but Auto setup saw too few data edges (classic CAN, an idle bus, a short record)",
            "samples outside the display range or at the ADC's end codes: change the range or the probe's scale",
            "no signal: for 32 captures in a row no edges, or a swing below 0.9 V (idle bus, bus off, probe off the bus, wrong threshold)")


def quality_gate_text(q: EyeQuality) -> str:
    """The badge text while the gate is shut (ui_eye.c ui_eye_q_badge): ``COLLECTING 4/10``, ``N/A - clipped``."""
    return ("", f"COLLECTING {min(q.wfm_tested, Q_GATE_WFM)}/{Q_GATE_WFM}", "COLLECTING - Auto setup",
            "COLLECTING - re-measured", "N/A - rate mismatch", "N/A - no data phase", "N/A - clipped", "N/A - no signal")[q.gate]


def quality_label(q: EyeQuality) -> str:
    """The badge text of the scope's screen, as ui_eye_q_badge writes it: ``GOOD - Margin +35%``, ``Prov. WARN - Width
    0.62 UI``, ``Quality --`` (the deciding metric and its value), ``COLLECTING 4/10`` / ``N/A - clipped`` while the gate is
    shut (fw 0.4.14)."""
    if 0 < q.gate < len(QG_NAMES):
        return quality_gate_text(q)
    if q.ref:   # fw 0.4.16: the Auto-Track mask is a reference: neutral, no grade word
        text = "Prov. REF" if q.provisional else "REF"
        if q.valid & QV_MARGIN:
            return f"{text} - Margin {_q_margin_text(q.margin_pct)}"
        return text + " --" if not q.grade else text
    if not q.grade:
        return "Quality --"
    text = ("Prov. " if q.provisional else "") + Q_NAMES[q.grade]
    if q.decider < QM_N:
        text += f" - {QM_SHORT[q.decider]} {quality_metric_text(q, q.decider)}"
    return text


#: SET_QUALITY request: mask, overlay, metric, filter (1.39: the ACK edge filter, 0 / 1), good, warn, 8 reserved bytes
QSET = struct.Struct("<BBBBhh8x")
assert QSET.size == QSET_LEN


def pack_quality_set(mask: int, overlay: int = 0, metric: int = 0, good: int = 0, warn: int = 0, filt: int = 0) -> bytes:
    return QSET.pack(mask, overlay, metric, filt, good, warn)


def quality_set_error(mask: int, overlay: int, metric: int, good: int, warn: int, filt: int = 0) -> tuple[int, str] | None:
    """h_eye_set_quality's checks: None when valid, else (E_BAD_ARG detail, text): 0 an unknown mask bit, 1 the overlay
    value, 2 the metric, 3 the filter value (1.39), 4 good, 6 warn (``qcrit_check``). Nothing is applied when this is not None."""
    if mask & ~QS_ALL:
        return 0, "mask bits 0..3"
    if mask & QS_OVERLAY and overlay > 2:
        return 1, "overlay 0 (off), 1 (page 1) or 2 (page 2)"
    if mask & QS_FILTER and filt > 1:
        return 3, "filter 0 or 1"
    bad = qcrit_check(metric, good, warn) if mask & QS_CRITERION else None
    if bad is not None:
        return bad, "metric 0..3" if bad == 2 else "criterion: good beyond warn, inside the metric's range"
    return None


def _refl_cross_q4(p: list[int], j: int, lv: int) -> int:
    d = p[j] - p[j - 1]
    return 16 * (j - 1) + (2 * 16 * (lv - p[j - 1]) + d) // (2 * d)


def _refl_analyse(p: list[int], sample_ps: int, ui_ps: int, r: EyeRefl) -> None:
    """refl_analyse: one profile (per mille of the swing, 0 = the level the edge starts from) into ``r``."""
    n = len(p)
    j10 = next((j for j in range(1, n) if p[j] >= 100 and p[j - 1] < 100), -1)
    if j10 < 0:
        return
    r.ok = 1
    j90 = next((j for j in range(j10, n) if p[j] >= 900), -1)
    if j90 >= 0:
        d = _refl_cross_q4(p, j90, 900) - _refl_cross_q4(p, j10, 100)
        r.rt_ok = 1
        r.rt_ps = (d * sample_ps + 8) // 16
        if ui_ps:
            r.rt_ui_pm = div_round(r.rt_ps * 1000, ui_ps)
            r.rt_label = Q_GOOD if r.rt_ui_pm < REFL_RT_GOOD else Q_WARN if r.rt_ui_pm <= REFL_RT_BAD else Q_BAD
    js = next((j for j in range(j10, n - 1) if p[j + 1] - p[j] < REFL_FLAT), -1)
    if js < 0:
        return
    fast = 0
    for j in range(j10 - 1, js):
        fast = max(fast, p[j + 1] - p[j])
    je = js
    while je + 1 < n and p[je + 1] <= p[js] + REFL_RISE:
        je += 1
    nw = je - js + 1
    lvl = sorted(p[js:je + 1])[nw // 2]
    r.step_pm = max(lvl, 0)
    r.width_ps = nw * sample_ps
    r.step = int(fast >= REFL_FAST and lvl < REFL_MAX_STEP and r.width_ps >= REFL_MIN_W_PS)
    r.dist_dm = (r.width_ps + 500) // 1000


# --- engine ---------------------------------------------------------------------------------------------------------------

def edges(v: np.ndarray, thr: int, hyst: int, max_edges: int = MAX_EDGES) -> tuple[np.ndarray, np.ndarray, bool]:
    """eye_edges: (times Q16, polarities, overflow)."""
    v = np.asarray(v, dtype=np.int64)
    n = len(v)
    if n < 2:
        return np.zeros(0, np.int64), np.zeros(0, np.uint8), False
    hi, lo = thr + hyst // 2, thr - hyst // 2
    ev = np.zeros(n, np.int8)
    ev[v > hi] = 1
    ev[v < lo] = -1
    idx = np.where(ev != 0, np.arange(n), 0)
    last = np.maximum.accumulate(idx)
    st = ev[last].astype(np.int8)  # 1 high, -1 low, 0 undefined (only before the first defined sample)
    st = np.where(st == 1, 1, np.where(st == -1, 0, -1))
    flips = np.nonzero((st[1:] != st[:-1]) & (st[:-1] >= 0))[0] + 1
    sb = v >= thr
    cross = np.nonzero(sb[1:] != sb[:-1])[0] + 1
    overflow = len(flips) > max_edges
    flips = flips[:max_edges]
    ts = np.zeros(len(flips), np.int64)
    pol = st[flips].astype(np.uint8)
    for j, i in enumerate(flips):
        c = int(cross[np.searchsorted(cross, i, "right") - 1])
        a, b = int(v[c - 1]), int(v[c])
        num, den = thr - a, b - a
        if den < 0:
            num, den = -num, -den
        ts[j] = ((c - 1) << 16) + ((num << 16) // den)
    return ts, pol, overflow


def compatible(d: int, t: int, kmax: int) -> bool:
    if t <= 0 or d <= 0:
        return False
    k = (d + t // 2) // t
    if k < 1 or k > kmax:
        return False
    return abs(d - k * t) * TOL_DIV <= t


def classify(d: int, tn: int, td: int) -> int:
    return (C_N_ONLY if compatible(d, tn, KMAX_N) else 0) | (C_D_ONLY if td and compatible(d, td, KMAX_D) else 0)


def mask_inside(dx, dy, w: int, c: int, h: int):
    """eye_mask_inside, scalar or numpy arrays."""
    ax = np.abs(np.asarray(dx, dtype=np.int64))
    ay = np.abs(np.asarray(dy, dtype=np.int64))
    return (ay <= h) & (ax * h <= (w - c) * h + c * (h - ay))


@dataclass
class _Geo:
    on: bool
    sp: int
    w: int
    c: int
    h: int
    vc: int


def mask_geo(c: EyeConfig) -> _Geo:
    m = 100 + c.mask_margin_pct
    g = _Geo(on=c.mask_shape != MASK_OFF, sp=div_round(c.sp_pm() * 65536, 1000),
             w=div_round(c.mask_hw_pm * m * 65536, 100000),
             c=div_round(c.mask_corner_pm * m * 65536, 100000) if c.mask_shape == MASK_HEX else 0,
             h=div_round(c.mask_hh_mv * m, 100), vc=c.mask_vc_mv)
    g.h = max(g.h, 1)
    g.c = min(g.c, g.w)
    return g


# --- auto setup P3: the data rate (eye_rate_add / eye_rate_pick) ---------------------------------------------------------

@dataclass
class RateAcc:
    """eye_rate_acc: what the data-rate estimate has seen since the levels were set."""

    total: int = 0
    n1: list = dataclasses.field(default_factory=lambda: [0] * len(RATE_STD))
    nfit: list = dataclasses.field(default_factory=lambda: [0] * len(RATE_STD))
    sk: list = dataclasses.field(default_factory=lambda: [0] * len(RATE_STD))
    sd: list = dataclasses.field(default_factory=lambda: [0] * len(RATE_STD))


def rate_add(a: RateAcc, et, sample_ps: int, nominal_bps: int) -> None:
    """The intervals between consecutive edges (Q16 samples) that are in a segment (<= 8 nominal bits), at least 100 ns
    and off the nominal grid: counted per standard rate above the nominal one (within a fifth of k bits, k <= KMAX_D)."""
    if not nominal_bps or len(et) < 2:
        return
    tn = 10**12 // nominal_bps
    idle = IDLE_BITS * tn
    for i in range(len(et) - 1):
        ps = div_round((int(et[i + 1]) - int(et[i])) * sample_ps, 65536)
        if ps > idle or ps < RATE_MIN_PS or compatible(ps, tn, KMAX_N):
            continue
        a.total += 1
        for c, bps in enumerate(RATE_STD):
            if bps <= nominal_bps:
                continue
            ui = 10**12 // bps
            if compatible(ps, ui, KMAX_D):
                k = (ps + ui // 2) // ui
                a.nfit[c] += 1
                a.sk[c] += k
                a.sd[c] += ps
                if k == 1:
                    a.n1[c] += 1


def rate_pick(a: RateAcc, nominal_bps: int) -> tuple[int, int, int]:
    """(1, bps, err_ppm): the highest standard rate over the nominal one that explains the intervals; (-1, bps, err_ppm):
    its measured bit is more than 5 % off; (0, 0, 0): none does (or fewer than RATE_MIN_N intervals)."""
    if a.total < RATE_MIN_N:
        return 0, 0, 0
    need = max(8, a.total // 8)
    for c in range(len(RATE_STD) - 1, -1, -1):
        bps = RATE_STD[c]
        if bps <= nominal_bps or a.n1[c] < need or a.nfit[c] * 4 < a.total * 3 or not a.sk[c]:
            continue
        ui = 10**12 // bps
        est = div_round(a.sd[c], a.sk[c])
        err = div_round((est - ui) * 1_000_000, ui)
        return (-1 if abs(err) > RATE_SNAP_PPM else 1), bps, err
    return 0, 0, 0


LN_ST_REC_IDX, LN_ST_DOM_IDX = 0, 1


class _LnAcc:
    """The statistics of one state of VDiff (``eye_ln``): sample count, sums of CAN_H, CAN_L and CAN_H + CAN_L (mV), extremes, histograms."""

    def __init__(self) -> None:
        self.n = self.sh = self.sl = self.ss = 0
        self.hmin = self.lmin = self.smin = 0x7FFFFFFF
        self.hmax = self.lmax = self.smax = -0x80000000
        self.hh = np.zeros(LN_BINS, np.int64)
        self.hl = np.zeros(LN_BINS, np.int64)
        self.hs = np.zeros(LN_BINS, np.int64)


#: fw 0.4.19: the install-check hints as the scope shows them (ui_eye.c ui_eye_q2_hints, "[tag] text"; the tag is the source of the rule's
#: threshold: [2016] the standard, [meas] a bench measurement, [fw] a firmware heuristic) and as ``quality.install_hints`` gives them
#: (``text`` the sentence, ``basis`` the rule, its numbers and their sources). The English texts are mirrored in Korean in docs/custom-features-ko.md.
HINT_TAGS = {HINT_NOSIG: "fw", HINT_RATE: "fw", HINT_SWAP: "2016", HINT_LEVEL: "2016", HINT_TERM_HI: "meas", HINT_LOAD_LO: "2016", HINT_CM: "meas",
             HINT_REFL: "fw", HINT_EVENTS: "fw"}


def _v2(mv: int) -> str:
    return f"{mv / 1000:.2f} V"


def install_hint_text(q: EyeQuality, code: int) -> str:
    """The device's hint line without its tag (ui_eye_q2_hints): the same sentences."""
    dd = q.ln[1][0] - q.ln[1][5]
    if code == HINT_NOSIG:
        return "No signal: bus off or idle, probes off the bus, wrong channel"
    if code == HINT_RATE:
        return "Bit rate does not fit the bus: check the nominal / data rate"
    if code == HINT_SWAP:
        return "CAN_H reads below CAN_L: probes or CH1 / CH2 swapped"
    if code == HINT_LEVEL:
        return "A line level is outside the ISO range (see OUT above)"
    if code == HINT_TERM_HI:
        return f"Dominant {_v2(dd)}, 2.4 V expected: a termination missing?"
    if code == HINT_LOAD_LO:
        return f"Dominant {_v2(dd)} under 2.0 V: extra termination or heavy load?"
    if code == HINT_CM:
        return "Common mode noisy or shifted: ground / supply noise, stub"
    if code == HINT_REFL:
        r = q.refl[0]
        return "Reflection step" + (f" at ~{r.dist_dm // 10}.{r.dist_dm % 10} m" if r.dist_ok else "") + ": stub or unterminated branch?"
    return "Events logged: the fault comes and goes (loose contact?)"


def install_hint_basis(q: EyeQuality, code: int) -> str:
    """The rule behind a hint, with the measured numbers and the source tag of every threshold."""
    dd = q.ln[1][0] - q.ln[1][5]
    if code == HINT_NOSIG:
        return (f"[fw] gate no_signal: {NS_CLOSE} captures in a row without a signal (fewer than 2 edges, or an excursion below "
                f"{NS_SWING_DIFF_MV} mV differential [2016 Table 8 dominant threshold] / {NS_SWING_SE_MV} mV single-ended [fw])")
    if code == HINT_RATE:
        return "[fw] validity gate " + QG_NAMES[q.gate] + ": the bit-rate fit failed or no data phase was found (rate checks of Auto setup)"
    if code == HINT_SWAP:
        return (f"[2016] {q.ln_swap} settled samples with VDiff <= {LN_NEG_MV} mV (CAN_H more than the 0.9 V receiver threshold below CAN_L, "
                f"Table 8) against {q.ln_n[1]} dominant ones; needs {LN_MIN_N}")
    if code == HINT_LEVEL:
        names = [n for b, n in ((LN_OUT_H_REC, "recessive CAN_H"), (LN_OUT_L_REC, "recessive CAN_L"), (LN_OUT_H_DOM, "dominant CAN_H"),
                                (LN_OUT_L_DOM, "dominant CAN_L")) if q.ln_out & b]
        return (f"[2016] mean outside the range by more than {LN_TOL_MV} mV [fw: instrument accuracy]: {', '.join(names)} "
                "(Table 5: recessive 2.0 .. 3.0 V; Table 2 at RL 50 .. 65 ohm: dominant CAN_H 2.75 .. 4.5 V, CAN_L 0.5 .. 2.25 V)")
    if code == HINT_TERM_HI:
        return (f"[meas] dominant CAN_H - CAN_L {dd} mV >= {HINT_TERM_HI_MV} mV: bench 2.38 V with two terminations, 2.97 V with one removed "
                "(glowdata/2M_oneterm_2026-12-20); [2016] Table 2 maximum 3.0 V at RL 50 .. 65 ohm")
    if code == HINT_LOAD_LO:
        return (f"[2016] dominant CAN_H - CAN_L {dd} mV < {HINT_LOAD_LO_MV} mV (Table 2 nominal 2.0 V at RL 50 .. 65 ohm, minimum "
                f"{HINT_LOAD_MIN_MV / 1000:.1f} V)")
    if code == HINT_CM:
        sp = [(n, q.ln[i][14] - q.ln[i][13]) for i, n in ((0, "recessive"), (1, "dominant")) if q.ln_valid >> i & 1]
        shift = abs(q.ln[1][10] - q.ln[0][10]) if q.ln_valid == LN_V_REC | LN_V_DOM else None
        return ("[meas] common-mode spread (p5 .. p95) " + ", ".join(f"{n} {v} mV" for n, v in sp) + f" against {HINT_CM_SPREAD_MV} mV, "
                f"state-to-state shift {shift} mV against {HINT_CM_SHIFT_MV} mV (healthy bench sets: spread 40 .. 100 mV, shift under 60 mV; "
                "noisy set: 300 mV)")
    if code == HINT_REFL:
        r = q.refl[0]
        return (f"[fw] first step of the Rec>Dom edge {r.step_pm / 10:g} % of the swing (>= {HINT_REFL_MIN_PM / 10:g} %)"
                + (f", estimated distance {r.dist_dm / 10:g} m (>= {HINT_REFL_MIN_DM / 10:g} m [meas: the healthy 1.52 m line shows 1.5 m])"
                   if r.dist_ok else " (the distance is n/a above 2 Mb/s)"))
    return f"[fw] {q.ev_total} events logged since the counters were cleared (mask hits, signal lost, abrupt level change)"


def install_hints_describe(q: EyeQuality) -> list[dict[str, str]]:
    """``quality.install_hints``: [{code, text, basis}], most severe first, at most HINT_MAX."""
    return [{"code": HINT_NAMES[c], "text": f"[{HINT_TAGS[c]}] " + install_hint_text(q, c), "basis": install_hint_basis(q, c)} for c in q.hints]


def install_hints(q: EyeQuality) -> list[int]:
    """eye_hints: the install-check hints of an evaluation (``HINT_*``), most severe first, at most HINT_MAX. Pointers, never a verdict; each
    rule's threshold and its source tag are in docs/plans/canfd-eye-render.md section 24. Uses the gate, the line statistics, the edge
    shape (Rec -> Dom) and the event count of the quality body."""
    fired = set()
    if q.gate == QG_NOSIG:
        fired.add(HINT_NOSIG)
    if q.gate in (QG_RATE, QG_NODATA):
        fired.add(HINT_RATE)
    if q.ln_state == LN_ST_OK:
        if q.ln_swap >= LN_MIN_N and q.ln_swap > q.ln_n[1]:
            fired.add(HINT_SWAP)
        if q.ln_out:
            fired.add(HINT_LEVEL)
        if q.ln_valid & LN_V_DOM:
            dd = q.ln[1][0] - q.ln[1][5]
            if dd >= HINT_TERM_HI_MV:
                fired.add(HINT_TERM_HI)
            elif dd < HINT_LOAD_LO_MV:
                fired.add(HINT_LOAD_LO)
        spread = [q.ln[i][14] - q.ln[i][13] for i in (0, 1) if q.ln_valid >> i & 1]
        if any(x >= HINT_CM_SPREAD_MV for x in spread):
            fired.add(HINT_CM)
        if q.ln_valid == LN_V_REC | LN_V_DOM and abs(q.ln[1][10] - q.ln[0][10]) >= HINT_CM_SHIFT_MV:
            fired.add(HINT_CM)
    r0 = q.refl[0]
    if r0.ok and r0.step and r0.step_pm >= HINT_REFL_MIN_PM and r0.dist_ok and r0.dist_dm >= HINT_REFL_MIN_DM:
        fired.add(HINT_REFL)
    if q.ev_total:
        fired.add(HINT_EVENTS)
    return [c for c in range(1, HINT_EVENTS + 1) if c in fired][:HINT_MAX]


class EyeEngine:
    """eye_state with eye_add_capture / eye_result_get, bit-exact with eye_core.c."""

    def __init__(self, cfg: EyeConfig | None = None):
        self.cfg = cfg or EyeConfig.defaults()
        self.map = np.zeros((MAP_H, MAP_W), dtype=np.int64)
        self.min_hi = np.full(UI_COLS, 32767, np.int64)
        self.max_lo = np.full(UI_COLS, -32768, np.int64)
        self.band = np.zeros(UI_COLS, np.int64)
        self.total = np.zeros(UI_COLS, np.int64)
        self.state = ST_OFF
        self.seq = 0
        self.map_max = 0
        self.sample_ps = 0
        self.t_shown = 0
        self.nedges = 0
        self.auto_trig_code = 0   # canfd-render auto setup: the trigger level found (raw code), 1 until written
        self.auto_trig_new = 0
        self.rate_why = RATE_WHY_NONE   # P3: why the data rate could not be read (the screen's line; not compared with C)
        # fw 0.4.13: what survives a clearing of the counters: the criteria set by hand, the overlay, the bus levels Auto setup measured
        self.q_hand = 0
        self.q_crit = [[0, 0] for _ in range(QM_N)]
        self.q_overlay = 0
        self.lvl_lo = self.lvl_hi = self.lvl_ok = self.lvl_probe = 0
        self.ack_filter = 1      # fw 0.4.14: the ACK edge filter (on by default, kept when the counters are cleared, never saved)
        self.rec_guard = REC_GUARD   # fw 0.4.15: the record-start guard in samples (not on the wire, never saved; tests may set 0)
        self.now_ms = 0          # fw 0.4.19: the caller's millisecond tick at the capture (eye_view.c: timer0ticks); the event log's clock
        self._rg = 0
        self.clear_counts()
        self.relv = 0    # fw 0.4.12: how many times the level watch measured the levels again (simulator and tests)
        self.reest = 0   # fw 0.4.9: how many times the rate watch replaced the data rate (simulator and tests; not on the wire)

    def set_cfg(self, cfg: EyeConfig) -> None:
        """eye_set_cfg: no clearing (the caller decides). The bus levels Auto setup measured stay valid for their probe until Auto
        setup measures again (a start with it on: MEASURING without LEVELS) or is off."""
        mode_changed = (self.cfg.flags ^ cfg.flags) & FLAG_MASK_REL
        self.cfg = cfg
        if (cfg.probe != self.lvl_probe or cfg.flags & FLAG_AUTO_OFF
                or cfg.auto_status & (AUTO_MEASURING | AUTO_LEVELS) == AUTO_MEASURING):
            self.lvl_ok = 0
        # fw 0.4.16: another mask mode with the bus levels known: Auto-Track puts the mask on them at once (as a start would), and the
        # "mask does not fit" warning is judged again for the mask in force
        if mode_changed and self.lvl_ok and self.lvl_probe == cfg.probe and cfg.auto_status & AUTO_LEVELS:
            self.cfg = cfg = dataclasses.replace(cfg)   # (the caller's copy stays as it was)
            if cfg.flags & FLAG_MASK_REL and not cfg.flags & FLAG_MASK_HAND:
                _auto_mask(self.cfg, self.lvl_lo, self.lvl_hi)
            if _mask_misfit(self.cfg, self.lvl_lo, self.lvl_hi):
                self.cfg.auto_status |= AUTO_MASK_WARN
            else:
                self.cfg.auto_status &= ~AUTO_MASK_WARN

    def clear_map(self) -> None:
        self.map[:] = 0
        self.map_max = 0

    def clear_counts(self) -> None:
        self.min_hi[:] = 32767
        self.max_lo[:] = -32768
        self.band[:] = 0
        self.total[:] = 0
        self.verdict = V_NONE
        self.warn = 0
        self.captures = self.wfm_tested = self.wfm_failed = self.uis_tested = self.uis_failed = 0
        self.mask_hits = self.limit_hits = 0
        self.samples = 0
        self.noedge_run = 0
        self.edges_used = self.runs = 0
        self.tie_sum = 0
        self.tie_sq = 0
        self.tie_min = 0x7FFFFFFF
        self.tie_max = -0x80000000
        self.tie_n = 0
        self.ppm_sum = 0
        self.ppm_n = 0
        self.auto_caps = 0
        self.rate_caps = 0
        self.rate = RateAcc()
        self.watch = RateAcc()
        self.watch_caps = self.watch_miss = self.watch_cool = 0
        self.lvw_n = self.lvw_cool = self.lvw_lo = self.lvw_hi = 0
        self.ack_edges = self.ack_hits = 0   # fw 0.4.14: what the ACK edge filter left out since the counters were cleared
        self.q_hold = [0, 0]                 # fw 0.4.14: captures a clip / rate-fit warning still holds the quality gate
        self.q_scale_pm = Q_SCALE_MAX        # fw 0.4.13: the signal quality starts again
        self.q_hw_q16 = self.q_hh_mv = 0x7FFFFFFF   # fw 0.4.16: the reference margins too (smallest half width Q16 / half height mV)
        self.q_hist = np.zeros(Q_HIST_BINS, np.int64)
        self.q_hist_n = 0
        self.rw_n = self.rw_sum = self.rw_max = self.rw_nr = 0   # fw 0.4.17: the recessive bit width starts again (rw_nr fw 0.4.19)
        self.rw_min = 0xFFFFFFFF
        # fw 0.4.19: the no-signal gate, the line statistics and the event log start again
        self.ns_run = self.ns_closed = self.ns_seen = 0
        self.ln = [_LnAcc(), _LnAcc()]       # [recessive, dominant]
        self.ln_swap = 0
        self.ev_t0: int | None = None
        self.ev_ring: list[EyeEvent] = []    # newest first
        self.ev_total = self.ev_first_ms = self.ev_last_ms = self.ev_now_ms = 0
        self.wr: dict[str, Any] | None = None   # the worst capture's raw record
        self.q_prev = [0] * QM_N
        self.q = EyeQuality()
        self.refl_sw = self.refl_lo = self.refl_k = 0
        self.refl_n = [0, 0]
        self.refl_h = np.zeros((2, REFL_W, REFL_BINS), np.int64)
        self.seq += 1
        if self.state == ST_DONE:
            self.state = ST_RUNNING

    # one capture -------------------------------------------------------------------------------------------------------

    def add_capture(self, ch1: np.ndarray, ch2: np.ndarray, sample_ps: int, lut1: np.ndarray,
                    lut2: np.ndarray) -> int:
        c = self.cfg
        if self.state != ST_RUNNING:
            return 0
        if self.ev_t0 is None:
            self.ev_t0 = self.now_ms   # fw 0.4.19: the event log's zero: the first capture after the counters were cleared
        ch1 = np.asarray(ch1, dtype=np.int64)[:MAX_SAMPLES]
        ch2 = np.asarray(ch2, dtype=np.int64)[:MAX_SAMPLES]
        n = len(ch1)
        g = self.rec_guard if n >= self.rec_guard + 2 else 0   # fw 0.4.15: the record-start guard
        self._rg = g
        lut1 = np.asarray(lut1, dtype=np.int64)
        lut2 = np.asarray(lut2, dtype=np.int64)
        tn = bit_q16(c.nominal_bps, sample_ps)
        td = bit_q16(c.data_bps, sample_ps) if c.data_bps > c.nominal_bps else 0
        tshow = td if (c.phase == PHASE_DATA and td) else tn
        self._g = mask_geo(c)
        self._warn = 0
        if tshow < (FEW_SPU << 16):
            self._warn |= W_FEW_SPU

        a, la = (ch2, lut2) if c.probe == PROBE_CH2 else (ch1, lut1)
        clip = bool(np.any((a[g:] == 0) | (a[g:] == 255)))
        v = la[a]
        if c.probe == PROBE_DIFF:
            clip = clip or bool(np.any((ch2[g:] == 0) | (ch2[g:] == 255)))
            v = v - lut2[ch2]
        self.work = np.clip(v, -32768, 32767)
        if clip:
            self._warn |= W_CLIPPED

        # canfd-render auto setup: measure first, so a capture that finds the levels is folded with them
        # (P3: MEASURING with LEVELS is the data rate's turn, after the edges)
        if c.auto_status & (AUTO_MEASURING | AUTO_LEVELS) == AUTO_MEASURING:
            self._auto_measure(ch2 if c.probe == PROBE_CH2 else ch1)
            c = self.cfg
        self.captures += 1
        self.seq += 1
        self.sample_ps = sample_ps
        self.t_shown = tshow
        self._cap_uis = 0
        self._cap_hits = 0
        self._cap_scale = EV_SCALE_START   # fw 0.4.19: this capture's smallest mask scale (permille), capped at twice the mask
        self._folded = 0

        et, ep, overflow = edges(self.work[g:], c.threshold_mv, c.hysteresis_mv)
        et = et + (g << 16)      # fw 0.4.15: back onto the record's axis
        m = len(et)
        self.nedges = m
        self._et = [int(x) for x in et]
        self._use = [0] * m
        self._k1 = [0] * m             # fw 0.4.19: this edge ends a one-bit recessive run (the run's bit recovery)
        self._ep = [int(x) for x in ep]
        self._n = n
        self._tn, self._td = tn, td
        self._rw_ack: list[int] = []   # fw 0.4.17: the edges the ACK filter dropped in this capture (Q16 samples)
        self._rw_ack_over = False
        if overflow:
            self._warn |= W_OVERFLOW
        if m < 2:
            self.noedge_run += 1
            if not self.wfm_tested or self.noedge_run >= NOEDGE_CAPS:
                self._warn |= W_NO_EDGES
        else:
            self.noedge_run = 0

        if m and tn:
            idle = IDLE_BITS * tn
            self._cls = [classify(self._et[i + 1] - self._et[i], tn, td) for i in range(m - 1)] + [C_NEITHER]
            j0 = 0
            while j0 < m:
                j1 = j0
                while j1 + 1 < m and self._et[j1 + 1] - self._et[j1] <= idle:
                    j1 += 1
                started = j0 > 0 or self._et[j0] - (g << 16) > idle
                ended = j1 < m - 1 or (n << 16) - self._et[j1] > idle
                self._segment(j0, j1, started, ended)
                j0 = j1 + 1

        if self._cap_uis:
            self.wfm_tested += 1
            if self._cap_hits:
                self.wfm_failed += 1
        if self.wfm_tested:
            if c.criterion == CRIT_WAVEFORMS:
                fail = self.wfm_failed > c.fail_limit
            else:
                fail = self.mask_hits + self.limit_hits > c.fail_limit
            self.verdict = V_FAIL if fail else V_PASS
            if (fail and c.flags & FLAG_STOP_ON_FAIL) or (c.test_waveforms and self.wfm_tested >= c.test_waveforms):
                self.state = ST_DONE
        self.warn = self._warn
        self._refl_add(et, ep, n, sample_ps)
        self._auto_rate_step(et, sample_ps)
        self._level_watch(ch2 if c.probe == PROBE_CH2 else ch1)
        self._rate_watch(et, sample_ps)
        self._quality_hold()
        self._recw_add(g, n)
        self._ns_step(m, g, n)
        self._lines_add(ch1, ch2, lut1, lut2, g, n)
        self._events_step(ch1, ch2, g, n)
        self.quality_update()
        return self._folded

    def _auto_measure(self, tc: np.ndarray) -> None:
        """auto_measure: the probe's mV (16 mV bins from AUTO_LO_MV) and the trigger channel's codes; on two levels the
        configuration takes them and the map and counters start again."""
        g = self._rg   # fw 0.4.15: the record-start guard
        b = self.work[g:] - AUTO_LO_MV
        b = b[(b >= 0) & (b < AUTO_BINS * 16)] >> 4
        hv = np.bincount(b, minlength=AUTO_BINS)
        hc = np.bincount(np.asarray(tc, np.int64)[g:], minlength=256)
        self.auto_caps += 1
        st, nc = 0, None
        lv = two_levels(hv, AUTO_BINS, (AUTO_MIN_SEP_MV + 15) // 16)
        if lv:
            st, nc = auto_levels(self.cfg, lv[0] + AUTO_LO_MV, lv[1] + AUTO_LO_MV)
        if st and nc is not None:
            # P3: MEASURING stays (with LEVELS) while the data rate is read from the edges that follow
            nc.auto_status = (self.cfg.auto_status & ~AUTO_NO_SIGNAL) | AUTO_MEASURING | st
            tl = two_levels(hc, 256, AUTO_MIN_SEP_CODES)
            if tl:
                self.auto_trig_code = div_round(tl[0] + tl[1] - 16, 32)
                self.auto_trig_new = 1
                nc.auto_status |= AUTO_TRIGGER
            self.cfg = nc
            self.clear_map()
            self.clear_counts()
            self.lvl_lo, self.lvl_hi = lv[0] + AUTO_LO_MV, lv[1] + AUTO_LO_MV    # fw 0.4.13: what the quality calls Dom / Rec
            self.lvl_ok, self.lvl_probe = 1, nc.probe
            return
        if self.auto_caps >= AUTO_NOSIG_CAPS:
            self.cfg.auto_status |= AUTO_NO_SIGNAL
        if self.auto_caps >= AUTO_GIVEUP:
            self.cfg.auto_status &= ~AUTO_MEASURING

    def _auto_rate_step(self, et: np.ndarray, sample_ps: int) -> None:
        """auto_rate_step: after a capture while the rate is measured (MEASURING with LEVELS) its edge intervals into the
        estimate and the decision. A rate that differs from the configured one replaces it and the map and counters start
        again; one set by hand is kept and the difference is the failure."""
        c = self.cfg
        st = c.auto_status
        if st & (AUTO_MEASURING | AUTO_LEVELS) != AUTO_MEASURING | AUTO_LEVELS:
            return
        rate_add(self.rate, et, sample_ps, c.nominal_bps)
        self.rate_caps += 1
        r, bps, _err = rate_pick(self.rate, c.nominal_bps)
        why = RATE_WHY_NONE
        if r < 0:
            why = RATE_WHY_SNAP
        elif r > 0:
            if bps == c.data_bps:
                c.auto_status = st & ~AUTO_MEASURING   # the configured rate is the bus's
                if _auto_phase(c):
                    self.clear_map()
                    self.clear_counts()
                return
            nc = dataclasses.replace(c, data_bps=bps, auto_status=st & ~AUTO_MEASURING)
            preset_follow(nc, c.nominal_bps, c.data_bps)   # the rate's preset, the same path as a rate change
            if not c.rate_hand:
                _auto_phase(nc)    # only a rate Auto setup wrote is confirmed by the bus
            if c.rate_hand:
                why = RATE_WHY_HAND
            elif nc.check() is not None:
                why = RATE_WHY_SNAP
            else:
                self.cfg = nc
                self.clear_map()
                self.clear_counts()
                return
        elif self.rate.total >= RATE_MAX_N:
            why = RATE_WHY_SNAP
        elif self.rate_caps >= RATE_GIVEUP:
            why = RATE_WHY_SNAP if self.rate.total >= RATE_MIN_N else RATE_WHY_FEW
        else:
            return
        c.auto_status = (st & ~AUTO_MEASURING) | AUTO_RATE_FAIL
        self.rate_why = why

    def _level_watch(self, tc: np.ndarray) -> None:
        """level_watch (fw 0.4.12): after the first decision the bus levels are read again from a capture's histogram; levels
        that stay different (3 windows in a row) are measured again as at the start (eye_auto_levels: threshold, band, mask,
        trigger and, unless by hand, range; map and counters cleared)."""
        c = self.cfg
        st = c.auto_status
        if (st & (AUTO_MEASURING | AUTO_LEVELS)) != AUTO_LEVELS or c.flags & FLAG_AUTO_OFF:
            return
        if self.lvw_cool:
            self.lvw_cool -= 1
            return
        if self.captures % LVWATCH_EVERY:
            return
        g = self._rg   # fw 0.4.15: the record-start guard
        b = self.work[g:] - AUTO_LO_MV
        b = b[(b >= 0) & (b < AUTO_BINS * 16)] >> 4
        hv = np.bincount(b, minlength=AUTO_BINS)
        lv = two_levels(hv, AUTO_BINS, (AUTO_MIN_SEP_MV + 15) // 16)
        if not lv:
            self.lvw_n = 0
            return
        lo, hi = lv[0] + AUTO_LO_MV, lv[1] + AUTO_LO_MV
        rlo = c.threshold_mv - 5 * c.hysteresis_mv
        rhi = c.threshold_mv + 5 * c.hysteresis_mv
        tol = max(div_round((rhi - rlo) * LVWATCH_PCT, 100), LVWATCH_MIN_MV)
        if max(abs(lo - rlo), abs(hi - rhi)) <= tol:
            self.lvw_n = 0
            self.lvl_lo, self.lvl_hi, self.lvl_ok, self.lvl_probe = lo, hi, 1, c.probe   # fw 0.4.13: the levels shown follow
            return
        if self.lvw_n:
            mlo, mhi = int(self.lvw_lo / self.lvw_n), int(self.lvw_hi / self.lvw_n)   # C division truncates toward 0
            if abs(lo - mlo) > tol or abs(hi - mhi) > tol:
                self.lvw_n = 0
        if not self.lvw_n:
            self.lvw_lo = self.lvw_hi = 0
        self.lvw_n += 1
        self.lvw_lo += lo
        self.lvw_hi += hi
        if self.lvw_n < LVWATCH_CONFIRM:
            return
        lo, hi = int(self.lvw_lo / self.lvw_n), int(self.lvw_hi / self.lvw_n)
        self.lvw_n = 0
        lvl = (lo, hi)
        ns, nc = auto_levels(c, lo, hi)
        if not ns or nc is None:
            return
        nc.auto_status = (st & ~(AUTO_MASK_WARN | AUTO_NO_SIGNAL)) | ns
        hc = np.bincount(np.asarray(tc, np.int64)[g:], minlength=256)
        tl = two_levels(hc, 256, AUTO_MIN_SEP_CODES)
        if tl:
            self.auto_trig_code = div_round(tl[0] + tl[1] - 16, 32)
            self.auto_trig_new = 1
            nc.auto_status |= AUTO_TRIGGER
        self.cfg = nc
        self.clear_map()
        self.clear_counts()
        self.lvl_lo, self.lvl_hi, self.lvl_ok, self.lvl_probe = lvl[0], lvl[1], 1, nc.probe
        if not st & AUTO_RATE_FAIL:
            self.rate_why = RATE_WHY_RELV      # (a failed rate keeps its own words)
        self.lvw_cool = LVWATCH_COOL
        self.relv += 1

    def _rate_watch(self, et: np.ndarray, sample_ps: int) -> None:
        """rate_watch (fw 0.4.9): after the first decision the bus is watched; a bus that changes its data rate afterwards
        is read again (a rate not set by hand replaces the configured one, map and counters start again; one set by hand
        is kept and flagged)."""
        c = self.cfg
        st = c.auto_status
        if ((st & (AUTO_MEASURING | AUTO_LEVELS)) != AUTO_LEVELS or c.flags & FLAG_AUTO_OFF
                or c.data_bps <= c.nominal_bps):
            return
        if self.watch_cool:
            self.watch_cool -= 1
            return
        if self.captures % WATCH_EVERY:
            return
        rate_add(self.watch, et, sample_ps, c.nominal_bps)
        self.watch_caps += 1
        r, bps, _err = rate_pick(self.watch, c.nominal_bps)
        if r == 0:
            if self.watch.total >= RATE_MAX_N or self.watch_caps >= RATE_GIVEUP:
                self.watch = RateAcc()
                self.watch_caps = self.watch_miss = 0
            return
        self.watch = RateAcc()
        self.watch_caps = 0
        if r < 0 or bps == c.data_bps:
            self.watch_miss = 0
            if r > 0 and st & AUTO_RATE_FAIL:
                c.auto_status = st & ~AUTO_RATE_FAIL
                self.rate_why = RATE_WHY_NONE
            return
        self.watch_miss += 1
        if self.watch_miss < WATCH_CONFIRM:
            return
        self.watch_miss = 0
        if c.rate_hand:
            c.auto_status = st | AUTO_RATE_FAIL      # a rate chosen by hand is kept: only said
            self.rate_why = RATE_WHY_HAND
            return
        nc = dataclasses.replace(c, data_bps=bps, auto_status=st & ~(AUTO_MEASURING | AUTO_RATE_FAIL))
        preset_follow(nc, c.nominal_bps, c.data_bps)
        _auto_phase(nc)
        if nc.check() is not None:
            return
        self.cfg = nc
        self.clear_map()
        self.clear_counts()
        self.rate_why = RATE_WHY_REEST
        self.watch_cool = WATCH_COOL
        self.reest += 1

    # signal quality (fw 0.4.13) -----------------------------------------------------------------------------------------

    def _shown_bps(self) -> int:
        c = self.cfg
        return c.data_bps if (c.phase == PHASE_DATA and c.data_bps > c.nominal_bps) else c.nominal_bps

    def qcrit(self, metric: int) -> tuple[int, int]:
        """eye_qcrit_get: the pair set by hand or the table's for the rate shown."""
        if self.q_hand >> metric & 1:
            return self.q_crit[metric][0], self.q_crit[metric][1]
        return qcrit_default(metric, self._shown_bps())

    def qcrit_set(self, metric: int, good: int, warn: int) -> None:
        self.q_crit[metric] = [good, warn]
        self.q_hand |= 1 << metric

    def qcrit_defaults(self) -> None:
        self.q_hand = 0
        self.q_crit = [[0, 0] for _ in range(QM_N)]

    def quality_set(self, mask: int, overlay: int = 0, metric: int = 0, good: int = 0, warn: int = 0,
                    filt: int = 1) -> None:
        """pc_hal_eye_quality_set (the caller checked the values with ``quality_set_error``): the criteria back to the
        table, one criterion by hand, the overlay, the ACK edge filter - in that order; a criterion change is judged again
        at once; a filter change clears the map and the counters (what was folded with the other setting must not mix)."""
        if mask & QS_DEFAULTS:
            self.qcrit_defaults()
        if mask & QS_CRITERION:
            self.qcrit_set(metric, good, warn)
        if mask & QS_OVERLAY:
            self.q_overlay = min(int(overlay), 2)   # 1.42: 0 off, 1 page 1, 2 page 2 (Install check)
        if mask & QS_FILTER and (1 if filt else 0) != self.ack_filter:
            self.ack_filter = 1 if filt else 0
            self.clear_map()
            self.clear_counts()
        if mask & (QS_DEFAULTS | QS_CRITERION | QS_FILTER):
            self.quality_update()

    def _quality_hold(self) -> None:
        """quality_hold: a clip warning keeps the gate shut for Q_GATE_HOLD captures; the rate-fit warning counts the captures
        in a row that have it (Q_GATE_RATE_N in a row shut the gate: one odd run of a good bus is no mismatch)."""
        if self.warn & W_CLIPPED:
            self.q_hold[0] = Q_GATE_HOLD
        elif self.q_hold[0]:
            self.q_hold[0] -= 1
        self.q_hold[1] = min(self.q_hold[1] + 1, 255) if self.warn & W_RATE else 0

    def _quality_gate(self) -> int:
        """quality_gate: the validity gate (QG_*): the order is the order of the reasons a person would fix first."""
        c = self.cfg
        data_view = c.phase == PHASE_DATA and c.data_bps > c.nominal_bps
        if self.ns_closed:
            return QG_NOSIG   # fw 0.4.19: nothing to judge: first, whatever else the setup says
        if c.auto_status & (AUTO_MEASURING | AUTO_LEVELS) == AUTO_MEASURING:
            return QG_AUTO
        if self.watch_cool or self.lvw_cool:
            return QG_COOL
        if self.q_hold[0]:
            return QG_CLIP
        if data_view and c.auto_status & AUTO_RATE_FAIL:
            return QG_NODATA if self.rate_why == RATE_WHY_FEW else QG_RATE
        if self.q_hold[1] >= Q_GATE_RATE_N:
            return QG_RATE
        if self.wfm_tested < Q_GATE_WFM or self.tie_n < Q_MIN_TIE_N:
            return QG_FEW
        return QG_OK

    # fw 0.4.19: no signal, line levels, events, hints --------------------------------------------------------------------

    def _ns_step(self, m: int, g: int, n: int) -> None:
        """ns_step: the no-signal gate. A capture has a signal when it holds at least 2 edges and its excursion (max - min of the probe's mV, the
        guard samples left out) reaches the swing floor; NS_CLOSE captures without one in a row shut the gate, the first with one opens it.
        ``_ns_edge`` flags the capture that shut it after a signal was seen (an event)."""
        v = self.work[g:n]
        floor = NS_SWING_DIFF_MV if self.cfg.probe == PROBE_DIFF else NS_SWING_SE_MV
        sig = m >= 2 and len(v) > 0 and int(v.max()) - int(v.min()) >= floor
        self._ns_edge = 0
        if sig:
            self.ns_run, self.ns_seen, self.ns_closed = 0, 1, 0
            return
        self.ns_run = min(self.ns_run + 1, 255)
        if self.ns_run >= NS_CLOSE and not self.ns_closed:
            self.ns_closed = 1
            self._ns_edge = int(bool(self.ns_seen))

    def _lines_add(self, ch1: np.ndarray, ch2: np.ndarray, lut1: np.ndarray, lut2: np.ndarray, g: int, n: int) -> None:
        """lines_add: CAN_H (CH1) and CAN_L (CH2) in mV and the common mode, per state of VDiff (differential probe only). A run of samples in one
        state (dominant >= LN_DOM_MV, recessive within LN_REC_LO_MV .. LN_REC_HI_MV, swapped <= LN_NEG_MV) counts without a guard of a quarter
        bit (at least LN_GUARD_MIN samples) at either end, which leaves the edges and the ringing after them out; a sample at an ADC end
        code (0 / 255) on either channel is left out too. The statistics are the sum, the extremes and a histogram of 20 mV bins; this
        capture's sums are kept for the event log (``_ln_cap``)."""
        self._ln_cap = [[0, 0, 0, 0], [0, 0, 0, 0]]
        bps = self._shown_bps()
        if self.cfg.probe != PROBE_DIFF or not bps or not self.sample_ps or n < g + 2:
            return
        ui_ps = div_round(10 ** 12, bps)
        w = max(LN_GUARD_MIN, (ui_ps // 4) // self.sample_ps)
        v = self.work[g:n]
        st = np.zeros(len(v), np.int8)
        st[v >= LN_DOM_MV] = 1
        st[(v <= LN_REC_HI_MV) & (v >= LN_REC_LO_MV)] = 2
        st[v <= LN_NEG_MV] = 3
        cut = np.flatnonzero(np.diff(st)) + 1
        starts = np.concatenate(([0], cut))
        ends = np.concatenate((cut, [len(v)]))
        keep = [np.zeros(len(v) + 1, np.int64) for _ in range(4)]
        for a, b in zip(starts.tolist(), ends.tolist()):
            k = int(st[a])
            if k and b - a > 2 * w:
                keep[k][a + w] += 1
                keep[k][b - w] -= 1
        ca, cb = np.asarray(ch1)[g:n], np.asarray(ch2)[g:n]
        ok = ~((ca == 0) | (ca == 255) | (cb == 0) | (cb == 255))
        h = np.asarray(lut1, np.int64)[ca]
        l = np.asarray(lut2, np.int64)[cb]
        sm = np.cumsum(keep[3])[:-1] > 0
        self.ln_swap += int(sm.sum())
        for k, idx in ((1, LN_ST_DOM_IDX), (2, LN_ST_REC_IDX)):
            sel = (np.cumsum(keep[k])[:-1] > 0) & ok
            if not sel.any():
                continue
            hh, ll = h[sel], l[sel]
            ss = hh + ll
            a = self.ln[idx]
            a.n += len(hh)
            a.sh += int(hh.sum())
            a.sl += int(ll.sum())
            a.ss += int(ss.sum())
            a.hmin, a.hmax = min(a.hmin, int(hh.min())), max(a.hmax, int(hh.max()))
            a.lmin, a.lmax = min(a.lmin, int(ll.min())), max(a.lmax, int(ll.max()))
            a.smin, a.smax = min(a.smin, int(ss.min())), max(a.smax, int(ss.max()))
            a.hh += np.bincount(np.clip(hh // LN_BIN_MV, 0, LN_BINS - 1), minlength=LN_BINS)
            a.hl += np.bincount(np.clip(ll // LN_BIN_MV, 0, LN_BINS - 1), minlength=LN_BINS)
            a.hs += np.bincount(np.clip(ss // (2 * LN_BIN_MV), 0, LN_BINS - 1), minlength=LN_BINS)
            c = self._ln_cap[idx]
            c[0], c[1], c[2], c[3] = len(hh), int(hh.sum()), int(ll.sum()), int(ss.sum())

    def _events_step(self, ch1: np.ndarray, ch2: np.ndarray, g: int, n: int) -> None:
        """events_step: log this capture when it holds mask hits, shut the no-signal gate after a signal was seen, or moved the dominant
        differential / a common mode by EV_STEP_MV or more from the reference (everything before it; needs EV_REF_N reference and EV_CAP_N
        own settled samples). Only while the gate is ok or still collecting (a hit during Auto setup, a re-measure, a clip or a wrong rate is
        not a bus event). The ring keeps EV_N, newest first; the worst capture (most hits) keeps its raw record. Information only."""
        if self.ev_t0 is None:
            self.ev_t0 = self.now_ms   # (the capture's own Auto setup may have cleared the counters after the first look)
        gate = self._quality_gate()
        log_ok = gate in (QG_OK, QG_FEW)
        kind = EV_HITS if log_ok and self._cap_hits else 0
        if self._ns_edge:
            kind |= EV_NOSIG
        cap = self._ln_cap
        dom, rec = cap[LN_ST_DOM_IDX], cap[LN_ST_REC_IDX]
        dv, rv = dom[0] >= EV_CAP_N, rec[0] >= EV_CAP_N
        dd_c = div_round(dom[1] - dom[2], dom[0]) if dv else 0
        rd_c = div_round(rec[1] - rec[2], rec[0]) if rv else 0
        dc_c = div_round(dom[3], 2 * dom[0]) if dv else 0
        rc_c = div_round(rec[3], 2 * rec[0]) if rv else 0
        if log_ok:
            for idx, c_, (cd, cc) in ((LN_ST_DOM_IDX, dom, (dd_c, dc_c)), (LN_ST_REC_IDX, rec, (rd_c, rc_c))):
                a = self.ln[idx]
                rn = a.n - c_[0]
                if c_[0] >= EV_CAP_N and rn >= EV_REF_N:
                    rd = div_round((a.sh - c_[1]) - (a.sl - c_[2]), rn)
                    rc = div_round(a.ss - c_[3], 2 * rn)
                    if abs(cd - rd) >= EV_STEP_MV or abs(cc - rc) >= EV_STEP_MV:
                        kind |= EV_LEVEL
        if kind:
            valid = 0
            margin = 0
            if self.cfg.mask_shape != MASK_OFF and self._cap_uis:
                valid |= EV_V_MARGIN
                margin = div_round(self._cap_scale - 1000, 10)
            cm = 0
            if dv:
                valid |= EV_V_DOM | EV_V_CM
                cm = dc_c
            if rv:
                valid |= EV_V_REC
                if not dv:
                    valid |= EV_V_CM
                    cm = rc_c
            self.ev_now_ms = (self.now_ms - self.ev_t0) & 0xFFFFFFFF
            self.ev_ring.insert(0, EyeEvent(self.ev_now_ms, self.captures, self._cap_hits, margin, dd_c, rd_c, cm, kind, valid))
            del self.ev_ring[EV_N:]
            if not self.ev_total:
                self.ev_first_ms = self.ev_now_ms
            self.ev_last_ms = self.ev_now_ms
            self.ev_total += 1
        self.ev_now_ms = (self.now_ms - self.ev_t0) & 0xFFFFFFFF
        if log_ok and self._cap_hits and (self.wr is None or self._cap_hits > self.wr["hits"]):
            self.wr = {"hits": self._cap_hits, "capture": self.captures, "ps": self.sample_ps, "t_ms": self.ev_now_ms,
                       "ch1": np.array(ch1[:n], np.uint8), "ch2": np.array(ch2[:n], np.uint8)}

    def _ln_pct(self, h: np.ndarray, n: int, pct: int) -> int:
        """The pct-th percentile of a 20 mV histogram: the centre of the first bin where the count reaches pct % of n."""
        cum = np.cumsum(h)
        b = int(np.argmax(cum * 100 >= n * pct))
        return b * LN_BIN_MV + LN_BIN_MV // 2

    def _lines_fill(self, q: EyeQuality) -> None:
        """lines_fill: the quality body's line levels (information only): the state, per state the mean / min / max / p5 / p95 of CAN_H, CAN_L
        and the common mode, and which means lie outside the ISO 11898-2:2016 ranges (LN_TOL_MV tolerance)."""
        q.ln_state, q.ln_reason, q.ln_valid, q.ln_out = LN_ST_COLLECT, LN_R_FEW, 0, 0
        q.ln_n = [self.ln[0].n, self.ln[1].n]
        q.ln_swap = self.ln_swap
        q.ln = [[0] * 15, [0] * 15]
        if self.cfg.probe != PROBE_DIFF:
            q.ln_state, q.ln_reason = LN_ST_NA, LN_R_SINGLE
            return
        for idx in (0, 1):
            a = self.ln[idx]
            if a.n < LN_MIN_N:
                continue
            q.ln_valid |= 1 << idx
            row = q.ln[idx]
            for j, (sm, mn, mx, hist, den) in enumerate(((a.sh, a.hmin, a.hmax, a.hh, 1), (a.sl, a.lmin, a.lmax, a.hl, 1),
                                                         (a.ss, a.smin, a.smax, a.hs, 2))):
                row[5 * j:5 * j + 5] = [div_round(sm, a.n * den), div_round(mn, den), div_round(mx, den),
                                        self._ln_pct(hist, a.n, 5), self._ln_pct(hist, a.n, 95)]
        if q.ln_valid:
            q.ln_state, q.ln_reason = LN_ST_OK, LN_R_NONE
        out = 0
        t = LN_TOL_MV
        if q.ln_valid & LN_V_REC:
            r = q.ln[0]
            out |= LN_OUT_H_REC if not LN_ISO_REC[0] - t <= r[0] <= LN_ISO_REC[1] + t else 0
            out |= LN_OUT_L_REC if not LN_ISO_REC[0] - t <= r[5] <= LN_ISO_REC[1] + t else 0
        if q.ln_valid & LN_V_DOM:
            r = q.ln[1]
            out |= LN_OUT_H_DOM if not LN_ISO_HDOM[0] - t <= r[0] <= LN_ISO_HDOM[1] + t else 0
            out |= LN_OUT_L_DOM if not LN_ISO_LDOM[0] - t <= r[5] <= LN_ISO_LDOM[1] + t else 0
        q.ln_out = out

    def _events_fill(self, q: EyeQuality) -> None:
        q.ev_total, q.ev_first_ms, q.ev_last_ms, q.ev_now_ms = self.ev_total, self.ev_first_ms, self.ev_last_ms, self.ev_now_ms
        q.events = [dataclasses.replace(e) for e in self.ev_ring]
        w = self.wr
        q.wr_valid = int(w is not None)
        q.wr_samples = len(w["ch1"]) if w else 0
        q.wr_hits, q.wr_capture, q.wr_ps, q.wr_t_ms = (w["hits"], w["capture"], w["ps"], w["t_ms"]) if w else (0, 0, 0, 0)

    def _recw_add(self, g: int, n: int) -> None:
        """recw_add: the recessive bit width (eye_core.c; plan sections 22 and 24), information only. Which recessive runs are single bits is
        told by the engine's bit recovery (fw 0.4.19): a falling edge and the rising edge next to it, both on the run's grid (``use``), one bit
        apart (``_k1``, set by ``_run``), independent of the measured width. Around such a pair the width is VDiff from the falling crossing of
        RW_LO_MV (after it was at or above RW_HI_MV: armed) to the next rising crossing of RW_HI_MV, both interpolated linearly in Q16
        samples with integer arithmetic, searched from half a bit before the falling edge to the rising edge (and half a bit past it). A pulse whose VDiff never fell to RW_LO_MV
        is counted in ``rw_nr`` (did not reach recessive) and has no width. A pulse that touches an edge the ACK filter dropped in this
        capture is not counted. Differential probe only. Every capture adds its pulses; the validity gate decides what is shown."""
        c = self.cfg
        bps = self._shown_bps()
        if c.probe != PROBE_DIFF or not bps or not self.sample_ps or n < g + 2 or self._rw_ack_over:
            return
        margin = (RW_ACK_MARGIN_PS << 16) // self.sample_ps
        v = self.work
        e, ep, use, k1 = self._et, self._ep, self._use, self._k1
        half = self.t_shown >> 1
        sps = self.sample_ps
        lo, hi = RW_LO_MV, RW_HI_MV
        for j in range(1, len(e)):
            if not (k1[j] and use[j] and use[j - 1] and ep[j] == 1 and ep[j - 1] == 0):
                continue
            ts, te = e[j - 1], e[j]
            # not reached: the lowest sample between the two edges stays above RW_LO_MV
            sa, sb = max((ts + 65535) >> 16, g), min(te >> 16, n - 1)
            if sa <= sb and int(v[sa:sb + 1].min()) > lo:
                self.rw_nr += 1
                continue
            a0 = max((ts - half) >> 16, g)
            a1 = min((te >> 16) + 1, n - 1)        # the falling crossing of 0.5 V comes before the rising edge's threshold crossing
            f = None
            armed = int(v[a0]) >= hi
            for k in range(a0 + 1, a1 + 1):
                if armed and v[k - 1] > lo >= v[k]:
                    a, b = int(v[k - 1]), int(v[k])
                    f = ((k - 1) << 16) + (((a - lo) << 16) // (a - b))
                    break
                if v[k] >= hi:
                    armed = True
            if f is None:
                continue
            kf = f >> 16
            a2 = min(((te + half) >> 16) + 1, n - 1)
            r = None
            for k in range(kf + 1, a2 + 1):
                if v[k - 1] < hi <= v[k]:
                    a, b = int(v[k - 1]), int(v[k])
                    r = ((k - 1) << 16) + (((hi - a) << 16) // (b - a))
                    break
            if r is None:
                continue
            w = (((r - f) * sps) + 32768) >> 16
            if any(t + margin >= f and t <= r + margin for t in self._rw_ack):
                continue
            self.rw_n += 1
            self.rw_sum += w
            self.rw_min = min(self.rw_min, w)
            self.rw_max = max(self.rw_max, w)

    def _recw_fill(self, q: EyeQuality) -> None:
        """recw_fill: the quality body's recessive bit width: the state and why, the numbers, the ISO table of the shown rate and the
        comparison of the mean and of the smallest / largest pulse with it (q.gate must be current)."""
        c = self.cfg
        bps = self._shown_bps()
        q.rw_state, q.rw_reason, q.rw_table, q.rw_cmp = RW_ST_COLLECT, RW_R_NONE, RW_T_NONE, 0
        q.rw_n = q.rw_min_ps = q.rw_mean_ps = q.rw_max_ps = q.rw_lo_ns = q.rw_hi_ns = 0
        q.rw_ui_ps = div_round(10 ** 12, bps) if bps else 0
        if c.probe != PROBE_DIFF:
            q.rw_state, q.rw_reason = RW_ST_NA, RW_R_SINGLE
            return
        q.rw_n = self.rw_n
        if self.rw_n:
            q.rw_min_ps, q.rw_max_ps = self.rw_min, self.rw_max
            q.rw_mean_ps = (self.rw_sum + self.rw_n // 2) // self.rw_n
        for tab, (_num, lo, hi, nom) in RW_TABLES.items():
            if nom - nom // 100 * RW_TOL_PCT <= bps <= nom + nom // 100 * RW_TOL_PCT:
                q.rw_table, q.rw_lo_ns, q.rw_hi_ns = tab, lo, hi
        if q.rw_table and self.rw_n:
            lo, hi = q.rw_lo_ns * 1000, q.rw_hi_ns * 1000
            if lo <= q.rw_mean_ps <= hi:
                q.rw_cmp |= RW_C_MEAN
            if q.rw_min_ps >= lo and q.rw_max_ps <= hi:
                q.rw_cmp |= RW_C_RANGE
        if q.gate != QG_OK:
            q.rw_state = RW_ST_COLLECT if q.gate in (QG_FEW, QG_AUTO, QG_COOL) else RW_ST_NA
            q.rw_reason = RW_R_GATE
        elif self.rw_n < RW_MIN_N:
            q.rw_reason = RW_R_FEW
        else:
            q.rw_state = RW_ST_OK

    def quality_update(self) -> None:
        """eye_quality_update (after every capture): the four metrics judged against the criteria in force, a hysteresis
        against each one's last grade, the worst of them, the metric that decides."""
        c, r = self.cfg, self.result()
        q = EyeQuality(scale_pm=self.q_scale_pm)
        q.ref = int(bool(c.flags & FLAG_MASK_REL))
        q.hand = self.q_hand
        q.dom_low = int(c.probe == PROBE_CH2)
        q.wfm_tested, q.wfm_failed = self.wfm_tested, self.wfm_failed
        for m in range(QM_N):
            q.good[m], q.warn[m] = self.qcrit(m)
        swing = self.lvl_hi - self.lvl_lo if self.lvl_ok and self.lvl_probe == c.probe else 0
        if swing > 0:
            q.valid |= QV_LEVELS
            q.dom_mv, q.rec_mv = (self.lvl_lo, self.lvl_hi) if q.dom_low else (self.lvl_hi, self.lvl_lo)
            if c.probe == PROBE_DIFF:
                q.dom_range = QD_BELOW if q.dom_mv < Q_DOM_LO_MV else QD_ABOVE if q.dom_mv > Q_DOM_HI_MV else QD_INSIDE
        val = [0] * QM_N
        if self.wfm_tested:
            if c.mask_shape != MASK_OFF:
                q.valid |= QV_MARGIN
                q.margin_pct = div_round(self.q_scale_pm - 1000, 10)
                val[QM_MARGIN] = q.margin_pct
                self._ref_values(q, mask_geo(c))
            q.valid |= QV_WIDTH
            q.width_pm = r.eye_width_pm if r.sp_lo_pm != PM_NONE else 0
            val[QM_WIDTH] = q.width_pm
            if r.eye_height_mv != HEIGHT_NONE and swing > 0:
                q.valid |= QV_HEIGHT
                q.height_mv = r.eye_height_mv
                q.height_pm = div_round(r.eye_height_mv * 1000, swing)
                val[QM_HEIGHT] = q.height_pm
            elif r.eye_height_mv != HEIGHT_NONE:
                q.height_mv = r.eye_height_mv
            if self.tie_n >= Q_MIN_TIE_N and r.ui_ps:
                q.valid |= QV_TIE
                q.tie_pp_ps = r.tie_pp_ps
                q.tie_pp_pm = div_round(r.tie_pp_ps * 1000, r.ui_ps)
                val[QM_TIE] = q.tie_pp_pm
        worst = Q_NONE
        for m in range(QM_N):
            g = Q_NONE
            if q.valid >> m & 1:
                h = QCRIT[m][3]
                g = (qgrade(-val[m], -q.good[m], -q.warn[m], h, self.q_prev[m]) if m == QM_TIE
                     else qgrade(val[m], q.good[m], q.warn[m], h, self.q_prev[m]))
            q.mgrade[m] = self.q_prev[m] = g
            worst = max(worst, g)
        q.grade = worst
        if worst:
            q.decider = q.mgrade.index(worst)
            q.provisional = int(self.wfm_tested < Q_MIN_WFM)
        # fw 0.4.14: the gate. The metrics keep their values (the hysteresis memory above went on); no grade while it is shut.
        q.gate = self._quality_gate()
        q.filter, q.ack_edges, q.ack_hits = self.ack_filter, self.ack_edges, self.ack_hits
        self._recw_fill(q)   # fw 0.4.17: information only
        if q.gate != QG_OK:
            q.grade, q.decider, q.provisional, q.mgrade = Q_NONE, 0xFF, 0, [0] * QM_N
        self.q = q

    def _refl_add(self, et: np.ndarray, ep: np.ndarray, n: int, sample_ps: int) -> None:
        """refl_add: the signal around every isolated edge into the histograms of its direction (halved when a cell would pass 255)."""
        c = self.cfg
        sw = self.lvl_hi - self.lvl_lo
        if not self.lvl_ok or self.lvl_probe != c.probe or sw < AUTO_MIN_SEP_MV or not sample_ps:
            return
        if not self.refl_sw:
            self.refl_lo, self.refl_sw = self.lvl_lo, sw
            self.refl_k = (1000 << 16) // (REFL_BIN_PM * sw)
        ahead = (REFL_AHEAD_PS << 16) // sample_ps
        behind = (REFL_BEHIND_PS << 16) // sample_ps
        m, half, cols = len(et), REFL_W // 2, np.arange(REFL_W)
        ets = [int(x) for x in et]
        for i in range(m):
            cs = (ets[i] + 32768) >> 16
            if cs < self._rg + half or cs + half > n:   # fw 0.4.15: nothing of the guarded samples in a profile
                continue
            if i + 1 < m and ets[i + 1] - ets[i] < ahead:
                continue
            if i and ets[i] - ets[i - 1] < behind:
                continue
            d = 0 if ep[i] else 1
            b = np.clip((((self.work[cs - half:cs + half] - self.refl_lo) * self.refl_k) >> 16) + REFL_LO_BINS, 0, REFL_BINS - 1)
            h = self.refl_h[d]
            if (h[cols, b] == 255).any():
                h >>= 1
            h[cols, b] += 1
            self.refl_n[d] += 1

    def _refl_median(self, d: int) -> list[int] | None:
        h = self.refl_h[d]
        total = h.sum(axis=1)
        if (total == 0).any():
            return None
        cum = np.cumsum(h, axis=1)
        b = np.argmax(2 * cum >= total[:, None], axis=1)
        cols = np.arange(REFL_W)
        cn = h[cols, b]
        prev = cum[cols, b] - cn
        p = (b - REFL_LO_BINS) * REFL_BIN_PM + (REFL_BIN_PM * (total - 2 * prev)) // (2 * cn)
        return [int(x) for x in p]

    def refl(self) -> list[EyeRefl]:
        """eye_refl_read: the edge shape of Rec -> Dom and Dom -> Rec (information only)."""
        c = self.cfg
        out = [EyeRefl(), EyeRefl()]
        bps = self._shown_bps()
        ui_ps = div_round(10 ** 12, bps) if bps else 0
        for r in out:
            r.dist_ok = int(bps <= REFL_DIST_MAX_BPS)   # fw 0.4.16: no step is detected above 2 Mb/s
        if not self.refl_sw or not self.sample_ps:
            return out
        for k in range(2):
            d = 0 if (k == 0) == (c.probe != PROBE_CH2) else 1
            out[k].n = self.refl_n[d]
            if self.refl_n[d] < REFL_MIN_N:
                continue
            p = self._refl_median(d)
            if p is None:
                continue
            if d:
                p = [1000 - x for x in p]
            _refl_analyse(p, self.sample_ps, ui_ps, out[k])
        return out

    def quality(self) -> EyeQuality:
        """eye_quality_get: the last evaluation with the criteria set by hand, the overlay and the edge shape."""
        q = dataclasses.replace(self.q, mgrade=list(self.q.mgrade), good=list(self.q.good), warn=list(self.q.warn))
        q.hand = self.q_hand
        q.overlay = self.q_overlay
        q.filter, q.ack_edges, q.ack_hits = self.ack_filter, self.ack_edges, self.ack_hits   # live, also right after a switch
        q.ref = int(bool(self.cfg.flags & FLAG_MASK_REL))
        for m in range(QM_N):
            q.good[m], q.warn[m] = self.qcrit(m)
        self._recw_fill(q)   # fw 0.4.17: live as well
        q.rw_nr = self.rw_nr
        self._lines_fill(q)  # fw 0.4.19: the line levels, the event log and the hints (the hints read the edge shape)
        self._events_fill(q)
        q.refl = self.refl()
        q.hints = install_hints(q)
        return q

    def _segment(self, j0: int, j1: int, started: bool, ended: bool) -> None:
        a = b = -1
        any_n = False
        cl = self._cls
        for j in range(j0, j1):
            if cl[j] == C_D_ONLY and j + 1 < j1 and cl[j + 1] & C_D_ONLY and a < 0:
                a = j
            if cl[j] == C_D_ONLY and j > j0 and cl[j - 1] & C_D_ONLY:
                b = j
            if cl[j] == C_N_ONLY:
                any_n = True
        if b < a:
            a = -1
        if a >= 0:
            self._region(a, b + 1, self._td, KMAX_D, PHASE_DATA, 2 if (b + 1 < j1 or ended) else 1)   # fw 0.4.14: tail
            if started:
                self._region(j0, a - 1, self._tn, KMAX_N, PHASE_NOMINAL)
            if ended:
                self._region(b + 2, j1, self._tn, KMAX_N, PHASE_NOMINAL)
        elif any_n or started or ended:
            self._region(j0, j1, self._tn, KMAX_N, PHASE_NOMINAL)

    def _region(self, r0: int, r1: int, t: int, kmax: int, phase: int, tail: int = 0) -> None:
        """region: runs of edges on a grid of t. ``tail`` (data regions only, fw 0.4.14): 1 the region is the last thing the
        record shows, 2 something follows it: its last edge is then a candidate for the ACK edge filter (``_run``)."""
        if phase != self.cfg.phase or r1 - r0 + 1 < MIN_RUN_EDGES:
            return
        e, use = self._et, self._use
        for j in range(r0, r1 + 1):
            use[j] = 0
        use[r0] = 1
        start = last = r0
        j = r0 + 1
        while j <= r1:
            found = -1
            for look in range(LOOKAHEAD):
                if j + look > r1:
                    break
                if compatible(e[j + look] - e[last], t, kmax):
                    found = j + look
                    break
            if found < 0:
                self._run(start, last, t)
                start = last = j
                use[j] = 1
                j += 1
            else:
                use[found] = 1
                last = found
                j = found + 1
        self._run(start, last, t, tail if last == r1 else 0)

    def _sync_ok(self, pol: int) -> bool:
        s = self.cfg.sync_edge
        return s == SYNC_BOTH or (s == SYNC_RISING and pol) or (s == SYNC_FALLING and not pol)

    def _fit(self, i0: int, i1: int, t: int):
        """run_fit: the constant-frequency clock of the used edges of i0..i1: (t0, tf, phi, n, k_last, last, rate_bad) or None
        (fewer than two edges that the sync setting counts). No side effect."""
        c = self.cfg
        e, ep, use = self._et, self._ep, self._use
        t0 = e[i0]
        k = n = sk = skk = st = st12 = skt12 = 0
        prev = i0
        for i in range(i0, i1 + 1):
            if not use[i]:
                continue
            if i > i0:
                k += (e[i] - e[prev] + t // 2) // t
            prev = i
            if self._sync_ok(ep[i]):
                tq = e[i] - t0
                t12 = tq >> 4
                n += 1
                sk += k
                skk += k * k
                st += tq
                st12 += t12
                skt12 += k * t12
        if n < 2:
            return None
        tf = t
        rate_bad = False
        if c.clock == CLOCK_RECOVERED:
            den = n * skk - sk * sk
            if den > 0:
                num = n * skt12 - sk * st12
                q = floor_div(num, den)
                rem = num - q * den
                tf = q * 16 + div_round(rem * 16, den)
                if abs(tf - t) * FIT_LIM_DIV > t:
                    tf = t
                    rate_bad = True
            else:
                rate_bad = True
        return t0, tf, div_round(st - tf * sk, n), n, k, prev, rate_bad

    def _ack_drop(self, i0: int, i1: int, ip: int, t: int, ack: int) -> bool:
        """ack_drop (fw 0.4.14): is the last edge i1 of a data region's last run to stay out? ack 2: something follows the
        region in the record (always out); ack 1: only when its residual from the grid of the other edges (up to the used
        edge ip before it) is over a bit / ACK_RES_DIV."""
        if ack >= 2:
            return True
        fit = self._fit(i0, ip, t)
        if fit is None:
            return False
        t0, tf, phi, _n, k_last, last, _bad = fit
        e = self._et
        kl = k_last + (e[i1] - e[last] + t // 2) // t
        return abs((e[i1] - t0) - phi - kl * tf) * ACK_RES_DIV > t

    def _run(self, i0: int, i1: int, t: int, ack: int = 0) -> None:
        """run_fold: fit a clock to the used edges of i0..i1 and fold every sample between the first and the last edge. ``ack``
        (0: not a data region's last run) 1 / 2: the last edge may be left out by the ACK edge filter (``_ack_drop``): it is
        then dropped from the run (the fit, the TIE, the edge counts and the fold stop at the edge before it) and ``ack_edges``
        counts it; the samples it would have folded are only tested, for ``ack_hits``."""
        c = self.cfg
        e = self._et
        if i1 < i0 or t < (MIN_T_SAMPLES << 16):
            return
        use = self._use
        cnt = sum(use[i0:i1 + 1])
        if cnt < MIN_RUN_EDGES:
            return
        xl = None
        if ack and self.ack_filter and use[i1]:
            ip = i1 - 1
            while not use[ip]:
                ip -= 1
            if self._ack_drop(i0, i1, ip, t, ack):
                xl = e[i1]
                if len(self._rw_ack) < RW_ACK_MAX:   # fw 0.4.17: the recessive bit width leaves out a pulse this edge touches
                    self._rw_ack.append(e[i1])
                else:
                    self._rw_ack_over = True
                use[i1] = 0
                i1 = ip
                cnt -= 1
                self.ack_edges += 1
                if cnt < MIN_RUN_EDGES:
                    return
        fit = self._fit(i0, i1, t)
        if fit is None:
            return
        t0, tf, phi, n, _k, _last, rate_bad = fit
        if c.clock == CLOCK_RECOVERED:
            if rate_bad:
                self._warn |= W_RATE
            else:
                self.ppm_sum += div_round((t - tf) * 1_000_000, tf)
                self.ppm_n += 1

        k = 0
        prev = i0
        ep = self._ep
        for i in range(i0, i1 + 1):
            if not use[i]:
                continue
            if i > i0:
                kk = (e[i] - e[prev] + t // 2) // t
                k += kk
                # fw 0.4.19: the bit recovery of a recessive run: the falling edge and the rising edge next to it, both on the grid,
                # one bit apart (the recessive bit width counts only these)
                if kk == 1 and prev == i - 1 and ep[prev] == 0 and ep[i] == 1:
                    self._k1[i] = 1
            prev = i
            if self._sync_ok(ep[i]):
                res = (e[i] - t0) - phi - k * tf
                ps = div_round(res * self.sample_ps, 65536)
                ps = max(-0x7FFFFFFF, min(0x7FFFFFFF, ps))
                self.tie_sum += ps
                self.tie_sq += ps * ps
                self.tie_min = min(self.tie_min, ps)
                self.tie_max = max(self.tie_max, ps)
                self.tie_n += 1
        self.edges_used += n
        self.runs += 1

        s0 = (e[i0] + 65535) >> 16
        s1 = min(e[i1] >> 16, self._n - 1)
        if s0 > s1:
            return
        xs = (s0 << 16) - (t0 + phi)
        q = floor_div(xs, tf)
        r = xs - q * tf
        p0 = (r << 32) // tf
        step = (1 << 48) // tf
        cnt = s1 - s0 + 1
        acc = p0 + np.arange(cnt, dtype=np.int64) * step
        p = acc & 0xFFFFFFFF
        ui = acc >> 32
        col = ((p >> 16) * UI_COLS) >> 16
        v = self.work[s0:s1 + 1].astype(np.int64)

        thr, blo, bhi = c.threshold_mv, c.band_lo_mv, c.band_hi_mv
        np.add.at(self.total, col, 1)
        hi = v >= thr
        np.minimum.at(self.min_hi, col[hi], v[hi])
        np.maximum.at(self.max_lo, col[~hi], v[~hi])
        inb = (v >= blo) & (v <= bhi)
        np.add.at(self.band, col[inb], 1)

        vmin, vmax = c.v_min_mv, c.v_max_mv
        span = vmax - vmin
        inr = (v <= vmax) & (v >= vmin)
        if not np.all(inr):
            self._warn |= W_CLIPPED
        if not fold_lines(c.display):
            row = np.minimum(((vmax - v[inr]) * MAP_H) // span, MAP_H - 1)
            self._dots(row, col[inr])
        else:
            # canfd-render: the first sample a dot, every next one a line from the previous (rows out of the range
            # one past the edge)
            rowa = np.where(v > vmax, -1, np.where(v < vmin, MAP_H,
                                                   np.minimum(((vmax - v) * MAP_H) // span, MAP_H - 1)))
            if inr[0]:
                self._dots(rowa[:1], col[:1])
            if cnt > 1:
                wrap = (ui[1:] - ui[:-1]) > 0
                self._lines(col[:-1], rowa[:-1], col[1:] - col[:-1] + np.where(wrap, UI_COLS, 0), rowa[1:] - rowa[:-1])

        hit = np.zeros(cnt, bool)
        g = self._g
        if g.on:
            dx = (((p >> 16) - g.sp + 32768) & 0xFFFF) - 32768
            mh = mask_inside(dx, v - g.vc, g.w, g.c, g.h)
            self.mask_hits += int(mh.sum())
            hit |= mh
            # fw 0.4.13 mask_scale_add: the smallest scale (permille, ceiling) of the mask at which a sample is inside it
            ax, ay = np.abs(dx), np.abs(v - g.vc)
            gw = max(g.w, 1)
            ka = -((-1000 * ay) // g.h)
            kb = -((-1000 * (ax * g.h + g.c * ay)) // (gw * g.h))
            kmin = int(np.maximum(ka, kb).min())
            self.q_scale_pm = min(self.q_scale_pm, kmin)
            self._cap_scale = min(self._cap_scale, kmin)
            self._ref_margins(ax, ay, g)
        lim = np.zeros(cnt, bool)
        if c.limit_hi_mv != LIMIT_HI_OFF:
            lim |= v > c.limit_hi_mv
        if c.limit_lo_mv != LIMIT_LO_OFF:
            lim |= v < c.limit_lo_mv
        self.limit_hits += int(lim.sum())
        hit |= lim
        nh = int(hit.sum())
        self._cap_hits += nh
        self.samples += cnt
        self._folded += cnt
        uis = 1 + ((p0 + cnt * step) >> 32)
        self.uis_failed += len(np.unique(ui[hit])) if nh else 0
        self.uis_tested += uis
        self._cap_uis += uis
        if xl is not None:
            # fw 0.4.14: the samples of the edge the filter left out (after the last folded one up to its crossing) only count
            # what they would have hit, on the grid of the edges kept
            sx = min(xl >> 16, self._n - 1)
            if sx > s1:
                m = sx - s1
                px = ((p0 + (cnt + np.arange(m, dtype=np.int64)) * step) & 0xFFFFFFFF) >> 16
                vx = self.work[s1 + 1:sx + 1].astype(np.int64)
                hx = np.zeros(m, bool)
                if g.on:
                    hx |= mask_inside((((px - g.sp + 32768) & 0xFFFF) - 32768), vx - g.vc, g.w, g.c, g.h)
                if c.limit_hi_mv != LIMIT_HI_OFF:
                    hx |= vx > c.limit_hi_mv
                if c.limit_lo_mv != LIMIT_LO_OFF:
                    hx |= vx < c.limit_lo_mv
                self.ack_hits += int(hx.sum())

    def _ref_margins(self, ax: np.ndarray, ay: np.ndarray, g: _Geo) -> None:
        """mask_scale_add's reference part (fw 0.4.16, never graded): the smallest half width (Q16 UI) at which a sample is inside the
        mask at its own height, ax + ceil(c ay / h) (only samples within the mask's height), the smallest half height (mV) at the mask's
        width, max(ay, ceil(c ay / (w - ax))) (only samples within its width), and the histogram of the mask scale of every folded
        sample (10 permille per bin up to twice the mask, reciprocals and multiplications only: as the firmware)."""
        h, w, c = g.h, max(g.w, 1), g.c
        self.q_hist_n += len(ax)
        m = ay <= h
        if m.any():
            wq = ax[m] + (-((-c * ay[m]) // h) if c else 0)
            self.q_hw_q16 = min(self.q_hw_q16, int(wq.min()))
        m = ax < w
        if m.any():
            kv = ay[m]
            if c:
                kv = np.maximum(kv, -((-c * ay[m]) // (w - ax[m])))
            self.q_hh_mv = min(self.q_hh_mv, int(kv.min()))
        rh = (1000 << 24) // h
        rw = (1000 << 24) // w
        cw = (c * rw) >> 24
        m = 1000 * ay < Q_HIST_BINS * Q_HIST_BIN_PM * h
        u = (ay[m] * rh) >> 24
        xk = (ax[m] * rw) >> 24
        xk = xk + (cw * u) // 1000
        k = np.maximum(xk, u)
        k = k[k < Q_HIST_BINS * Q_HIST_BIN_PM]
        self.q_hist += np.bincount(k // Q_HIST_BIN_PM, minlength=Q_HIST_BINS)

    def _ref_values(self, q: EyeQuality, g: _Geo) -> None:
        """quality_ref_margins: the margins less the mask's, the scale at the 0.1 % hit rate point (needs Q_RATE01_MIN_N samples)."""
        if self.q_hw_q16 != 0x7FFFFFFF:
            q.hmargin_pm = int(min(max(div_round((self.q_hw_q16 - g.w) * 1000, 65536), -32768), 32767))
            q.valid |= QV_HMARGIN
        if self.q_hh_mv != 0x7FFFFFFF:
            q.vmargin_mv = int(min(max(self.q_hh_mv - g.h, -32768), 32767))
            q.valid |= QV_VMARGIN
        if self.q_hist_n >= Q_RATE01_MIN_N:
            cum = np.cumsum(self.q_hist)
            hit = np.nonzero(cum * 1000 >= self.q_hist_n)[0]
            q.rate01_pct = int((hit[0] + 1) * Q_HIST_BIN_PM // 10 - 100) if len(hit) else 100
            q.valid |= QV_RATE01

    def _add_cells(self, flat: np.ndarray) -> None:
        if not len(flat):
            return
        add = np.bincount(flat, minlength=MAP_H * MAP_W).reshape(MAP_H, MAP_W)
        touched = add > 0
        self.map[touched] = np.minimum(self.map[touched] + add[touched], 0xFFFF)
        self.map_max = max(self.map_max, int(self.map[touched].max()))

    def _dots(self, row: np.ndarray, cc: np.ndarray) -> None:
        x1 = cc + HALF_COLS
        x2 = np.where(cc >= HALF_COLS, cc - HALF_COLS, cc + UI_COLS + HALF_COLS)
        self._add_cells(np.concatenate([row * MAP_W + x1, row * MAP_W + x2]))

    def _lines(self, pc: np.ndarray, pr: np.ndarray, dc: np.ndarray, dr: np.ndarray) -> None:
        """trace_add / seg_add: each segment without its first cell, in the -1 / 0 / +1 UI placements."""
        flats = []
        for msh in (-1, 0, 1):
            x0 = pc + HALF_COLS + msh * UI_COLS
            ok = (x0 + dc >= 0) & (x0 < MAP_W)
            flats.append(line_cells(x0[ok], pr[ok], dc[ok], dr[ok]))
        self._add_cells(np.concatenate(flats))

    # results ------------------------------------------------------------------------------------------------------------

    def result(self) -> EyeResult:
        c = self.cfg
        r = EyeResult(state=self.state, verdict=self.verdict, phase=c.phase, warn=self.warn, captures=self.captures,
                      wfm_tested=self.wfm_tested, wfm_failed=self.wfm_failed, uis_tested=self.uis_tested,
                      uis_failed=self.uis_failed, mask_hits=self.mask_hits, limit_hits=self.limit_hits,
                      samples=self.samples, edges_used=self.edges_used, runs=self.runs, sample_ps=self.sample_ps)
        bps = c.data_bps if (c.phase == PHASE_DATA and c.data_bps > c.nominal_bps) else c.nominal_bps
        r.ui_ps = div_round(10 ** 12, bps) if bps else 0
        r.rate_ppm = div_round(self.ppm_sum, self.ppm_n) if self.ppm_n else 0
        if self.tie_n:
            r.tie_rms_ps = math.isqrt(self.tie_sq // self.tie_n)
            r.tie_pp_ps = self.tie_max - self.tie_min
        best_open, best_col = HEIGHT_NONE, -1
        for i in range(UI_COLS):
            if self.min_hi[i] != 32767 and self.max_lo[i] != -32768 and self.min_hi[i] - self.max_lo[i] > best_open:
                best_open = int(self.min_hi[i] - self.max_lo[i])
                best_col = i
        r.eye_height_mv = min(best_open, 32767)
        r.centre_pm = ((2 * best_col + 1) * 1000) // (2 * UI_COLS) if best_col >= 0 else PM_NONE
        best_len = best_start = run = run_start = 0
        for i in range(UI_COLS):
            tot, bd = int(self.total[i]), int(self.band[i])
            if tot and bd * 1_000_000 > tot * c.sp_tol_ppm:
                run = 0
            elif tot:
                if not run:
                    run_start = i
                run = i - run_start + 1
                if run > best_len:
                    best_len, best_start = run, run_start
        r.sp_cfg_pm = c.sp_pm()
        if best_len:
            r.sp_lo_pm = (best_start * 1000) // UI_COLS
            r.sp_hi_pm = ((best_start + best_len) * 1000) // UI_COLS
            r.eye_width_pm = r.sp_hi_pm - r.sp_lo_pm
            lo, hi, rec = r.sp_lo_pm + 50, r.sp_hi_pm - 50, r.sp_cfg_pm
            if lo > hi:
                rec = (r.sp_lo_pm + r.sp_hi_pm) // 2
            else:
                rec = min(max(rec, lo), hi)
            r.sp_rec_pm = rec
        r.spu_x10 = min((self.t_shown * 10) >> 16, 65535)
        r.map_max = self.map_max
        r.seq = self.seq
        return r

    def column_stats(self) -> np.ndarray:
        """EYE_READ_MAP what 1: (182, 4) int64 min_high, max_low, band, total."""
        return np.stack([self.min_hi, self.max_lo, self.band, self.total], axis=1)


def line_cells(x0: np.ndarray, y0: np.ndarray, dx: np.ndarray, dy: np.ndarray) -> np.ndarray:
    """Flat map indices of the cells of lines (x0, y0) -> (x0 + dx, y0 + dy) without their first cell, inside the map
    (seg_add: the major axis steps by one, the minor is round_half_up(k |d| / n) with its sign)."""
    ax, ay = np.abs(dx), np.abs(dy)
    n = np.maximum(ax, ay)
    keep = n > 0
    x0, y0, dx, dy, ax, ay, n = x0[keep], y0[keep], dx[keep], dy[keep], ax[keep], ay[keep], n[keep]
    if not len(n):
        return np.zeros(0, np.int64)
    seg = np.repeat(np.arange(len(n)), n)
    k = np.arange(int(n.sum())) - np.repeat(np.cumsum(n) - n, n) + 1
    nn = n[seg]
    xm = ax[seg] >= ay[seg]
    a = np.where(xm, ay[seg], ax[seg])
    q = (2 * k * a + nn) // (2 * nn)
    sx, sy = np.where(dx[seg] < 0, -1, 1), np.where(dy[seg] < 0, -1, 1)
    x = x0[seg] + sx * np.where(xm, k, q)
    y = y0[seg] + sy * np.where(xm, q, k)
    ins = (x >= 0) & (x < MAP_W) & (y >= 0) & (y < MAP_H)
    return y[ins] * MAP_W + x[ins]


def row_of(cfg: EyeConfig, mv: float) -> float:
    return (cfg.v_max_mv - mv) * MAP_H / (cfg.v_max_mv - cfg.v_min_mv)


def mask_polygon(cfg: EyeConfig) -> list[tuple[float, float]]:
    """The mask outline in (UI, mV) around the shown UI's sample point (empty when off)."""
    if cfg.mask_shape == MASK_OFF:
        return []
    g = mask_geo(cfg)
    sp, w, c = g.sp / 65536, g.w / 65536, g.c / 65536
    vc, h = g.vc, g.h
    if cfg.mask_shape == MASK_RECT:
        return [(sp - w, vc + h), (sp + w, vc + h), (sp + w, vc - h), (sp - w, vc - h)]
    return [(sp - w, vc), (sp - w + c, vc + h), (sp + w - c, vc + h), (sp + w, vc), (sp + w - c, vc - h),
            (sp - w + c, vc - h)]


# --- wire bodies of EYE_READ_MAP ----------------------------------------------------------------------------------------

MAP_HDR = struct.Struct("<HHHHII")
#: EYE_READ_MAP request: what, 0, first_row, nrows, 0
MAP_REQ = struct.Struct("<BBHHH")
MAP_ROWS_MAX = 91


def pack_map_rows(eng: EyeEngine, first: int, nrows: int) -> bytes:
    rows = eng.map[first:first + nrows]
    return MAP_HDR.pack(MAP_W, MAP_H, first, len(rows), eng.map_max, eng.seq) + rows.astype("<u2").tobytes()


def pack_worst(eng: EyeEngine, first: int, count: int) -> bytes:
    """EYE_READ_MAP what 2 (fw 0.4.19): header {u16 samples in the record (0 when none), u16 0, u16 first, u16 count, u32 sample ps, u32 capture}, then
    ``count`` CH1 codes and ``count`` CH2 codes of the worst capture (the event log's capture with the most mask hits)."""
    w = eng.wr
    total = len(w["ch1"]) if w else 0
    first = min(first, total)
    n = total - first if not count or count > total - first else count
    hdr = struct.pack("<HHHHII", total, 0, first, n, w["ps"] if w else 0, w["capture"] if w else 0)
    if not w:
        return hdr
    return hdr + w["ch1"][first:first + n].tobytes() + w["ch2"][first:first + n].tobytes()


def unpack_worst(data: bytes) -> dict[str, Any]:
    total, _z, first, n, ps, capture = struct.unpack_from("<HHHHII", data)
    body = np.frombuffer(data, np.uint8, 2 * n, 16)
    return {"samples": total, "first": first, "count": n, "sample_ps": ps, "capture": capture, "ch1": body[:n].copy(), "ch2": body[n:].copy()}


def pack_col_stats(eng: EyeEngine) -> bytes:
    out = bytearray(MAP_HDR.pack(MAP_W, MAP_H, 0, UI_COLS, eng.map_max, eng.seq))
    for i in range(UI_COLS):
        out += struct.pack("<hhII", int(eng.min_hi[i]), int(eng.max_lo[i]), int(eng.band[i]), int(eng.total[i]))
    return bytes(out)


def unpack_map_rows(data: bytes) -> tuple[dict, np.ndarray]:
    w, h, first, n, mx, seq = MAP_HDR.unpack_from(data)
    rows = np.frombuffer(data, dtype="<u2", count=w * n, offset=MAP_HDR.size).reshape(n, w)
    return {"width": w, "height": h, "first_row": first, "nrows": n, "max": mx, "seq": seq}, rows


def unpack_col_stats(data: bytes) -> tuple[dict, np.ndarray]:
    w, h, _first, n, mx, seq = MAP_HDR.unpack_from(data)
    a = np.frombuffer(data, dtype=np.dtype([("min_hi", "<i2"), ("max_lo", "<i2"), ("band", "<u4"), ("total", "<u4")]),
                      count=n, offset=MAP_HDR.size)
    return {"width": w, "height": h, "max": mx, "seq": seq}, a


# --- synthetic CAN FD-like traffic ---------------------------------------------------------------------------------------

@dataclass
class CanFdSignal:
    """Analogue model of a CAN FD bus at the probe tips. Levels and edge shapes are illustrative [U]."""

    nominal_bps: int = 500_000
    data_bps: int = 2_000_000          #: 0 or = nominal: classic CAN frames
    dominant_v: float = 2.0            #: differential level, dominant
    recessive_v: float = 0.0
    common_mode_v: float = 2.5
    tau_rise_ns: float = 6.0           #: recessive -> dominant (driven)
    tau_fall_ns: float = 15.0          #: dominant -> recessive (released)
    ring_amp: float = 0.0              #: damped ringing after each edge, fraction of the step
    ring_mhz: float = 20.0
    ring_tau_ns: float = 60.0
    jitter_ns: float = 0.0             #: random edge jitter, RMS
    noise_mv: float = 8.0              #: per channel, RMS
    bandwidth_mhz: float = 30.0        #: the scope's front end (first order)
    rate_ppm: float = 0.0              #: transmitter clock error (+: faster)
    sp_nominal: float = 0.8            #: where the rate switches inside BRS / the CRC delimiter
    sp_data: float = 0.75
    data_bytes: tuple[int, int] = (8, 32)
    idle_bits: tuple[int, int] = (11, 30)
    glitch_prob: float = 0.0           #: per frame: a short pulse in the data phase
    glitch_mv: float = 900.0
    glitch_ns: float = 25.0
    #: extra delay of the ACK edge after the CRC delimiter, uniform in this range: the ACK is driven by the receivers
    #: on their own nominal bit timing behind the loop delay, so it is off the data-phase grid by a random fraction
    ack_delay_ns: tuple[float, float] = (0.0, 0.0)
    #: fw 0.4.15: the first samples of every record are not the signal's (real hardware: the write runs on after the record's end and
    #: overwrites the ring's oldest word, the record's word 0 = 2 samples). They are what the bus shows two words after the record's
    #: end instead. 0 = off (the records are clean, as before); 2 = what the scope delivers
    stale_start: int = 0

    @classmethod
    def from_dict(cls, d: dict[str, Any]) -> CanFdSignal:
        names = {f.name for f in dataclasses.fields(cls)}
        return cls(**{k: (tuple(v) if isinstance(v, list) else v) for k, v in d.items() if k in names})


def _stuff(bits: list[int], last: int, run: int) -> tuple[list[int], int, int]:
    out = []
    for b in bits:
        out.append(b)
        if b == last:
            run += 1
        else:
            last, run = b, 1
        if run == 5:
            out.append(1 - b)
            last, run = 1 - b, 1
    return out, last, run


def canfd_frame(rng: np.random.Generator, sig: CanFdSignal) -> tuple[list[tuple[int, float]], tuple[int, int]]:
    """(level, duration ns) of one CAN FD-like frame plus the idle after it (level 1 = dominant), and the span of its
    data-phase bits (piece indices)."""
    tn = 1e9 / sig.nominal_bps / (1 + sig.rate_ppm * 1e-6)
    fd = sig.data_bps > sig.nominal_bps
    td = (1e9 / sig.data_bps / (1 + sig.rate_ppm * 1e-6)) if fd else tn
    # SOF + an arbitration-like field (ID, control bits) at the nominal rate
    arb = [1] + list(rng.integers(0, 2, 15))
    nbytes = int(rng.integers(sig.data_bytes[0], sig.data_bytes[1] + 1))
    data = list(rng.integers(0, 2, 5 + 8 * nbytes + 21))      # ESI, DLC, data, stuff count + CRC-like bits
    a_bits, last, run = _stuff(arb, -1, 0)
    out: list[tuple[int, float]] = [(b, tn) for b in a_bits]
    if fd:
        # BRS (recessive): nominal until its sample point, data rate after
        out.append((0, tn * sig.sp_nominal + td * (1 - sig.sp_data)))
        last, run = (0, run + 1) if last == 0 else (0, 1)
    d_bits, last, run = _stuff(data, last, run)
    d0 = len(out)
    out += [(b, td) for b in d_bits]
    span = (d0, len(out))
    ack = float(rng.uniform(*sig.ack_delay_ns)) if sig.ack_delay_ns[1] > 0 else 0.0
    if fd:
        out.append((0, td * sig.sp_data + tn * (1 - sig.sp_nominal) + ack))   # CRC delimiter
    else:
        out.append((0, tn + ack))
    out.append((1, tn))                                                # ACK slot (another node drives dominant)
    idle = int(rng.integers(sig.idle_bits[0], sig.idle_bits[1] + 1))
    out.append((0, tn * (1 + 7 + 3 + idle) - ack))                    # ACK delimiter, EOF, IFS, idle
    return out, span


def synth_diff(sig: CanFdSignal, rng: np.random.Generator, duration_ns: float, dt_ns: float,
               start: str = "sof", pre_ns: float | None = None) -> np.ndarray:
    """Differential voltage (V) on a grid of dt_ns covering duration_ns, before the front end."""
    pieces: list[tuple[int, float]] = []
    total = 0.0
    lead = float(rng.uniform(0, 30)) * 1e9 / sig.nominal_bps
    pieces.append((0, lead))
    total += lead
    data_spans: list[tuple[int, int]] = []
    while total < duration_ns * 2 + 2e5 / max(sig.nominal_bps / 1e6, 0.01):
        fr, (d0, d1) = canfd_frame(rng, sig)
        data_spans.append((len(pieces) + d0, len(pieces) + d1))
        pieces += fr
        total += sum(d for _, d in fr)
    lv = np.array([p[0] for p in pieces], dtype=np.int8)
    du = np.array([p[1] for p in pieces])
    t_start = np.concatenate([[0.0], np.cumsum(du)[:-1]])
    ch = np.nonzero(np.diff(lv) != 0)[0] + 1
    te = t_start[ch].copy()
    if sig.jitter_ns > 0:
        te += rng.normal(0, sig.jitter_ns, len(te))
    tgt = lv[ch]
    # Where the capture begins: shortly before a SOF (Nth edge after idle), or anywhere
    sofs = [te[i] for i in range(len(te)) if tgt[i] == 1 and (i == 0 or te[i] - te[i - 1] > 8e9 / sig.nominal_bps)]
    if start == "sof" and sofs:
        pre = pre_ns if pre_ns is not None else duration_ns * 0.05
        cands = [s for s in sofs if s - pre >= 0 and s - pre + duration_ns < total]
        t0 = (cands[int(rng.integers(0, len(cands)))] if cands else sofs[0]) - pre
    else:
        t0 = float(rng.uniform(0, max(total - duration_ns, 1)))
    t = t0 + np.arange(int(duration_ns / dt_ns) + 1) * dt_ns
    vd, vr = sig.dominant_v, sig.recessive_v
    k = np.searchsorted(te, t, "right") - 1
    v = np.full(len(t), vr)
    # Level at each transition, segment by segment (exponential approach towards the new level)
    vstart = np.zeros(len(te))
    cur = vr
    for i in range(len(te)):
        if i:
            dt = te[i] - te[i - 1]
            tau = sig.tau_rise_ns if tgt[i - 1] == 1 else sig.tau_fall_ns
            goal = vd if tgt[i - 1] == 1 else vr
            cur = goal + (cur - goal) * math.exp(-dt / tau)
        vstart[i] = cur
    ok = k >= 0
    kk = k[ok]
    x = t[ok] - te[kk]
    goal = np.where(tgt[kk] == 1, vd, vr)
    tau = np.where(tgt[kk] == 1, sig.tau_rise_ns, sig.tau_fall_ns)
    v[ok] = goal + (vstart[kk] - goal) * np.exp(-x / tau)
    if sig.ring_amp:
        v[ok] += sig.ring_amp * (goal - vstart[kk]) * np.exp(-x / sig.ring_tau_ns) * np.sin(2 * np.pi * sig.ring_mhz * 1e-3 * x)
    if sig.glitch_prob > 0:
        # A pulse towards dominant near the data sample point of a recessive data-phase bit, in a share of the frames
        for f0, f1 in data_spans:
            if rng.random() >= sig.glitch_prob:
                continue
            rec = [i for i in range(f0, f1) if lv[i] == 0]
            if not rec:
                continue
            i = rec[int(rng.integers(0, len(rec)))]
            g0 = t_start[i] + du[i] * sig.sp_data - sig.glitch_ns / 2
            m = (t >= g0) & (t < g0 + sig.glitch_ns)
            v[m] += sig.glitch_mv / 1000
    return v


def front_end(v: np.ndarray, dt_ns: float, bandwidth_mhz: float) -> np.ndarray:
    if not bandwidth_mhz:
        return v
    from scipy.signal import lfilter
    a = 1 - math.exp(-2 * math.pi * bandwidth_mhz * 1e-3 * dt_ns)
    return lfilter([a], [1, -(1 - a)], v, zi=[(1 - a) * v[0]])[0]


@dataclass
class ChannelScale:
    """GET_CHANNEL's scale of a channel: uV per code x 256, 0 V code x 256, probe index."""

    uv_q8: int = 20_000 * 256          #: 20 mV per code
    zero_q8: int = 64 * 256            #: 0 V low on the screen, so 0 .. 3.8 V fits
    probe_index: int = 1


def synth_capture(sig: CanFdSignal, rng: np.random.Generator, n: int = 16382, sample_ps: int = 5000,
                  scale1: ChannelScale | None = None, scale2: ChannelScale | None = None, start: str = "sof",
                  oversample: int = 8) -> tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray]:
    """One capture: CH1 (CANH) and CH2 (CANL) codes and their code -> mV tables."""
    scale1 = scale1 or ChannelScale()
    scale2 = scale2 or ChannelScale()
    dt = sample_ps / 1000 / oversample
    ns = sig.stale_start
    xt = ns + 2 if ns else 0            # fw 0.4.15: samples past the record's end, where the stale start samples come from
    vd = synth_diff(sig, rng, (n + xt) * sample_ps / 1000, dt, start=start)
    vd = front_end(vd, dt, sig.bandwidth_mhz)
    off = int(rng.integers(0, oversample))
    vd = vd[off::oversample][:n + xt]
    if len(vd) < n + xt:
        vd = np.concatenate([vd, np.full(n + xt - len(vd), vd[-1])])
    if ns:
        # one word (2 samples) of the ring lies between the record's last sample and the overwriting word: the bus two words on
        vd[:ns] = vd[n + 2:n + 2 + ns]
    vd = vd[:n]
    noise = sig.noise_mv / 1000
    vh = sig.common_mode_v + vd / 2 + rng.normal(0, noise, n)
    vl = sig.common_mode_v - vd / 2 + rng.normal(0, noise, n)

    def codes(vv: np.ndarray, sc: ChannelScale) -> np.ndarray:
        px = PROBE_X2[sc.probe_index] / 2
        c = sc.zero_q8 / 256 + vv / px * 1e6 / (sc.uv_q8 / 256)
        return np.clip(np.rint(c), 0, 255).astype(np.uint8)

    return (codes(vh, scale1), codes(vl, scale2), code_mv_lut(scale1.uv_q8, scale1.zero_q8, scale1.probe_index),
            code_mv_lut(scale2.uv_q8, scale2.zero_q8, scale2.probe_index))


def suggest_sample_ps(cfg: EyeConfig) -> int:
    """A sample period for the phase shown: 200 MSa/s for >= 1 Mbps, else the slowest of 100 / 50 MSa/s with at least
    100 samples per bit (a record then holds a whole frame's arbitration)."""
    bps = cfg.data_bps if (cfg.phase == PHASE_DATA and cfg.data_bps > cfg.nominal_bps) else cfg.nominal_bps
    for ps in (20000, 10000):
        if 1e12 / bps / ps >= 100:
            return ps
    return 5000


# --- rendering ----------------------------------------------------------------------------------------------------------
# Classic: the renderer before canfd-render (one map cell per sample, square-root heat). Graded (canfd-render, the
# default): line traces in the map, log2 tone mapping normalised to the 99.5th percentile of the lit cells, a step
# palette, glow (3 x 3 kernel H [1 6 1] x V [1 2 1], display only), mask fill / hit colour. graded_565 is eye_render cell for cell (mcp/tests compare it with
# eye_cli's render); panel_rgb draws the scope's trace area (728 x 400) around it as eye_view.c does, without the fonts.

LEVELS = 32                      # eye_core.h EYE_LEVELS (the scope's build); the comparison also renders 128
NORM_PERMILLE = 995
HIT_565, FILL_565 = 0xF81F, 0x2100

#: (position per mille, R, G, B): eye_core.c eye_ramp_heat / _mono / _luma
_RAMPS = (
    ((0, 14, 16, 34), (150, 0, 34, 112), (320, 0, 110, 205), (480, 0, 215, 215), (620, 40, 225, 40),
     (760, 245, 235, 0), (880, 255, 130, 0), (950, 255, 40, 20), (1000, 255, 250, 235)),
    ((0, 0, 26, 8), (300, 0, 80, 22), (600, 0, 160, 40), (850, 40, 235, 60), (950, 170, 255, 170),
     (1000, 235, 255, 235)),
    ((0, 4, 14, 16), (250, 0, 60, 64), (500, 0, 150, 160), (700, 0, 210, 120), (880, 130, 240, 60),
     (970, 200, 255, 150), (1000, 255, 255, 255)),
)
_LG_FRAC = np.array([round(256 * math.log2(1 + m / 64)) for m in range(64)], np.int64)


def q_overlay_dim565(px):
    """The quality overlay's dimming of what is behind its panel (eye_view.c ev_draw_q_overlay): every RGB565 colour channel to a
    sixteenth (fw 0.4.15; 0.4.13 / 0.4.14: a quarter, ``(px >> 2) & 0x39E7``). The panel's frame and texts are drawn on top."""
    return (np.asarray(px, np.int64) >> 4) & 0x0861


def palette565(display: int = 0, levels: int = LEVELS) -> np.ndarray:
    """eye_palette: 256 RGB565 entries, steps 1 .. levels of the display's palette (entry 0 unused)."""
    r = _RAMPS[display & DISP_PAL]
    pal = np.zeros(256, np.int64)
    for lv in range(1, levels + 1):
        t = (lv - 1) * 1000 // (levels - 1)
        k = 0
        while k + 2 < len(r) and t >= r[k + 1][0]:
            k += 1
        rgb = [r[k][c + 1] + div_round((r[k + 1][c + 1] - r[k][c + 1]) * (t - r[k][0]), r[k + 1][0] - r[k][0])
               for c in range(3)]
        pal[lv] = ((rgb[0] >> 3) << 11) | ((rgb[1] >> 2) << 5) | (rgb[2] >> 3)
    return pal


def log2_q8(v):
    """eye_log2_q8, scalar or array (v 1 .. 65536)."""
    v = np.minimum(np.asarray(v, np.int64), 65536)
    e = np.zeros(v.shape, np.int64)
    for b in range(1, 17):
        e += (v >> b) > 0
    return (e << 8) + _LG_FRAC[(((v << 15) >> e) >> 9) & 63]


def norm_top(m: np.ndarray, map_max: int, display: int = 0) -> int:
    """eye_norm: the top of the scale (log: log2 Q8 above one hit at the 99.5th percentile of the lit cells)."""
    if map_max <= 1:
        return 0
    if display & DISP_LINEAR:
        return map_max - 1
    cap = int(log2_q8(map_max + 1)) - 256
    lit = m[m > 0]
    hist = np.bincount((log2_q8(lit + 1) - 256) >> 5, minlength=128)
    need = (len(lit) * NORM_PERMILLE + 999) // 1000
    i = int(np.searchsorted(np.cumsum(hist), need)) if len(lit) else 0
    return min((i + 1) << 5, cap)


def level(count, top: int, display: int = 0, levels: int = LEVELS):
    """eye_level (array): step 1 .. levels of counts >= 1 (0 for 0)."""
    c = np.minimum(np.asarray(count, np.int64), 65535)
    k = (((levels - 1) << 16) + top // 2) // top if top else 0
    u = (c - 1) if display & DISP_LINEAR else (log2_q8(np.maximum(c, 1) + 1) - 256)
    lv = np.minimum(1 + ((np.maximum(u, 0) * k + 32768) >> 16), levels)
    return np.where(c > 0, lv, 0)


def glow(m: np.ndarray) -> np.ndarray:
    """The glow eye_render paints with (fw 0.4.10, docs/plans/glow-ab kernel k): H [1 6 1] / 8 x V [1 2 1] / 4 (sum 32) of the
    map, rounded to nearest (cells outside the map count 0), and a measured cell is at least 1. Display only."""
    m = np.asarray(m, np.int64)
    p = np.pad(m, 1)
    v = p[:-2] + 2 * p[1:-1] + p[2:]
    g = (v[:, :-2] + 6 * v[:, 1:-1] + v[:, 2:] + 16) >> 5
    return np.where(m > 0, np.maximum(g, 1), g)


def mask_cells(cfg: EyeConfig) -> np.ndarray:
    """Cells inside the drawn mask outline (the centre copy), tested at their centres as eye_render does."""
    g = mask_geo(cfg)
    inside = np.zeros((MAP_H, MAP_W), bool)
    if not g.on:
        return inside
    span = cfg.v_max_mv - cfg.v_min_mv
    top = (cfg.v_max_mv - (g.vc + g.h)) * MAP_H // span
    bot = (cfg.v_max_mv - (g.vc - g.h)) * MAP_H // span
    rows = np.arange(MAP_H)
    rows = rows[(rows >= top) & (rows <= bot)]
    xs = np.arange(HALF_COLS, HALF_COLS + UI_COLS)
    ph = ((2 * xs - 2 * HALF_COLS + 1) * 65536) // (2 * UI_COLS)
    dy = cfg.v_max_mv - ((2 * rows + 1) * span) // (2 * MAP_H) - g.vc
    inside[np.ix_(rows, xs)] = mask_inside((ph - g.sp)[None, :], dy[:, None], g.w, g.c, g.h)
    return inside


def graded_565(m: np.ndarray, cfg: EyeConfig, mask_hits: int, map_max: int | None = None,
               levels: int = LEVELS) -> tuple[np.ndarray, np.ndarray]:
    """eye_render per cell: (RGB565 per cell, painted per cell); unpainted cells keep the background."""
    m = np.asarray(m, np.int64)
    mx = int(m.max()) if map_max is None else int(map_max)
    d = cfg.display
    cnt = m if d & DISP_SHARP else glow(m)
    pal = palette565(d, levels)
    out = pal[level(cnt, norm_top(m, mx, d), d, levels)]
    inside = mask_cells(cfg)
    lit = cnt > 0
    out = np.where(inside & (m > 0) & (mask_hits > 0), HIT_565, out)   # measured cells only (not their glow)
    out = np.where(inside & ~lit, FILL_565, out)
    return out, lit | inside


def rgb565_to_rgb(c) -> np.ndarray:
    c = np.asarray(c, np.int64)
    r, g, b = (c >> 11) & 31, (c >> 5) & 63, c & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.uint8)


def _heat(x: np.ndarray) -> np.ndarray:
    """0..1 -> RGB uint8 (dark blue, blue, cyan, green, yellow, red, white)."""
    stops = np.array([[0, 0, 40], [0, 0, 255], [0, 255, 255], [0, 255, 0], [255, 255, 0], [255, 0, 0], [255, 255, 255]],
                     float)
    pos = np.clip(x, 0, 1) * (len(stops) - 1)
    i = np.minimum(pos.astype(int), len(stops) - 2)
    f = (pos - i)[..., None]
    return (stops[i] * (1 - f) + stops[i + 1] * f).astype(np.uint8)


def map_rgb(m: np.ndarray) -> np.ndarray:
    """Classic: the density map as RGB (square-root brightness of count / max, as the scope painted it before
    canfd-render; empty = black)."""
    m = np.asarray(m, dtype=float)
    mx = m.max() if m.size else 0
    rgb = np.zeros(m.shape + (3,), np.uint8)
    if mx > 0:
        lit = m > 0
        rgb[lit] = _heat(0.15 + 0.85 * np.sqrt(m[lit] / mx))
    return rgb


def map_rgba(m: np.ndarray, cfg: EyeConfig, mask_hits: int = 0, levels: int = LEVELS) -> np.ndarray:
    """The map as the scope paints it in the cfg's render mode, RGBA per cell (Graded: alpha 0 where nothing is painted,
    so the grid under it shows)."""
    if cfg.display & DISP_CLASSIC:
        rgb = map_rgb(m)
        return np.concatenate([rgb, np.full(rgb.shape[:2] + (1,), 255, np.uint8)], -1)
    c, painted = graded_565(m, cfg, mask_hits, levels=levels)
    rgb = rgb565_to_rgb(c)
    return np.concatenate([rgb, np.where(painted, 255, 0).astype(np.uint8)[..., None]], -1)


# --- the scope's trace area (eye_view.c), without the fonts ---------------------------------------------------------

PANEL_W, PANEL_H = 2 * MAP_W, 2 * MAP_H


def _c24(c: int) -> np.ndarray:
    return np.array([(c >> 16) & 255, (c >> 8) & 255, c & 255], np.uint8)


def _px_y(cfg: EyeConfig, mv: int) -> int:
    span = cfg.v_max_mv - cfg.v_min_mv
    q4 = (cfg.v_max_mv - mv) * MAP_H * 16 // span
    return int(min(max((q4 * 2) >> 4, 0), PANEL_H - 1))


def _px_x(pm: int) -> int:
    return int(min(max(((pm + 500) * PANEL_W) // 2000, 0), PANEL_W - 1))


def _line(img: np.ndarray, x0: float, y0: float, x1: float, y1: float, col: np.ndarray) -> None:
    n = int(max(abs(x1 - x0), abs(y1 - y0))) + 1
    xs = np.clip(np.round(np.linspace(x0, x1, n)).astype(int), 0, PANEL_W - 1)
    ys = np.clip(np.round(np.linspace(y0, y1, n)).astype(int), 0, PANEL_H - 1)
    img[ys, xs] = col


def guide_labels(cfg: EyeConfig) -> list[tuple[str, int, str]]:
    """ui_eye_guide: (kind, value, label) of the decision guides; configured values, not a standard's."""
    def volts(mv: int, unit: bool = True) -> str:
        cv = (abs(mv) + 5) // 10
        return ("-" if mv < 0 and cv else "") + f"{cv // 100}.{cv % 100:02d}" + ("V" if unit else "")
    low_dom = cfg.probe == PROBE_CH2
    dom = cfg.band_lo_mv if low_dom else cfg.band_hi_mv
    rec = cfg.band_hi_mv if low_dom else cfg.band_lo_mv
    out = [("dom", dom, "Dom " + volts(dom)), ("th", cfg.threshold_mv, "Th " + volts(cfg.threshold_mv)),
           ("rec", rec, "Rec " + volts(rec))]
    if cfg.mask_shape != MASK_OFF:
        h = (cfg.mask_hh_mv * (100 + cfg.mask_margin_pct) + 50) // 100
        hand = bool(cfg.flags & FLAG_MASK_HAND)
        mode = (" REL hand" if hand else " REL") if cfg.flags & FLAG_MASK_REL else (" hand" if hand else " ISO")
        out.append(("mask", cfg.mask_vc_mv - h,
                    f"Mask {volts(cfg.mask_vc_mv - h, False)}-{volts(cfg.mask_vc_mv + h)}{mode}"))
    sp = cfg.sp_pm()
    out.append(("sp", sp, f"SP {sp // 10}" + (f".{sp % 10}" if sp % 10 else "") + "%"))
    return out


LABEL_H = 14


def label_ys(line_y: list[int], mask: bool, y_top: int, y_bot: int) -> list[int]:
    """ui_eye_label_ys: the right margin's label tops for Dom / Th / Rec (just above each line, below it at the top,
    closer ones pushed down in screen order) and, with the mask on, the mask label one line under the lowest (one
    line above the highest when that would reach y_bot)."""
    ly = [y - LABEL_H if y > y_top + LABEL_H else y + 2 for y in line_y]
    out = [0] * 3
    first = last = 0
    for i, k in enumerate(sorted(range(3), key=lambda n: (ly[n], n))):
        out[k] = last + LABEL_H if i and ly[k] < last + LABEL_H else ly[k]
        if not i:
            first = out[k]
        last = out[k]
    if mask:
        out.append(last + LABEL_H if last + 2 * LABEL_H <= y_bot or first < y_top + LABEL_H else first - LABEL_H)
    return out


#: fw 0.4.16, the vertical scale of the Graded eye (ui_eye_vticks / ui_eye_vtick_label / ui_eye_scale_text; eye_view.c ev_draw_vscale)
VT_LADDER = (100, 200, 500, 1000, 2000, 5000, 10000, 20000)
VT_MAX = 24
VT_TEXT, VT_LINE = 0x808080, 0x303030
VT_TOP_END, NUMBERS_Y_SCREEN, PANEL_X0, PANEL_Y0 = 68, 412, 2, 49   # in panel pixels / on the screen


def vticks(cfg: EyeConfig) -> tuple[int, int, int]:
    """ui_eye_vticks: (first tick mV, step mV, count) of the vertical scale: the smallest step of 0.1 / 0.2 / 0.5 / 1 / 2 / 5 / 10 / 20 V
    that gives at most 10 ticks over the display range, the ticks at its multiples inside the range (at most VT_MAX)."""
    span = cfg.v_max_mv - cfg.v_min_mv
    st = next((x for x in VT_LADDER if span <= 10 * x), VT_LADDER[-1])
    first = -(-cfg.v_min_mv // st) * st
    n = 0
    while first + n * st <= cfg.v_max_mv:
        n += 1
    return first, st, min(n, VT_MAX)


def vtick_label(mv: int) -> str:
    """ui_eye_vtick_label: ``0``, ``0.5V``, ``-0.25V``, ``2V`` (the shortest exact form)."""
    if mv == 0:
        return "0"
    a = abs(mv)
    f = a % 1000
    return ("-" if mv < 0 else "") + str(a // 1000) + (("." + f"{f:03d}".rstrip("0")) if f else "") + "V"


def scale_text(cfg: EyeConfig) -> str:
    """ui_eye_scale_text: ``diff 0.5 V/div`` (CH1 / CH2 for a single-ended probe): the eye's scale, not the channel's."""
    st = vticks(cfg)[1]
    f = st % 1000
    return ("CH1 " if cfg.probe == PROBE_CH1 else "CH2 " if cfg.probe == PROBE_CH2 else "diff ") + str(st // 1000) + \
        (("." + f"{f:03d}".rstrip("0")) if f else "") + " V/div"


def vscale_labels(cfg: EyeConfig) -> list[tuple[int, int, str]]:
    """ev_draw_vscale's tick labels: (tick row, label top, text) in panel pixels, the labels that would meet the counter lines at the
    top left (above panel y VT_TOP_END) or the numbers line at the bottom left left out (their lines stay)."""
    first, st, n = vticks(cfg)
    out = []
    for i in range(n):
        v = first + i * st
        y = _px_y(cfg, v)
        y0 = y - 14
        if y0 < 0:
            y0 = y + 2
        if y0 < VT_TOP_END:
            continue
        sy = y0 + PANEL_Y0
        if sy + 14 > NUMBERS_Y_SCREEN and sy < NUMBERS_Y_SCREEN + 14:
            continue
        out.append((y, y0, vtick_label(v)))
    return out


def panel_rgb(m: np.ndarray, cfg: EyeConfig, res: EyeResult | None = None,
              levels: int = LEVELS) -> tuple[np.ndarray, list[tuple[int, int, str, str]]]:
    """The scope's trace area (728 x 400) as eye_view.c paints it in the cfg's render mode, and the texts it would
    put there (x, y, colour, text) for the caller to draw with any font."""
    img = np.zeros((PANEL_H, PANEL_W, 3), np.uint8)
    texts: list[tuple[int, int, str, str]] = []
    hits = res.mask_hits if res is not None else 0
    classic = bool(cfg.display & DISP_CLASSIC)
    numbers_y = 412 - 49

    def grid(bit: int, dim: int) -> None:
        for q in range(-1, 6):
            x = _px_x(q * 250)
            if q in (0, 4):
                img[:, x] = _c24(bit)
            else:
                img[::4, x] = _c24(dim)

    def hdots(y: int, col: int, step: int) -> None:
        img[y, ::step] = _c24(col)

    cells_rgb = None
    if classic:
        cells_rgb = map_rgb(m)
        img[:] = np.repeat(np.repeat(cells_rgb, 2, 0), 2, 1)
        grid(0x707070, 0x383838)
        img[_px_y(cfg, cfg.threshold_mv), :] = _c24(0x508CC8)
        hdots(_px_y(cfg, cfg.band_lo_mv), 0x508CC8, 3)
        hdots(_px_y(cfg, cfg.band_hi_mv), 0x508CC8, 3)
    else:
        grid(0x484848, 0x282828)
        # fw 0.4.16: the vertical scale, under the map and the guides, whatever Guides says
        first, st, nt = vticks(cfg)
        for i in range(nt):
            y = _px_y(cfg, first + i * st)
            hdots(y, VT_LINE, 8)
            img[y, :6] = _c24(0x484848)
        for _, y0, lab in vscale_labels(cfg):
            texts.append((8, y0, "#808080", lab))
        texts.append((6, PANEL_H + 8, "#808080", scale_text(cfg)))
        guides = [] if cfg.display & DISP_NOGUIDES else guide_labels(cfg)
        level_labels = []
        mask_label = None
        mask_span = next(((_px_y(cfg, v2), _px_y(cfg, v)) for kind, v, _ in guides if kind == "mask"
                          for v2 in [v + 2 * ((cfg.mask_hh_mv * (100 + cfg.mask_margin_pct) + 50) // 100)]), None)
        for kind, v, lab in guides:
            if kind in ("dom", "th", "rec"):
                y = _px_y(cfg, v)
                hdots(y, 0x505050 if kind == "th" else 0x285A5A, 2 if kind == "th" else 4)
                level_labels.append((y, lab))
            elif kind == "sp":
                # full height, dotted, broken at the mask so its hits stay readable
                x = _px_x(v)
                col = np.zeros(PANEL_H, bool)
                col[::2] = True
                if mask_span and mask_span[1] > mask_span[0] + 4:
                    col[max(mask_span[0] - 1, 0):mask_span[1] + 2] = False
                img[col, x] = _c24(0x285A5A)
                texts.append((x + 4, numbers_y - 22, "#609c9c", lab))
            elif kind == "mask":
                mask_label = lab
        if level_labels:
            ys = label_ys([y for y, _ in level_labels], mask_label is not None, 0, numbers_y - 22)
            for y, (_, lab) in zip(ys, level_labels + ([(0, mask_label)] if mask_label else [])):
                texts.append((PANEL_W - 4, y, "#609c9c", lab + "|r"))
        if guides and res is not None and res.sp_lo_pm != PM_NONE:
            x0, x1, yb = _px_x(res.sp_lo_pm), _px_x(res.sp_hi_pm), numbers_y - 6
            img[yb, x0:x1 + 1] = _c24(0x609C9C)
            img[yb - 3:yb + 1, x0] = _c24(0x609C9C)
            img[yb - 3:yb + 1, x1] = _c24(0x609C9C)
        if guides:
            texts.append((_px_x(0) + 4, numbers_y - 22, "#609c9c", "0 UI"))
            texts.append((_px_x(1000) + 4, numbers_y - 22, "#609c9c", "1 UI"))
        c565, painted = graded_565(m, cfg, hits, levels=levels)
        rgb = np.repeat(np.repeat(rgb565_to_rgb(c565), 2, 0), 2, 1)
        p2 = np.repeat(np.repeat(painted, 2, 0), 2, 1)
        img[p2] = rgb[p2]
        # the legend: the steps as a 128 x 6 bar under the warning line
        pal = palette565(cfg.display, levels)
        lx, ly = PANEL_W // 2 + 60, 24
        bar = rgb565_to_rgb(pal[1 + (np.arange(128) * levels) // 128])
        img[ly:ly + 6, lx:lx + 128] = bar[None, :, :]
        top = norm_top(np.asarray(m, np.int64), int(np.asarray(m).max()), cfg.display)
        hits_top = (top + 1) if cfg.display & DISP_LINEAR else int(round(2 ** ((top + 256) / 256) - 1))
        texts.append((lx - 10, ly - 4, "#609c9c", "1"))
        texts.append((lx + 132, ly - 4, "#609c9c", f"{hits_top if top else 1} hits"))
    poly = mask_polygon(cfg)
    if poly:
        col = _c24(0xFF3030 if hits else 0x80B0FF if cfg.flags & FLAG_MASK_REL else (0xFFFF00 if classic else 0xFFB000))
        pts = [((ph + 0.5) * PANEL_W / 2, _px_y(cfg, int(round(mv)))) for ph, mv in poly]
        for i in range(len(pts)):
            _line(img, *pts[i], *pts[(i + 1) % len(pts)], col)
    if res is not None and res.sp_lo_pm != PM_NONE:
        x, yt = _px_x(res.sp_rec_pm), _px_y(cfg, cfg.threshold_mv)
        img[max(yt - 8, 0):min(yt + 9, PANEL_H), x] = 255
    return img, texts


def _png(rgb: np.ndarray) -> bytes:
    h, w, _ = rgb.shape
    raw = b"".join(b"\x00" + rgb[y].tobytes() for y in range(h))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def render_png(m: np.ndarray, cfg: EyeConfig, res: EyeResult | None = None, title: str | None = None,
               levels: int = LEVELS) -> bytes:
    """PNG of the eye in the cfg's render mode (display byte: Graded by default, Classic as before canfd-render): axes in
    UI and mV, the map painted as the scope paints it, mask, threshold, band and the decision guides (Graded), the
    sample point and its usable window, the numbers. Falls back to the bare map (2 x 2 pixels per cell) when matplotlib
    is not installed."""
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
    except ImportError:  # pragma: no cover - the plot extra is optional
        rgba = map_rgba(m, cfg, res.mask_hits if res is not None else 0, levels)
        return _png(np.repeat(np.repeat(rgba[..., :3], 2, axis=0), 2, axis=1))

    fig, ax = plt.subplots(figsize=(9.6, 6.0), dpi=100)
    _draw_eye(ax, m, cfg, res, title, levels)
    buf = io.BytesIO()
    fig.tight_layout()
    fig.savefig(buf, format="png", facecolor=fig.get_facecolor())
    plt.close(fig)
    return buf.getvalue()


def _draw_eye(ax, m: np.ndarray, cfg: EyeConfig, res: EyeResult | None, title: str | None, levels: int) -> None:
    from matplotlib.patches import Polygon
    classic = bool(cfg.display & DISP_CLASSIC)
    ax.figure.patch.set_facecolor("black")
    ax.set_facecolor("black")
    hits = res is not None and res.mask_hits > 0
    ax.imshow(map_rgba(m, cfg, res.mask_hits if res is not None else 0, levels),
              extent=(-0.5, 1.5, cfg.v_min_mv, cfg.v_max_mv), aspect="auto", interpolation="nearest", origin="upper",
              zorder=1 if classic else 2)
    z = 3 if classic else 1
    for x in np.arange(-0.5, 1.51, 0.25):
        ax.axvline(x, color=("#404040" if x not in (0, 1) else "#808080") if classic else
                   ("#282828" if x not in (0, 1) else "#484848"), lw=0.6, zorder=z)
    if classic:
        ax.axhline(cfg.threshold_mv, color="#00c0ff", lw=0.8, ls="-", zorder=z)
        for b in (cfg.band_lo_mv, cfg.band_hi_mv):
            ax.axhline(b, color="#00c0ff", lw=0.6, ls=":", zorder=z)
    else:
        for kind, v, lab in guide_labels(cfg):
            if kind in ("dom", "th", "rec"):
                ax.axhline(v, color="#505050" if kind == "th" else "#285a5a", lw=0.7,
                           ls=(0, (2, 2)) if kind == "th" else ":", zorder=1)
                ax.text(1.49, v, lab, color="#609c9c", fontsize=7, ha="right", va="bottom", zorder=1)
            elif kind == "sp":
                ax.axvline(v / 1000, color="#285a5a", lw=0.7, ls=":", zorder=1)
                ax.text(v / 1000 + 0.01, cfg.v_min_mv + 0.10 * (cfg.v_max_mv - cfg.v_min_mv), lab, color="#609c9c",
                        fontsize=7, zorder=1)
            elif kind == "mask":
                pass
    poly = mask_polygon(cfg)
    if poly:
        ax.add_patch(Polygon(poly, closed=True, fill=False, lw=1.2, zorder=4,
                             ec="#ff3030" if hits else "#80b0ff" if cfg.flags & FLAG_MASK_REL else ("#ffff00" if classic else "#ffb000")))
        if not classic:
            lab = [lab for kind, _, lab in guide_labels(cfg) if kind == "mask"][0]
            ax.text(max(p[0] for p in poly) + 0.01, max(p[1] for p in poly), lab, color="#609c9c", fontsize=7,
                    va="bottom", zorder=4)
    if res is not None and res.sp_lo_pm != PM_NONE:
        # the usable sample-point window as a thin bracket near the bottom (it used to be a thick green bar on the
        # threshold line, which read like a trace), and the recommended sample point
        yb = cfg.v_min_mv + 0.05 * (cfg.v_max_mv - cfg.v_min_mv)
        ax.plot([res.sp_lo_pm / 1000, res.sp_lo_pm / 1000, res.sp_hi_pm / 1000, res.sp_hi_pm / 1000],
                [yb + 40, yb, yb, yb + 40], color="#30c030", lw=1.0, zorder=4)
        ax.text(res.sp_lo_pm / 1000, yb - 20, "SP usable", color="#30c030", fontsize=7, va="top", zorder=4)
        ax.axvline(res.sp_rec_pm / 1000, color="white", lw=0.8, ls="--", zorder=4)
    ax.set_xlim(-0.5, 1.5)
    ax.set_ylim(cfg.v_min_mv, cfg.v_max_mv)
    ax.set_xlabel("UI", color="white")
    ax.set_ylabel("mV (" + ("CANH - CANL" if cfg.probe == PROBE_DIFF else PROBE_NAMES[cfg.probe].upper()) + ")",
                  color="white")
    ax.tick_params(colors="white")
    rate = cfg.data_bps if (cfg.phase == PHASE_DATA and cfg.data_bps > cfg.nominal_bps) else cfg.nominal_bps
    d = display_describe(cfg.display)
    mode = "Classic" if classic else f"Graded {d['palette']} {d['intensity']}"
    head = title or f"CAN FD {PHASE_NAMES[cfg.phase]} phase {rate / 1e6:g} Mb/s, {CLOCK_NAMES[cfg.clock]} clock"
    ax.set_title(f"{head}  [{mode}]", color="white", fontsize=10)
    if not classic:
        # the density legend: the palette's steps, 1 hit to the scale's top
        mm = np.asarray(m, np.int64)
        top = norm_top(mm, int(mm.max()) if mm.size else 0, cfg.display)
        hits_top = (top + 1) if cfg.display & DISP_LINEAR else int(round(2 ** ((top + 256) / 256) - 1))
        pal = rgb565_to_rgb(palette565(cfg.display, levels)[1:levels + 1])
        ins = ax.inset_axes((0.62, 0.90, 0.25, 0.025))
        ins.imshow(pal[None, :, :], aspect="auto", interpolation="nearest")
        ins.set_xticks([0, levels - 1], ["1", f"{hits_top if top else 1} hits"], fontsize=7, color="white")
        ins.set_yticks([])
        ins.tick_params(colors="white", length=2)
    if res is not None:
        verdict = VERDICT_NAMES[res.verdict].upper() if res.verdict < 3 else str(res.verdict)
        rel = bool(cfg.flags & FLAG_MASK_REL)
        if rel and res.verdict in (V_PASS, V_FAIL):
            verdict = "REF " + verdict   # fw 0.4.16: the Auto-Track mask is a reference
        lines = [(f"Wfm {res.wfm_tested} / {res.wfm_failed} fail   Bits {res.uis_tested} / {res.uis_failed} fail   "
                 f"Hits {res.mask_hits + res.limit_hits}   {verdict}")]
        h = "-" if res.eye_height_mv == HEIGHT_NONE else f"{res.eye_height_mv / 1000:.2f} V"
        sp = ("SP usable -" if res.sp_lo_pm == PM_NONE else
              f"SP usable {res.sp_lo_pm / 10:.1f}-{res.sp_hi_pm / 10:.1f} %  rec. {res.sp_rec_pm / 10:.1f} %")
        lines.append(f"Eye H {h}  W {res.eye_width_pm / 1000:.2f} UI  {sp}  TIE {res.tie_rms_ps / 1000:.2f} ns rms  "
                     f"{res.spu_x10 / 10:g} samples/UI  "
                     + ("no mask" if cfg.mask_shape == MASK_OFF else "REL mask (ref)" if rel else
                        "0.5-0.9V mask (hand)" if cfg.flags & FLAG_MASK_HAND else "0.5-0.9V mask"))
        col = "#80b0ff" if rel and res.verdict in (V_PASS, V_FAIL) else {V_PASS: "#30ff30", V_FAIL: "#ff4040"}.get(res.verdict, "#c0c0c0")
        ax.text(0.01, 0.99, lines[0], transform=ax.transAxes, va="top", ha="left", color=col, fontsize=9,
                family="monospace", zorder=5)
        ax.text(0.01, 0.01, lines[1], transform=ax.transAxes, va="bottom", ha="left", color="white", fontsize=8,
                family="monospace", zorder=5)


def render_panel_png(panels: list[tuple[str, np.ndarray, EyeConfig, EyeResult | None, int]], cols: int = 2) -> bytes:
    """Several scope trace areas (panel_rgb, 728 x 400 pixels each, 1:1) in one PNG with a caption each: the
    side-by-side comparison of render modes / palettes on the same data. Needs matplotlib."""
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    rows = (len(panels) + cols - 1) // cols
    fig = plt.figure(figsize=(cols * PANEL_W / 100, rows * (PANEL_H + 40) / 100), dpi=100)
    fig.patch.set_facecolor("#101010")
    for i, (cap, m, cfg, res, levels) in enumerate(panels):
        r, c = divmod(i, cols)
        ax = fig.add_axes((c / cols, 1 - (r + 1) / rows, 1 / cols, PANEL_H / (PANEL_H + 40) / rows))
        img, texts = panel_rgb(m, cfg, res, levels)
        ax.imshow(img, interpolation="nearest")
        for x, y, col, t in texts:
            right = t.endswith("|r")
            ax.text(x, y, t[:-2] if right else t, color=col, fontsize=7, ha="right" if right else "left", va="top")
        ax.set_xticks([])
        ax.set_yticks([])
        ax.set_title(cap, color="white", fontsize=9, pad=3)
    buf = io.BytesIO()
    fig.savefig(buf, format="png", facecolor=fig.get_facecolor())
    plt.close(fig)
    return buf.getvalue()


# --- demo ---------------------------------------------------------------------------------------------------------------

SCENARIOS: dict[str, tuple[dict[str, Any], dict[str, Any]]] = {
    # name: (signal, eye config overrides)
    "nominal_500k_clean": ({"noise_mv": 6}, {"phase": PHASE_NOMINAL}),
    "data_2M_clean": ({"noise_mv": 6}, {"phase": PHASE_DATA}),
    "data_2M_ringing_jitter": ({"noise_mv": 12, "ring_amp": 0.25, "ring_mhz": 15, "jitter_ns": 4},
                               {"phase": PHASE_DATA}),
    "data_5M_marginal": ({"data_bps": 5_000_000, "noise_mv": 12, "ring_amp": 0.2, "ring_mhz": 25, "jitter_ns": 3},
                         {"phase": PHASE_DATA, "data_bps": 5_000_000}),
    "data_2M_glitches_fail": ({"noise_mv": 8, "glitch_prob": 1.0}, {"phase": PHASE_DATA}),
    # fw 0.4.14: the ACK slot is driven by the receivers behind the loop delay, so its edge is off the data grid (late here); the ACK
    # edge filter keeps it out of the hits and the TIE
    "data_5M_late_ack": ({"data_bps": 5_000_000, "noise_mv": 12, "ack_delay_ns": (0, 250)},
                         {"phase": PHASE_DATA, "data_bps": 5_000_000}),
    "data_2M_late_ack": ({"noise_mv": 8, "jitter_ns": 3, "ack_delay_ns": (150, 150), "data_bytes": (2, 6)},
                         {"phase": PHASE_DATA}),
    # fw 0.4.15: the first word of every record is the signal two words after its end (a full-depth record on real hardware); the
    # record-start guard keeps the false edge near sample 1 out of the fold, the TIE and the mask test
    "data_2M_stale_start": ({"noise_mv": 8, "jitter_ns": 3, "stale_start": 2}, {"phase": PHASE_DATA}),
    "data_2M_wrong_rate": ({"data_bps": 2_000_000, "noise_mv": 6}, {"phase": PHASE_DATA, "data_bps": 2_500_000}),
}


def run_scenario(sig: CanFdSignal, cfg: EyeConfig, captures: int, seed: int = 1,
                 sample_ps: int | None = None) -> EyeEngine:
    rng = np.random.default_rng(seed)
    eng = EyeEngine(cfg)
    eng.state = ST_RUNNING
    ps = sample_ps or suggest_sample_ps(cfg)
    for _ in range(captures):
        a, b, l1, l2 = synth_capture(sig, rng, sample_ps=ps)
        eng.add_capture(a, b, ps, l1, l2)
    return eng


def demo(out: Path, captures: int = 40, seed: int = 1) -> dict[str, Any]:
    out.mkdir(parents=True, exist_ok=True)
    summary: dict[str, Any] = {}
    for name, (sd, cd) in SCENARIOS.items():
        sig = CanFdSignal.from_dict(sd)
        cfg = EyeConfig.defaults()
        for k, v in cd.items():
            setattr(cfg, k, v)
        eng = run_scenario(sig, cfg, captures, seed)
        res = eng.result()
        png = render_png(eng.map, cfg, res, title=name.replace("_", " "))
        (out / f"eye_{name}.png").write_bytes(png)
        summary[name] = res.describe()
    (out / "summary.json").write_text(json.dumps(summary, indent=1))
    return summary


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="python -m fnirsi1013d.canfd_eye", description=__doc__.split("\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    d = sub.add_parser("demo", help="render the eye of several synthetic scenarios to PNG")
    d.add_argument("--out", type=Path, required=True)
    d.add_argument("--captures", type=int, default=40)
    d.add_argument("--seed", type=int, default=1)
    a = ap.parse_args(argv)
    if a.cmd == "demo":
        s = demo(a.out, a.captures, a.seed)
        for k, v in s.items():
            sp = v["sample_point"]
            print(f"{k:28s} {v['verdict']:5s} wfm {v['waveforms']['tested']:3d}/{v['waveforms']['failed']:<3d} "
                  f"bits {v['bits']['tested']:6d}/{v['bits']['failed']:<5d} hits {v['mask_hits']:6d} "
                  f"H {v['eye_height_mv']} mV W {v['eye_width_ui']:.2f} UI SP {sp['usable_pct']} rec {sp['recommended_pct']} "
                  f"TIE {v['tie_ns']['rms']:.2f} ns ppm {v['bit_rate_deviation_ppm']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
