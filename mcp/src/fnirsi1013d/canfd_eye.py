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

PHASE_NOMINAL, PHASE_DATA = 0, 1
PROBE_DIFF, PROBE_CH1, PROBE_CH2 = 0, 1, 2
CLOCK_RECOVERED, CLOCK_FIXED = 0, 1
SYNC_BOTH, SYNC_RISING, SYNC_FALLING = 0, 1, 2
MASK_OFF, MASK_RECT, MASK_HEX = 0, 1, 2
CRIT_HITS, CRIT_WAVEFORMS = 0, 1
FLAG_STOP_ON_FAIL = 0x01
LIMIT_HI_OFF, LIMIT_LO_OFF = 32767, -32768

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

_CFG_STRUCT = struct.Struct("<IIIIBBBBhHhhhhHHBBHHhHhhhBBHIHH")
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
    mask_hh_mv: int = 300
    mask_margin_pct: int = 0
    limit_hi_mv: int = LIMIT_HI_OFF
    limit_lo_mv: int = LIMIT_LO_OFF
    criterion: int = CRIT_HITS
    flags: int = 0
    fail_limit: int = 0
    test_waveforms: int = 0
    sp_tol_ppm: int = 1000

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
            c.mask_vc_mv = c.threshold_mv
            c.mask_hh_mv = 150
        return c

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
        if self.flags & ~FLAG_STOP_ON_FAIL:
            return 53
        if self.sp_tol_ppm > 50_000:
            return 60
        return None

    def pack(self) -> bytes:
        return _CFG_STRUCT.pack(self.mask, self.effects, self.nominal_bps, self.data_bps, self.phase, self.probe,
                                self.clock, self.sync_edge, self.threshold_mv, self.hysteresis_mv, self.band_lo_mv,
                                self.band_hi_mv, self.v_min_mv, self.v_max_mv, self.sp_nominal_pm, self.sp_data_pm,
                                self.mask_shape, self.persist, self.mask_hw_pm, self.mask_corner_pm, self.mask_vc_mv,
                                self.mask_hh_mv, self.mask_margin_pct, self.limit_hi_mv, self.limit_lo_mv,
                                self.criterion, self.flags, self.fail_limit, self.test_waveforms, self.sp_tol_ppm, 0)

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
            "mask": {"shape": pick(MASK_NAMES, self.mask_shape), "half_width_ui": self.mask_hw_pm / 1000,
                     "corner_ui": self.mask_corner_pm / 1000, "centre_mv": self.mask_vc_mv,
                     "half_height_mv": self.mask_hh_mv, "margin_pct": self.mask_margin_pct,
                     "kind": "user keep-out mask (not a standard compliance mask)"},
            "limits_mv": {"upper": None if self.limit_hi_mv == LIMIT_HI_OFF else self.limit_hi_mv,
                          "lower": None if self.limit_lo_mv == LIMIT_LO_OFF else self.limit_lo_mv},
            "persistence": pick(PERSIST_NAMES, self.persist), "criterion": pick(CRITERION_NAMES, self.criterion),
            "fail_limit": self.fail_limit, "stop_on_fail": bool(self.flags & FLAG_STOP_ON_FAIL),
            "test_waveforms": self.test_waveforms or "continuous", "sp_tolerance_ppm": self.sp_tol_ppm,
        }


#: EYE_SET_CFG: the fields each mask bit carries (eye_cfg_merge)
MASK_FIELDS: dict[int, tuple[str, ...]] = {
    M_RATES: ("nominal_bps", "data_bps"), M_PHASE: ("phase",), M_PROBE: ("probe",), M_CLOCK: ("clock", "sync_edge"),
    M_LEVELS: ("threshold_mv", "hysteresis_mv", "band_lo_mv", "band_hi_mv"), M_RANGE: ("v_min_mv", "v_max_mv"),
    M_SAMPLE_POINT: ("sp_nominal_pm", "sp_data_pm"),
    M_MASK: ("mask_shape", "mask_hw_pm", "mask_corner_pm", "mask_vc_mv", "mask_hh_mv", "mask_margin_pct"),
    M_LIMITS: ("limit_hi_mv", "limit_lo_mv"), M_PERSIST: ("persist",),
    M_CRITERION: ("criterion", "flags", "fail_limit", "test_waveforms"), M_SP_TOL: ("sp_tol_ppm",),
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
    52: "criterion must be hits or waveforms", 53: "flags: only stop_on_fail (bit 0)",
    60: "the sample-point tolerance must be 0 .. 50,000 ppm",
}


