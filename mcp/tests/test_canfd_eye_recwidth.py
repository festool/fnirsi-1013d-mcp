"""CAN FD eye: the ISO 11898-2:2016 recessive bit width tBit(Bus) (fw 0.4.17, protocol 1.41, row 84; information only, never graded).

The Python mirror (canfd_eye.py) against the firmware engine (eye_core.c via eye_cli, bit for bit), the real 152 cm bench captures (the
fixture fixtures/eye_recw_caps.npz: 12 of the 120 captures per rate), an independent floating point version of the algorithm, the wire
body (160 bytes, 128 from older firmware), the quality object, the simulator and the tools.

docs/plans/canfd-eye-render.md section 22 holds the definition (ISO 11898-2:2016 Figure 5, Tables 13 / 14), the caveat and the offline table."""

from __future__ import annotations

import dataclasses
import struct
from pathlib import Path

import numpy as np
import pytest
from test_canfd_eye import make_caps
from test_canfd_eye_mask_mode import bench_cfg
from test_canfd_eye_quality import _auto, _same, eye_cli, eye_shot, run_py  # noqa: F401  (eye_cli / eye_shot are fixtures)
from test_canfd_eye_sim import scope_of, start_and_poll  # noqa: F401  (scope_of is a fixture)
from test_server import client_for

from fnirsi1013d import canfd_eye as E
from fnirsi1013d import protocol as P

FIX = Path(__file__).parent / "fixtures" / "eye_recw_caps.npz"
GLOW = Path("/Users/tommy/Documents/Projects/ai_agents/fnirsi-test/glowdata/short1m_2026-12-20")


def fixture(rate: str):
    z = np.load(FIX)
    return list(zip(z[rate + "_ch1"], z[rate + "_ch2"])), int(z["sample_ps"]), z["lut"]


# What the Python engine (= the C engine, see below) gives on the fixture: n, min, mean, max in ps (12 captures of the 120 per rate; the
# complete sets give 2M 985 pulses 487.28 / 488.65 / 490.47 ns, 5M 2575 184.83 / 187.36 / 189.10 ns, 8M 4084 109.06 / 111.20 / 113.35 ns)
FIX_EXPECT = {"2m": (2_000_000, 122, 487_312, 488_609, 490_397, E.RW_T_13),
              "5m": (5_000_000, 230, 185_841, 187_480, 188_967, E.RW_T_14),
              "8m": (8_000_000, 386, 109_911, 111_103, 113_247, E.RW_T_NONE)}


# --- the real captures ----------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("rate", ["2m", "5m", "8m"])
def test_fixture_values_and_c_equals_python(eye_cli, rate):
    """C = Python bit for bit (the whole 160-byte body), and the values the offline table of the plan quotes."""
    bps, n, lo, mean, hi, table = FIX_EXPECT[rate]
    caps, ps, lut = fixture(rate)
    eng, body = _same(eye_cli, bench_cfg(bps), caps, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert len(body) == E.QUALITY_LEN == 664
    assert (q.rw_n, q.rw_min_ps, q.rw_mean_ps, q.rw_max_ps) == (n, lo, mean, hi) and q.rw_nr == 0   # fw 0.4.19: the same values, nothing not reached
    assert q.gate == E.QG_OK and q.rw_state == E.RW_ST_OK and q.rw_reason == E.RW_R_NONE and q.rw_table == table
    assert q.rw_ui_ps == 10 ** 12 // bps
    d = q.recessive_width_describe()
    assert d["state"] == "ok" and d["n"] == n and d["min_ns"] == lo / 1000 and d["mean_ns"] == mean / 1000 and d["max_ns"] == hi / 1000
    if table == E.RW_T_NONE:
        assert d["iso"] is None and q.rw_lo_ns == q.rw_hi_ns == 0 and q.rw_cmp == 0
        assert d["ui_ns"] == 125.0                                                  # the nominal 1 / rate of 8 Mbit/s
    else:
        want = {E.RW_T_13: ("Table 13", 435, 530), E.RW_T_14: ("Table 14", 155, 210)}[table]
        assert (d["iso"]["table"], d["iso"]["lo_ns"], d["iso"]["hi_ns"]) == want
        assert d["iso"]["mean_in_range"] is True and d["iso"]["in_range"] is True and q.rw_cmp == 3


def float_pulses(v: np.ndarray, dt_ns: float, ui_ns: float, lo: float = 0.5, hi: float = 0.9):
    """The algorithm in floating point, independently written (the prototype of the design, with the 'armed' rule): the widths in ns of the
    single-bit recessive pulses of one record (volts), first two samples dropped."""
    v = v[2:]
    out, i, n, armed = [], 1, len(v), bool(v[0] >= hi)
    while i < n:
        if armed and v[i - 1] > lo >= v[i]:
            f = i - 1 + (v[i - 1] - lo) / (v[i - 1] - v[i])
            j = i
            while j < n and v[j] < hi:
                j += 1
            if j >= n:
                break
            r = j - 1 + (hi - v[j - 1]) / (v[j] - v[j - 1])
            w = (r - f) * dt_ns
            if 0.5 * ui_ns <= w < 1.5 * ui_ns:
                out.append(w)
            armed, i = True, j
        elif v[i] >= hi:
            armed = True
        i += 1
    return out


@pytest.mark.parametrize("rate", ["2m", "5m", "8m"])
def test_fixture_agrees_with_the_floating_point_algorithm(rate):
    """The integer engine against a float version of the same definition on the same lookup-table volts: the mean within 0.1 ns, the
    extremes within 0.5 ns, and no more pulses lost than the ACK filter dropped edges."""
    bps, n, lo, mean, hi, _ = FIX_EXPECT[rate]
    caps, ps, lut = fixture(rate)
    w: list[float] = []
    for a, b in caps:
        w += float_pulses((lut[a].astype(float) - lut[b].astype(float)) / 1000, ps / 1000, 1e9 / bps)
    eng = run_py(bench_cfg(bps), caps, ps, lut, lut)
    q = eng.quality()
    assert 0 <= len(w) - q.rw_n <= eng.ack_edges
    assert abs(np.mean(w) - q.rw_mean_ps / 1000) < 0.1
    assert abs(min(w) - q.rw_min_ps / 1000) < 0.5 and abs(max(w) - q.rw_max_ps / 1000) < 0.5


@pytest.mark.skipif(not GLOW.is_dir(), reason="the bench captures are not on this machine")
@pytest.mark.parametrize("rate,bps,proto_med,proto_lo,proto_hi,nominal", [("2M", 2_000_000, 488.6, 487.0, 490.1, 500),
                                                                       ("5M", 5_000_000, 187.3, 185.4, 189.3, 200),
                                                                       ("8M", 8_000_000, 111.2, 109.3, 113.1, 125)])
def test_complete_sets_against_the_prototype(rate, bps, proto_med, proto_lo, proto_hi, nominal):
    """The 120 captures of each rate (152 cm line, not in the repository): the engine against the prototype's numbers
    (fnirsi-test/tbit_proto_2026-12-20.py, floating point volts): the mean within 1 ns and the extremes within 1 ns. The engine's count is the
    prototype's less the pulses at a dropped ACK edge."""
    caps = []
    for f in sorted((GLOW / rate / "raw").glob("cap_*.npz")):
        d = np.load(f, allow_pickle=True)
        caps.append((np.clip(np.round(d["CH1_codes"]), 0, 255).astype(np.uint8), np.clip(np.round(d["CH2_codes"]), 0, 255).astype(np.uint8)))
    lut = np.load(FIX)["lut"]
    eng = run_py(bench_cfg(bps), caps, 5000, lut, lut)
    q = eng.quality()
    assert q.rw_state == E.RW_ST_OK and len(caps) == 120
    assert abs(q.rw_mean_ps / 1000 - proto_med) < 1.0 and abs(q.rw_min_ps / 1000 - proto_lo) < 1.0 and abs(q.rw_max_ps / 1000 - proto_hi) < 1.0
    assert q.rw_n >= {"2M": 984, "5M": 2575, "8M": 4084}[rate] - 2 and q.rw_ui_ps == nominal * 1000


# --- C = Python on synthetic traffic, single-ended and with the filter off ----------------------------------------------------------


@pytest.mark.parametrize("bps,sig_kw", [(2_000_000, {"data_bps": 2_000_000, "noise_mv": 10}), (5_000_000, {"data_bps": 5_000_000, "noise_mv": 10}),
                                        (8_000_000, {"data_bps": 8_000_000, "noise_mv": 6, "ring_amp": 0.1})])
def test_synthetic_traffic_matches_c(eye_cli, bps, sig_kw):
    ps = 5000
    caps, l1, l2 = make_caps(E.CanFdSignal(**sig_kw), 14, seed=31, ps=ps)
    cfg = _auto(E.EyeConfig.defaults())
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, bps, E.PHASE_DATA
    eng, body = _same(eye_cli, cfg, caps, ps, l1, l2)
    q = E.EyeQuality.unpack(body)
    assert q.rw_n > 0 and q.rw_min_ps <= q.rw_mean_ps <= q.rw_max_ps and q.rw_ui_ps == 10 ** 12 // bps
    # the single-bit window: 0.5 .. 1.5 UI
    assert 0.5 * q.rw_ui_ps <= q.rw_min_ps and q.rw_max_ps < 1.5 * q.rw_ui_ps


def test_filter_off_and_single_ended_match_c(eye_cli):
    caps, ps, lut = fixture("2m")
    cfg = bench_cfg(2_000_000)
    eng_on, _ = _same(eye_cli, cfg, caps, ps, lut, lut)
    # (eye_cli's "nofilter" is outside the helper: run the Python engine with the filter off and compare with its own filter-on numbers)
    eng_off = E.EyeEngine(dataclasses.replace(cfg))
    eng_off.state, eng_off.ack_filter = E.ST_RUNNING, 0
    for a, b in caps:
        eng_off.add_capture(a, b, ps, lut, lut)
    assert eng_off.rw_n >= eng_on.rw_n and eng_off.ack_edges == 0
    for probe in (E.PROBE_CH1, E.PROBE_CH2):
        c1 = _auto(E.EyeConfig.defaults(probe))
        c1.nominal_bps, c1.data_bps, c1.phase = 500_000, 2_000_000, E.PHASE_DATA
        eng, body = _same(eye_cli, c1, caps, ps, lut, lut)
        q = E.EyeQuality.unpack(body)
        assert (q.rw_state, q.rw_reason, q.rw_n, q.rw_mean_ps) == (E.RW_ST_NA, E.RW_R_SINGLE, 0, 0)
        d = q.recessive_width_describe()
        assert d["state"] == "n/a" and "single-ended" in d["reason"] and d["n"] == 0 and d["mean_ns"] is None


# --- the definition on constructed records ------------------------------------------------------------------------------------------


def pwl(knots: list[tuple[float, float]], n: int, lut=None) -> np.ndarray:
    """A record of ``n`` samples through the (sample, mV) knots, as ch1 codes of the engine's 20 mV test table (ch2 = 128 = 0 mV)."""
    t = np.arange(n)
    mv = np.interp(t, [k[0] for k in knots], [k[1] for k in knots])
    return np.clip(np.round(128 + mv / 20), 1, 254).astype(np.uint8)


def pulse_record(dur: list[float], rise: float = 6.0, dom: float = 2000.0, gap: float = 300.0) -> np.ndarray:
    """Recessive pulses on a dominant level: pulse k falls over ``rise`` samples from t_f and rises again ``dur[k]`` samples after the start of the
    fall: VDiff passes 0.5 V at t_f + 0.75 rise and 0.9 V at t_f + dur + 0.45 rise, so the width is dur - 0.3 rise."""
    k, t = [(0.0, dom)], gap
    for d in dur:
        k += [(t, dom), (t + rise, 0.0), (t + d, 0.0), (t + d + rise, dom)]
        t += d + gap
    return pwl(k, int(t + gap))


LUT20 = np.array([(c - 128) * 20 for c in range(256)], np.int64)


def engine_for(bps: int = 2_000_000, probe: int = E.PROBE_DIFF, guard: int = E.REC_GUARD) -> E.EyeEngine:
    cfg = E.EyeConfig.defaults(probe)
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, bps, E.PHASE_DATA
    cfg.auto_status, cfg.flags = E.AUTO_PRESET | E.AUTO_LEVELS, cfg.flags | E.FLAG_AUTO_OFF
    eng = E.EyeEngine(cfg)
    eng.state, eng.ack_filter, eng.rec_guard = E.ST_RUNNING, 0, guard
    return eng


def feed(eng: E.EyeEngine, rec: np.ndarray, probe_ch2: np.ndarray | None = None) -> None:
    eng.add_capture(rec, np.full(len(rec), 128, np.uint8) if probe_ch2 is None else probe_ch2, 5000, LUT20, LUT20)


def test_single_bit_pulses_only_by_bit_recovery():
    """fw 0.4.19: a pulse counts when the engine's own bit recovery decodes it as exactly one recessive bit (the falling edge and the rising edge
    one bit after it, both on the bit grid), whatever width it measures; 2- and 3-bit recessive runs are ignored (not an error). UI = 100
    samples (2 Mbit/s at 5 ns). 0.4.17 took every pulse of 0.5 .. 1.5 UI, which on a long line also took a two-bit pulse (docs 24)."""
    eng = engine_for()
    feed(eng, pulse_record([100, 200, 300, 100, 100, 200, 100, 100]))
    assert eng.rw_n == 5 and eng.rw_nr == 0           # the five 1-bit pulses; the 2- and 3-bit ones are not counted
    assert abs(eng.rw_min / 1000 - 491.0) < 2 and abs(eng.rw_max / 1000 - 491.0) < 2
    # a pulse that is one bit between grid edges but measures far from a bit is a one-bit pulse for the bit recovery: it counts with its width
    eng = engine_for()
    feed(eng, pulse_record([100, 100, 100, 100, 100, 100, 100, 100], gap=200.0))
    assert eng.rw_n == 8
    eng.clear_counts()
    assert (eng.rw_n, eng.rw_nr, eng.rw_sum, eng.rw_max, eng.rw_min) == (0, 0, 0, 0, 0xFFFFFFFF)


def test_single_bit_not_reached_is_counted():
    """A one-bit recessive pulse whose differential never falls below 0.5 V (it only dips to 0.6 V) gets no width: it is counted as not reached,
    the width statistics stay those of the pulses that did reach recessive."""
    eng = engine_for()
    k, t = [(0.0, 2000.0)], 300.0
    for i in range(8):
        low = 600.0 if i in (2, 5) else 0.0
        k += [(t, 2000.0), (t + 6, low), (t + 100, low), (t + 106, 2000.0)]
        t += 200.0
    feed(eng, pwl(k, int(t + 300)))
    assert eng.rw_nr == 2 and eng.rw_n == 6
    q = eng.quality()
    assert q.rw_nr == 2 and q.recessive_width_describe()["not_reached"] == 2


@pytest.mark.parametrize("bps,td,rise", [(2_000_000, 100, 6.0), (5_000_000, 40, 5.0)])
def test_ideal_trapezoids_have_the_analytic_width(bps, td, rise):
    """Ideal trapezoids of a known width: width = bit - 0.3 x rise (the 0.5 V fall and the 0.9 V rise of a linear edge); within 2 ns."""
    eng = engine_for(bps)
    feed(eng, pulse_record([td] * 12, rise, gap=3.0 * td))
    want = (td - 0.3 * rise) * 5000
    assert eng.rw_n == 12 and abs(eng.rw_min - want) < 2000 and abs(eng.rw_max - want) < 2000
    q = eng.quality()
    assert q.rw_table == (E.RW_T_13 if bps == 2_000_000 else E.RW_T_14) and q.rw_cmp == E.RW_C_MEAN | E.RW_C_RANGE


def test_pulse_not_armed_the_guard_and_open_pulses():
    """A fall that did not come from the dominant level (a 0.7 V shelf) is not a pulse; the guard samples are not looked at; a pulse the record
    ends in is not counted."""
    shelf = pwl([(0, 700), (300, 700), (306, 0), (400, 0), (406, 2000), (500, 2000), (506, 0), (600, 0), (606, 2000), (900, 2000)], 1000)
    eng = engine_for()
    feed(eng, shelf)
    assert eng.rw_n == 1 and abs(eng.rw_max / 1000 - 491) < 2
    # the first pulse's fall sits at sample 1 -> 2: inside the guard (fw 0.4.19: a lone pulse is no one-bit run for the bit recovery, so seven more
    # follow on the grid; without the guard the first counts as well)
    k, t = [(0.0, 2000.0), (1.0, 2000.0), (2.0, 0.0), (102.0, 0.0), (108.0, 2000.0)], 300.0
    for _ in range(7):
        k += [(t, 2000.0), (t + 6, 0.0), (t + 100, 0.0), (t + 106, 2000.0)]
        t += 300.0
    early = pwl(k, int(t + 100))
    for guard, n in ((E.REC_GUARD, 7), (0, 8)):
        eng = engine_for(guard=guard)
        feed(eng, early)
        assert eng.rw_n == n
    lone = pwl([(0, 2000), (1, 2000), (2, 0), (102, 0), (108, 2000), (400, 2000)], 500)
    eng = engine_for(guard=0)
    feed(eng, lone)
    assert eng.rw_n == 0                              # a lone pulse is not a one-bit run
    eng = engine_for()
    feed(eng, pwl([(0, 2000), (300, 2000), (306, 0), (700, 0)], 700))
    assert eng.rw_n == 0


def test_tiers_by_the_shown_rate_and_the_comparison():
    """Table 13 within 2 % of 2 Mbit/s, Table 14 within 2 % of 5 Mbit/s, none elsewhere; in_range = min >= lo and max <= hi, the mean apart."""
    for bps, table, lo, hi in ((500_000, 0, 0, 0), (1_000_000, 0, 0, 0), (1_959_999, 0, 0, 0), (1_960_000, 1, 435, 530), (2_040_000, 1, 435, 530),
                               (2_040_001, 0, 0, 0), (4_899_999, 0, 0, 0), (4_900_000, 2, 155, 210), (5_100_000, 2, 155, 210),
                               (5_100_001, 0, 0, 0), (8_000_000, 0, 0, 0)):
        eng = engine_for(bps) if bps > 500_000 else engine_for(1_000_000)
        eng.cfg.data_bps = bps if bps > 500_000 else 500_000
        if bps <= 500_000:
            eng.cfg.nominal_bps = 125_000
        q = eng.quality()
        assert (q.rw_table, q.rw_lo_ns, q.rw_hi_ns) == (table, lo, hi), bps
    eng = engine_for()
    eng.rw_n, eng.rw_sum, eng.rw_min, eng.rw_max = 40, 40 * 480_000, 436_000, 529_000
    assert eng.quality().rw_cmp == 3
    eng.rw_min = 434_999
    assert eng.quality().rw_cmp == E.RW_C_MEAN                                      # one pulse below the range: the mean is inside, the range is not
    eng.rw_min, eng.rw_max = 435_000, 530_000
    assert eng.quality().rw_cmp == 3                                                # the limits are inside
    eng.rw_max = 530_001
    assert eng.quality().rw_cmp == E.RW_C_MEAN
    eng.rw_sum = 40 * 530_001
    assert eng.quality().rw_cmp == 0
    eng.rw_sum = 40 * 434_999
    assert eng.quality().rw_cmp == 0


def test_states_collecting_ok_and_na():
    eng = engine_for(5_000_000)
    eng.wfm_tested, eng.tie_n = 50, 50
    eng.rw_n, eng.rw_sum, eng.rw_min, eng.rw_max = 19, 19 * 187_000, 185_000, 189_000
    eng.quality_update()
    q = eng.quality()
    assert (q.gate, q.rw_state, q.rw_reason) == (E.QG_OK, E.RW_ST_COLLECT, E.RW_R_FEW)
    d = q.recessive_width_describe()
    assert d["state"] == "collecting" and "19 of 20" in d["reason"] and d["mean_ns"] is None and d["iso"]["in_range"] is None
    eng.rw_n, eng.rw_sum = 20, 20 * 187_000
    eng.quality_update()
    assert eng.quality().rw_state == E.RW_ST_OK
    for hold, cool, auto, want in ((5, 0, False, E.RW_ST_NA), (0, 2, False, E.RW_ST_COLLECT), (0, 0, True, E.RW_ST_COLLECT)):
        eng.q_hold[0], eng.watch_cool = hold, cool
        eng.cfg.auto_status = (E.AUTO_PRESET | E.AUTO_MEASURING) if auto else (E.AUTO_PRESET | E.AUTO_LEVELS)
        eng.quality_update()
        q = eng.quality()
        assert q.rw_state == want and q.rw_reason == E.RW_R_GATE and q.rw_n == 20
        assert q.recessive_width_describe()["reason"].startswith("validity gate")


def test_ack_edge_pulse_is_left_out():
    """A recessive pulse that touches an edge the ACK filter dropped is not counted: the same record with the filter off counts it."""
    caps, ps, lut = fixture("2m")
    cfg = bench_cfg(2_000_000)
    on = run_py(cfg, caps, ps, lut, lut)
    off = E.EyeEngine(dataclasses.replace(cfg))
    off.state, off.ack_filter = E.ST_RUNNING, 0
    for a, b in caps:
        off.add_capture(a, b, ps, lut, lut)
    assert on.ack_edges > 0 and off.ack_edges == 0
    assert 0 <= off.rw_n - on.rw_n <= on.ack_edges


# --- the wire ------------------------------------------------------------------------------------------------------------------------


def test_wire_layout_and_old_bodies():
    q = E.EyeQuality(rw_state=E.RW_ST_OK, rw_reason=E.RW_R_NONE, rw_table=E.RW_T_14, rw_cmp=3, rw_n=2575, rw_min_ps=184_826, rw_mean_ps=187_364,
                     rw_max_ps=189_098, rw_ui_ps=200_000, rw_lo_ns=155, rw_hi_ns=210)
    b = q.pack()
    assert len(b) == 664
    assert b[128:132] == bytes([1, 0, 2, 3]) and struct.unpack_from("<IIIII", b, 132) == (2575, 184_826, 187_364, 189_098, 200_000)
    assert struct.unpack_from("<HH", b, 152) == (155, 210) and b[156:160] == bytes(4)          # rw_nr (1.42), 0
    assert E.EyeQuality.unpack(b[:160]).rw_n == 2575 and struct.unpack_from('<I', E.EyeQuality(rw_nr=7).pack(), 156) == (7,)
    u = E.EyeQuality.unpack(b)
    assert (u.rw_state, u.rw_table, u.rw_cmp, u.rw_n, u.rw_min_ps, u.rw_mean_ps, u.rw_max_ps, u.rw_ui_ps, u.rw_lo_ns, u.rw_hi_ns) == \
        (1, 2, 3, 2575, 184_826, 187_364, 189_098, 200_000, 155, 210)
    # the 1.38 .. 1.40 body: 128 bytes, the same offsets for everything else; the host marks the recessive bit width unknown
    old = E.EyeQuality.unpack(b[:128])
    assert (old.gate, old.filter, old.hmargin_pm) == (u.gate, u.filter, u.hmargin_pm) and old.rw_state == 0 and old.rw_n == 0
    old.rw_known = 0
    d = old.recessive_width_describe()
    assert d["state"] == "n/a" and "1.41" in d["reason"] and d["iso"] is None and d["note"] == E.RW_NOTE
    assert b[:128] == E.EyeQuality(**{f.name: getattr(q, f.name) for f in dataclasses.fields(q)
                                      if not f.name.startswith("rw_")}).pack()[:128]


def test_quality_object_carries_the_caveat_and_stays_information_only():
    caps, ps, lut = fixture("2m")
    eng = run_py(bench_cfg(2_000_000), caps, ps, lut, lut)
    d = eng.quality().describe()
    r = d["recessive_width"]
    assert set(r) == {"state", "reason", "n", "not_reached", "min_ns", "mean_ns", "max_ns", "ui_ns", "iso", "note"}
    assert r["state"] == "ok" and r["reason"] is None and r["ui_ns"] == 500.0
    assert set(r["iso"]) == {"table", "lo_ns", "hi_ns", "mean_in_range", "in_range"}
    for word in ("RL 60 ohm", "C2 100 pF", "10 ns", "5 dominant + 1 recessive", "only a reference", "information only", "never graded"):
        assert word in r["note"]
    # nothing else of the quality changes with it: the grade and the metrics are the ones the criteria give
    assert d["grade"] == "GOOD" and d["deciding_metric"] in ("mask_margin", "eye_width", "eye_height", "tie")
    assert "recessive_width" not in d["metrics"] and E.QM_N == 4
    # at 8 Mbit/s no ISO limit: ui_ns is the nominal reference
    caps, ps, lut = fixture("8m")
    r8 = run_py(bench_cfg(8_000_000), caps, ps, lut, lut).quality().describe()["recessive_width"]
    assert r8["iso"] is None and r8["ui_ns"] == 125.0 and r8["state"] == "ok" and 100 < r8["mean_ns"] < 125


def test_numbers_before_the_recessive_width_do_not_move():
    """The 0.4.16 reference numbers of test_canfd_eye_mask_mode.py are asserted there unchanged (margin +68 %, 102 per mille, 283 mV, 73 %,
    Rec>Dom 1.5 m): this pins the same for the grade, margin and verdict of the fixture sets with the recessive bit width folded alongside."""
    from test_canfd_eye_mask_mode import bench_caps
    caps, ps, lut = bench_caps("2m_152cm")
    q = run_py(bench_cfg(2_000_000), caps, ps, lut, lut).quality()
    assert (q.margin_pct, q.hmargin_pm, q.vmargin_mv, q.rate01_pct, q.rw_state) == (68, 102, 283, 73, E.RW_ST_OK)


# --- the simulator and the tools ------------------------------------------------------------------------------------------------------


@pytest.mark.anyio
async def test_tool_result_has_recessive_width(sim_factory, tmp_path):
    srv = sim_factory(eye_signal={"data_bps": 2_000_000, "noise_mv": 12})
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(14):
            r = await c.call("scope_canfd_eye_result")
        rw = r["quality"]["recessive_width"]
        assert rw["state"] in ("ok", "collecting") and rw["note"].startswith("information only, never graded")
        assert rw["iso"] is None or rw["iso"]["table"] in ("Table 13", "Table 14")
        assert any("quality.recessive_width" in x and "information only" in x for x in r["caveats"])
        assert r["quality"]["grade"] in ("GOOD", "WARN", "BAD", "COLLECTING", "N/A")           # the grade is the criteria's, as before


@pytest.mark.anyio
async def test_tool_old_firmware_says_n_a(sim_factory, tmp_path):
    async with client_for(sim_factory(proto_minor=40, eye_signal={"data_bps": 2_000_000, "noise_mv": 12}), tmp_path) as c:
        await c.call("scope_canfd_eye_control", action="start")
        r = await c.call("scope_canfd_eye_result")
        rw = r["quality"]["recessive_width"]
        assert rw["state"] == "n/a" and "1.41" in rw["reason"] and rw["iso"] is None and rw["n"] is None


def test_simulator_body_lengths(sim_factory):
    from fnirsi1013d.scope import Scope
    for minor, length in ((41, 160), (40, 128), (39, 128), (38, 128)):
        s = Scope.connect(sim_factory(proto_minor=minor).url)
        try:
            q = s.eye_quality()
            assert q.rw_known == int(minor >= 41) and s.has_eye_recwidth == (minor >= 41)
            assert len(s._req(P.Cmd.EYE_GET_QUALITY)) == length
        finally:
            s.close()


def test_simulator_measures_it(scope_of):
    srv, scope = scope_of(eye_signal={"data_bps": 2_000_000, "noise_mv": 12})
    start_and_poll(scope)
    for _ in range(10):
        scope.eye_result()
    q = scope.eye_quality()
    assert q.rw_known and q.rw_n > 0 and q.rw_ui_ps == 500_000 and q.rw_table == E.RW_T_13
    assert 0.5 * q.rw_ui_ps <= q.rw_min_ps <= q.rw_mean_ps <= q.rw_max_ps < 1.5 * q.rw_ui_ps