def cfg_error_text(detail: int) -> str:
    return CFG_ERRORS.get(int(detail), f"bad field at offset {detail}")


def merge_cfg(cur: EyeConfig, req: EyeConfig) -> tuple[EyeConfig | None, int, int | None]:
    """eye_cfg_merge: (merged config, effects E_*, None) or (None, 0, E_BAD_ARG detail). DEFAULTS applies first (the
    request's probe when PROBE is masked), then the other masked fields; the merged result is checked."""
    mask = req.mask
    if mask & ~M_ALL:
        return None, 0, 0
    if req.effects:
        return None, 0, 4
    n = dataclasses.replace(cur, mask=0, effects=0)
    if mask & M_DEFAULTS:
        n = EyeConfig.defaults(req.probe if mask & M_PROBE else cur.probe)
    for bit, names in MASK_FIELDS.items():
        if mask & bit:
            for k in names:
                setattr(n, k, getattr(req, k))
    bad = n.check()
    if bad is not None:
        return None, 0, bad
    eff = (E_MAP_CLEARED if mask & M_CLEARS_MAP else 0) | (E_COUNTS_CLEARED if mask & M_CLEARS_COUNTS else 0)
    return n, eff, None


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
        self.clear_counts()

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
        self.edges_used = self.runs = 0
        self.tie_sum = 0
        self.tie_sq = 0
        self.tie_min = 0x7FFFFFFF
        self.tie_max = -0x80000000
        self.tie_n = 0
        self.ppm_sum = 0
        self.ppm_n = 0
        self.seq += 1
        if self.state == ST_DONE:
            self.state = ST_RUNNING

    # one capture -------------------------------------------------------------------------------------------------------

    def add_capture(self, ch1: np.ndarray, ch2: np.ndarray, sample_ps: int, lut1: np.ndarray,
                    lut2: np.ndarray) -> int:
        c = self.cfg
        if self.state != ST_RUNNING:
            return 0
        ch1 = np.asarray(ch1, dtype=np.int64)[:MAX_SAMPLES]
        ch2 = np.asarray(ch2, dtype=np.int64)[:MAX_SAMPLES]
        n = len(ch1)
        lut1 = np.asarray(lut1, dtype=np.int64)
        lut2 = np.asarray(lut2, dtype=np.int64)
        tn = bit_q16(c.nominal_bps, sample_ps)
        td = bit_q16(c.data_bps, sample_ps) if c.data_bps > c.nominal_bps else 0
        tshow = td if (c.phase == PHASE_DATA and td) else tn
        self._g = mask_geo(c)
        self.captures += 1
        self.seq += 1
        self.sample_ps = sample_ps
        self.t_shown = tshow
        self._cap_uis = 0
        self._cap_hits = 0
        self._folded = 0
        self._warn = 0
        if tshow < (FEW_SPU << 16):
            self._warn |= W_FEW_SPU

        a, la = (ch2, lut2) if c.probe == PROBE_CH2 else (ch1, lut1)
        clip = bool(np.any((a == 0) | (a == 255)))
        v = la[a]
        if c.probe == PROBE_DIFF:
            clip = clip or bool(np.any((ch2 == 0) | (ch2 == 255)))
            v = v - lut2[ch2]
        self.work = np.clip(v, -32768, 32767)
        if clip:
            self._warn |= W_CLIPPED

        et, ep, overflow = edges(self.work, c.threshold_mv, c.hysteresis_mv)
        m = len(et)
        self.nedges = m
        self._et = [int(x) for x in et]
        self._use = [0] * m
        self._ep = [int(x) for x in ep]
        self._n = n
        self._tn, self._td = tn, td
        if overflow:
            self._warn |= W_OVERFLOW
        if m < 2:
            self._warn |= W_NO_EDGES

        if m and tn:
            idle = IDLE_BITS * tn
            self._cls = [classify(self._et[i + 1] - self._et[i], tn, td) for i in range(m - 1)] + [C_NEITHER]
            j0 = 0
            while j0 < m:
                j1 = j0
                while j1 + 1 < m and self._et[j1 + 1] - self._et[j1] <= idle:
                    j1 += 1
                started = j0 > 0 or self._et[j0] > idle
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
        return self._folded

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
            self._region(a, b + 1, self._td, KMAX_D, PHASE_DATA)
            if started:
                self._region(j0, a - 1, self._tn, KMAX_N, PHASE_NOMINAL)
            if ended:
                self._region(b + 2, j1, self._tn, KMAX_N, PHASE_NOMINAL)
        elif any_n or started or ended:
            self._region(j0, j1, self._tn, KMAX_N, PHASE_NOMINAL)

    def _region(self, r0: int, r1: int, t: int, kmax: int, phase: int) -> None:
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
        self._run(start, last, t)

    def _sync_ok(self, pol: int) -> bool:
        s = self.cfg.sync_edge
        return s == SYNC_BOTH or (s == SYNC_RISING and pol) or (s == SYNC_FALLING and not pol)

    def _run(self, i0: int, i1: int, t: int) -> None:
        c = self.cfg
        e, ep = self._et, self._ep
        if i1 < i0 or t < (MIN_T_SAMPLES << 16):
            return
        use = self._use
        if sum(use[i0:i1 + 1]) < MIN_RUN_EDGES:
            return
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
            return
        tf = t
        if c.clock == CLOCK_RECOVERED:
            rate_bad = False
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
            if rate_bad:
                self._warn |= W_RATE
            else:
                self.ppm_sum += div_round((t - tf) * 1_000_000, tf)
                self.ppm_n += 1
        phi = div_round(st - tf * sk, n)

        k = 0
        prev = i0
        for i in range(i0, i1 + 1):
            if not use[i]:
                continue
            if i > i0:
                k += (e[i] - e[prev] + t // 2) // t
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
        row = np.minimum(((vmax - v[inr]) * MAP_H) // span, MAP_H - 1)
        cc = col[inr]
        x1 = cc + HALF_COLS
        x2 = np.where(cc >= HALF_COLS, cc - HALF_COLS, cc + UI_COLS + HALF_COLS)
        add = np.zeros(MAP_H * MAP_W, np.int64)
        np.add.at(add, row * MAP_W + x1, 1)
        np.add.at(add, row * MAP_W + x2, 1)
        add = add.reshape(MAP_H, MAP_W)
        touched = add > 0
        if np.any(touched):
            self.map[touched] = np.minimum(self.map[touched] + add[touched], 0xFFFF)
            self.map_max = max(self.map_max, int(self.map[touched].max()))

        hit = np.zeros(cnt, bool)
        g = self._g
        if g.on:
            dx = (((p >> 16) - g.sp + 32768) & 0xFFFF) - 32768
            mh = mask_inside(dx, v - g.vc, g.w, g.c, g.h)
            self.mask_hits += int(mh.sum())
            hit |= mh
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
    if fd:
        out.append((0, td * sig.sp_data + tn * (1 - sig.sp_nominal)))   # CRC delimiter
    else:
        out.append((0, tn))
    out.append((1, tn))                                                # ACK slot (another node drives dominant)
    idle = int(rng.integers(sig.idle_bits[0], sig.idle_bits[1] + 1))
    out.append((0, tn * (1 + 7 + 3 + idle)))                          # ACK delimiter, EOF, IFS, idle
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
    vd = synth_diff(sig, rng, n * sample_ps / 1000, dt, start=start)
    vd = front_end(vd, dt, sig.bandwidth_mhz)
    off = int(rng.integers(0, oversample))
    vd = vd[off::oversample][:n]
    if len(vd) < n:
        vd = np.concatenate([vd, np.full(n - len(vd), vd[-1])])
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

def _heat(x: np.ndarray) -> np.ndarray:
    """0..1 -> RGB uint8 (dark blue, blue, cyan, green, yellow, red, white)."""
    stops = np.array([[0, 0, 40], [0, 0, 255], [0, 255, 255], [0, 255, 0], [255, 255, 0], [255, 0, 0], [255, 255, 255]],
                     float)
    pos = np.clip(x, 0, 1) * (len(stops) - 1)
    i = np.minimum(pos.astype(int), len(stops) - 2)
    f = (pos - i)[..., None]
    return (stops[i] * (1 - f) + stops[i + 1] * f).astype(np.uint8)


def map_rgb(m: np.ndarray) -> np.ndarray:
    """The density map as RGB (square-root brightness of count / max, as the scope paints it; empty = black)."""
    m = np.asarray(m, dtype=float)
    mx = m.max() if m.size else 0
    rgb = np.zeros(m.shape + (3,), np.uint8)
    if mx > 0:
        lit = m > 0
        rgb[lit] = _heat(0.15 + 0.85 * np.sqrt(m[lit] / mx))
    return rgb


def _png(rgb: np.ndarray) -> bytes:
    h, w, _ = rgb.shape
    raw = b"".join(b"\x00" + rgb[y].tobytes() for y in range(h))

    def chunk(tag: bytes, data: bytes) -> bytes:
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def render_png(m: np.ndarray, cfg: EyeConfig, res: EyeResult | None = None, title: str | None = None) -> bytes:
    """PNG of the eye: axes in UI and mV, mask, threshold, band, sample points and the numbers. Falls back to the bare
    map (2 x 2 pixels per cell) when matplotlib is not installed."""
    try:
        import matplotlib
        matplotlib.use("Agg")
        import matplotlib.pyplot as plt
        from matplotlib.patches import Polygon
    except ImportError:  # pragma: no cover - the plot extra is optional
        return _png(np.repeat(np.repeat(map_rgb(m), 2, axis=0), 2, axis=1))

    fig, ax = plt.subplots(figsize=(9.6, 6.0), dpi=100)
    fig.patch.set_facecolor("black")
    ax.set_facecolor("black")
    ax.imshow(map_rgb(m), extent=(-0.5, 1.5, cfg.v_min_mv, cfg.v_max_mv), aspect="auto", interpolation="nearest",
              origin="upper")
    for x in np.arange(-0.5, 1.51, 0.25):
        ax.axvline(x, color="#404040" if x not in (0, 1) else "#808080", lw=0.6)
    ax.axhline(cfg.threshold_mv, color="#00c0ff", lw=0.8, ls="-")
    for b in (cfg.band_lo_mv, cfg.band_hi_mv):
        ax.axhline(b, color="#00c0ff", lw=0.6, ls=":")
    poly = mask_polygon(cfg)
    hits = res is not None and (res.mask_hits > 0)
    if poly:
        ax.add_patch(Polygon(poly, closed=True, fill=False, ec="#ff3030" if hits else "#ffff00", lw=1.5))
    if res is not None and res.sp_lo_pm != PM_NONE:
        # the usable sample-point window, drawn on the threshold line, and the recommended sample point
        ax.plot([res.sp_lo_pm / 1000, res.sp_hi_pm / 1000], [cfg.threshold_mv] * 2, color="#30ff30", lw=4, alpha=0.8,
                solid_capstyle="butt")
        ax.axvline(res.sp_rec_pm / 1000, color="white", lw=1.0, ls="--")
    ax.set_xlim(-0.5, 1.5)
    ax.set_ylim(cfg.v_min_mv, cfg.v_max_mv)
    ax.set_xlabel("UI", color="white")
    ax.set_ylabel("mV (" + ("CANH - CANL" if cfg.probe == PROBE_DIFF else PROBE_NAMES[cfg.probe].upper()) + ")",
                  color="white")
    ax.tick_params(colors="white")
    rate = cfg.data_bps if (cfg.phase == PHASE_DATA and cfg.data_bps > cfg.nominal_bps) else cfg.nominal_bps
    head = title or f"CAN FD {PHASE_NAMES[cfg.phase]} phase {rate / 1e6:g} Mb/s, {CLOCK_NAMES[cfg.clock]} clock"
    ax.set_title(head, color="white")
    if res is not None:
        verdict = VERDICT_NAMES[res.verdict].upper() if res.verdict < 3 else str(res.verdict)
        lines = [(f"Wfm {res.wfm_tested} / {res.wfm_failed} fail   Bits {res.uis_tested} / {res.uis_failed} fail   "
                 f"Hits {res.mask_hits + res.limit_hits}   {verdict}")]
        h = "-" if res.eye_height_mv == HEIGHT_NONE else f"{res.eye_height_mv / 1000:.2f} V"
        sp = ("SP usable -" if res.sp_lo_pm == PM_NONE else
              f"SP usable {res.sp_lo_pm / 10:.1f}-{res.sp_hi_pm / 10:.1f} %  rec. {res.sp_rec_pm / 10:.1f} %")
        lines.append(f"Eye H {h}  W {res.eye_width_pm / 1000:.2f} UI  {sp}  TIE {res.tie_rms_ps / 1000:.2f} ns rms  "
                     f"{res.spu_x10 / 10:g} samples/UI  user mask")
        col = {V_PASS: "#30ff30", V_FAIL: "#ff4040"}.get(res.verdict, "#c0c0c0")
        ax.text(0.01, 0.99, lines[0], transform=ax.transAxes, va="top", ha="left", color=col, fontsize=9,
                family="monospace")
        ax.text(0.01, 0.01, lines[1], transform=ax.transAxes, va="bottom", ha="left", color="white", fontsize=8,
                family="monospace")
    buf = io.BytesIO()
    fig.tight_layout()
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
