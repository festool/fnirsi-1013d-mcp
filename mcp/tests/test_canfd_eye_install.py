"""CAN FD eye: the field install check (fw 0.4.19, protocol 1.42, row 85): the no-signal gate (N/A, not BAD), the CAN_H / CAN_L levels and the
common mode, the intermittent-failure event log with the worst capture's raw record, the install-check hints, and the recessive bit width by
bit recovery. Information only: none of it changes the grade, the margin, the mask or the verdict.

The Python mirror (canfd_eye.py) against the firmware engine (eye_core.c via eye_cli, bit for bit, worst record included) on real bench captures
(fixtures eye_install_*.npz and eye_recw_caps.npz: a dozen captures per case of the 120 recorded), the wire body (664 bytes, 160 from older
firmware), the quality object, the simulator and the MCP tools. docs/plans/canfd-eye-render.md chapter 24 holds the rules and the offline table."""

from __future__ import annotations

import dataclasses
import struct
from pathlib import Path

import numpy as np
import pytest
from test_canfd_eye_mask_mode import bench_cfg
from test_canfd_eye_quality import _auto, _same, eye_cli, eye_shot, run_py  # noqa: F401  (eye_cli / eye_shot are fixtures)
from test_canfd_eye_recwidth import fixture
from test_canfd_eye_sim import setup_bus
from test_server import client_for

from fnirsi1013d import canfd_eye as E
from fnirsi1013d import protocol as P
from fnirsi1013d.scope import Scope, ScopeError

FIX = Path(__file__).parent / "fixtures"
RATES = {"2m": 2_000_000, "5m": 5_000_000, "8m": 8_000_000}


def caps_of(z, key):
    return list(zip(z[key + "_ch1"], z[key + "_ch2"]))


@pytest.fixture(scope="module")
def long630():
    z = np.load(FIX / "eye_install_long630.npz")
    return {r: caps_of(z, "l63_" + r) for r in RATES}, int(z["sample_ps"]), z["lut"]


@pytest.fixture(scope="module")
def oneterm():
    z = np.load(FIX / "eye_install_oneterm.npz")
    return caps_of(z, "term1_2m"), int(z["sample_ps"]), z["lut"]


@pytest.fixture(scope="module")
def nosig():
    z = np.load(FIX / "eye_install_nosignal.npz")
    return caps_of(z, "dead_8m"), caps_of(z, "lock_5m"), int(z["sample_ps"]), z["lut"]


def hint_codes(q: E.EyeQuality) -> list[str]:
    return [E.HINT_NAMES[c] for c in q.hints]


# --- C = Python on the real captures -------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("rate", list(RATES))
def test_152cm_c_equals_python_and_is_clean(eye_cli, rate):
    """The healthy 152 cm line: the whole 664-byte body equals the firmware's; nothing fires, no event, no worst capture."""
    caps, ps, lut = fixture(rate)
    eng, body = _same(eye_cli, bench_cfg(RATES[rate]), caps, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert len(body) == E.QUALITY_LEN == 664 and q.gate == E.QG_OK and q.ln_state == E.LN_ST_OK and q.ln_valid == 3
    assert q.hints == [] and q.ev_total == 0 and q.wr_valid == 0 and q.ln_out == 0 and q.ln_swap == 0
    h, lo = q.ln[1][0], q.ln[1][5]                                           # dominant H / L (mean, mV)
    assert 3900 < h < 4020 and 1560 < lo < 1670 and 2300 < h - lo < 2400
    assert 2700 < q.ln[0][0] < 2850 and 2650 < q.ln[0][5] < 2780            # recessive H / L
    assert q.ln[0][14] - q.ln[0][13] <= 140 and q.ln[1][14] - q.ln[1][13] <= 140   # common mode p5 .. p95 (healthy 40 .. 100 mV)
    assert 2700 < q.ln[1][10] < 2850


@pytest.mark.parametrize("rate", list(RATES))
def test_6m3_c_equals_python(eye_cli, long630, rate):
    caps, ps, lut = long630
    eng, body = _same(eye_cli, bench_cfg(RATES[rate]), caps[rate], ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert q.gate == E.QG_OK and q.ln_state == E.LN_ST_OK and q.ln_out == 0 and q.rw_n > 0 and q.rw_nr == 0
    assert not set(hint_codes(q)) - {"reflection_step"}                      # only the (real) reflection of the 6.3 m line may be pointed at
    if rate != "2m":
        assert "reflection_step" not in hint_codes(q)                        # above 2 Mb/s no step is detected: the edge itself is not a reflection (bench 0.4.19: false hint)
    assert q.ev_total == 0


def test_one_termination_hint_and_c_equals_python(eye_cli, oneterm):
    """One of the two terminations removed: the dominant differential rises from 2.34 to 2.98 V (CAN_H 4.28, CAN_L 1.30 V)."""
    caps, ps, lut = oneterm
    eng, body = _same(eye_cli, bench_cfg(2_000_000), caps, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    dd = q.ln[1][0] - q.ln[1][5]
    assert 2950 <= dd <= 3020 and hint_codes(q)[0] == "termination_high" and dd >= E.HINT_TERM_HI_MV
    assert q.ln_out == 0                                                     # both lines are still inside the ISO dominant ranges
    d = q.describe()
    h = d["install_hints"][0]
    assert h["code"] == "termination_high" and h["text"].startswith("[meas] Dominant 2.98 V") and "[meas]" in h["basis"] and "2700" in h["basis"]
    assert d["grade"] in ("WARN", "BAD", "GOOD")                             # the grade is whatever the criteria give: the hint does not move it
    plain = dataclasses.replace(q, hints=[], ln_known=0)
    assert plain.grade == q.grade and plain.margin_pct == q.margin_pct


# --- no signal: N/A, not BAD ----------------------------------------------------------------------------------------------------------


def test_no_signal_gate_after_healthy_captures(eye_cli, nosig):
    """A healthy bus that goes dead: 32 captures in a row without a signal close the gate (N/A, never BAD), the closing is an event; the first
    capture with a signal opens it again. The dead records are the real ones of a bus that was off (8 Mbit/s, noise of 7 codes)."""
    dead, _, ps, lut = nosig
    quiet = [c for i, c in enumerate(dead) if i != 9]                         # index 9 holds a frame
    good, gps, glut = fixture("8m")
    cfg = bench_cfg(8_000_000)
    seq = good + (quiet * 4)[:31]
    eng = run_py(cfg, seq, ps, lut, lut) if gps == ps else None
    assert eng is not None and eng.ns_run == 31 and eng.quality().gate == E.QG_OK
    seq = good + (quiet * 4)[:32]
    eng, body = _same(eye_cli, cfg, seq, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert eng.ns_run == 32 and q.gate == E.QG_NOSIG and q.grade == E.Q_NONE and q.decider == 0xFF
    assert hint_codes(q)[0] == "no_signal" and q.ev_total == 1 and q.events[0].kind == E.EV_NOSIG
    assert q.events[0].capture == len(seq) and q.events[0].t_ms == 50 * (len(seq) - 1)
    d = q.describe()
    assert d["label"] == "N/A - no signal" and d["grade"] == "N/A" and d["deciding_metric"] is None
    assert E.quality_gate_text(q) == "N/A - no signal"
    # the first capture with a signal opens it again, with no event of its own
    eng2, body2 = _same(eye_cli, cfg, seq + [good[0]], ps, lut, lut)
    q2 = E.EyeQuality.unpack(body2)
    assert q2.gate != E.QG_NOSIG and q2.ev_total == 1 and "no_signal" not in hint_codes(q2)


def test_dead_bus_from_the_start_is_na_without_an_event(eye_cli, nosig):
    dead, _, ps, lut = nosig
    quiet = [c for i, c in enumerate(dead) if i != 9]
    seq = (quiet * 4)[:40]
    eng, body = _same(eye_cli, bench_cfg(8_000_000), seq, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert q.gate == E.QG_NOSIG and hint_codes(q) == ["no_signal"] and q.ev_total == 0 and q.grade == E.Q_NONE
    assert q.rw_n == 0 and q.rw_nr == 0 and q.wfm_tested == 0                # nothing is folded into any counter
    assert q.ln_valid == E.LN_V_REC and q.ln[0][0] > 2000                  # the idle bus's recessive level (about 2.5 V) is all there is to measure; no dominant state
    assert q.wfm_tested == 0 and q.wfm_failed == 0


def test_not_before_32_and_a_frame_in_between_resets_the_count(eye_cli, nosig):
    dead, _, ps, lut = nosig
    quiet = [c for i, c in enumerate(dead) if i != 9]
    frame = dead[9]
    cfg = bench_cfg(8_000_000)
    eng = run_py(cfg, (quiet * 4)[:31], ps, lut, lut)
    assert eng.ns_run == 31 and eng.quality().gate != E.QG_NOSIG
    eng, _ = _same(eye_cli, cfg, (quiet * 4)[:31] + [frame] + (quiet * 4)[:31], ps, lut, lut)
    assert eng.ns_run == 31 and eng.quality().gate != E.QG_NOSIG               # the frame in between started the count again
    assert E.NS_CLOSE == 32 and E.NS_SWING_DIFF_MV == 900 and E.NS_SWING_SE_MV == 400


def test_rate_lock_is_a_rate_mismatch_not_no_signal(eye_cli, nosig):
    """The unverified-termination 5 Mbit/s set: a signal that the shown rate does not fit. N/A for the rate, not for the signal."""
    _, lock, ps, lut = nosig
    eng, body = _same(eye_cli, bench_cfg(5_000_000), lock * 3, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert q.gate == E.QG_RATE and q.grade == E.Q_NONE and eng.ns_run == 0
    assert hint_codes(q)[0] == "rate_mismatch" and q.rw_n == 0 and q.ev_total == 0
    assert E.quality_gate_text(q) == "N/A - rate mismatch"


# --- the event log and the worst capture ---------------------------------------------------------------------------------------------


def test_level_step_is_logged_newest_first_with_its_time(eye_cli, oneterm):
    """The healthy 2 Mbit/s line, then the one-termination captures: the dominant differential steps by 640 mV, an event at the first capture."""
    caps, ps, lut = oneterm
    good, _, glut = fixture("2m")
    seq = good + caps[:4]
    eng, body = _same(eye_cli, bench_cfg(2_000_000), seq, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert q.ev_total >= 1 and len(q.events) == min(q.ev_total, 16)
    first = q.events[-1]
    assert first.kind & E.EV_LEVEL and first.capture == len(good) + 1 and first.t_ms == 50 * len(good)
    assert first.valid & E.EV_V_DOM and 2900 < first.dom_mv < 3050
    assert q.ev_first_ms == first.t_ms and q.ev_last_ms == q.events[0].t_ms and q.events[0].t_ms >= first.t_ms
    ts = [e.t_ms for e in q.events]
    assert ts == sorted(ts, reverse=True)                                    # newest first
    assert "events" in hint_codes(q)
    ev = q.describe()["events"]
    assert ev["total"] == q.ev_total and ev["first_t_s"] == q.ev_first_ms / 1000 and "level_step" in ev["events"][-1]["kinds"]


def test_ring_keeps_16_and_the_total_counts_on():
    """40 level steps: 16 kept, newest first, the total and the first time are those of all of them."""
    caps, ps, lut = fixture("2m")
    one = np.load(FIX / "eye_install_oneterm.npz")
    t1 = caps_of(one, "term1_2m")
    seq = caps[:8]
    for i in range(40):
        seq += [t1[i % len(t1)] if i % 2 == 0 else caps[i % len(caps)]]
    eng = run_py(bench_cfg(2_000_000), seq, ps, lut, lut)
    q = eng.quality()
    assert q.ev_total > 16 and len(q.events) == 16
    assert q.ev_first_ms < q.events[-1].t_ms and q.ev_last_ms == q.events[0].t_ms


def test_hits_make_an_event_and_keep_the_worst_record(eye_cli):
    """Glitches on a synthetic bus (the 'glitches_fail' case of the quality tests): every capture with mask hits is an event (hits, worst margin,
    swing, common mode), the raw record of the capture with the most hits is kept and equals the firmware's byte for byte (_same)."""
    from test_canfd_eye import make_caps
    from test_canfd_eye_quality import CASES
    sig_kw, cfg_kw, ps, start = CASES["glitches_fail"]
    caps, l1, l2 = make_caps(E.CanFdSignal(**sig_kw), 12, seed=21, ps=ps, start=start)
    cfg = dataclasses.replace(E.EyeConfig.defaults(), **cfg_kw)
    eng, body = _same(eye_cli, cfg, caps, ps, l1, l2)
    q = E.EyeQuality.unpack(body)
    assert q.gate in (E.QG_OK, E.QG_FEW) and q.ev_total >= 1 and q.events[0].kind & E.EV_HITS and q.events[0].hits >= 1
    assert q.wr_valid == 1 and q.wr_hits == max(e.hits for e in q.events) and q.wr_ps == ps and q.wr_samples == len(caps[0][0])
    assert len(eng.wr["ch1"]) == q.wr_samples == len(eng.wr["ch2"]) and eng.wr["hits"] == q.wr_hits
    assert q.events[0].valid & E.EV_V_MARGIN and min(e.margin_pct for e in q.events) <= 0       # a capture with hits has no margin left
    assert "events" in hint_codes(q)
    # the log is cleared with the counters; the raw record is gone from the wire with it
    eng.clear_counts()
    q2 = eng.quality()
    assert q2.ev_total == 0 and q2.events == [] and q2.wr_valid == 0 and eng.wr is None


# --- the wire and the quality object ----------------------------------------------------------------------------------------------------


def test_wire_layout_664():
    ev = [E.EyeEvent(95100, 118, 4, -3, 2985, 40, 2770, E.EV_HITS, 15), E.EyeEvent(12300, 24, 2, 4, 2980, 45, 2775, E.EV_LEVEL, 7)]
    ln0 = list(range(2000, 2015))
    ln1 = list(range(3000, 3015))
    q = E.EyeQuality(rw_nr=9, ln_state=E.LN_ST_OK, ln_reason=0, ln_valid=3, ln_out=5, ln_n=[111, 222], ln_swap=33, ln=[ln0, ln1],
                     hints=[E.HINT_NOSIG, E.HINT_LEVEL, E.HINT_CM], ev_total=77, ev_first_ms=12300, ev_last_ms=95100, ev_now_ms=99999,
                     wr_valid=1, wr_samples=16382, wr_hits=4, wr_capture=118, wr_ps=5000, wr_t_ms=95100, events=ev)
    b = q.pack()
    assert len(b) == 664
    assert struct.unpack_from("<I", b, 156) == (9,)
    assert b[160:164] == bytes([E.LN_ST_OK, 0, 3, 5]) and struct.unpack_from("<III", b, 164) == (111, 222, 33)
    assert struct.unpack_from("<15h", b, 176) == tuple(ln0) and struct.unpack_from("<15h", b, 206) == tuple(ln1)   # recessive, then dominant
    assert b[236:244] == bytes([3, E.HINT_NOSIG, E.HINT_LEVEL, E.HINT_CM, 0, 0, 0, 0])
    assert struct.unpack_from("<4I", b, 244) == (77, 12300, 95100, 99999) and b[260] == 2 and b[261] == 1
    assert struct.unpack_from("<4I", b, 264) == (4, 118, 5000, 95100) and struct.unpack_from("<H", b, 262) == (16382,)
    assert struct.unpack_from("<IIIhhhhBBH", b, 280) == (95100, 118, 4, -3, 2985, 40, 2770, E.EV_HITS, 15, 0)
    assert struct.unpack_from("<IIIhhhhBBH", b, 304)[:3] == (12300, 24, 2) and not any(b[328:])
    u = E.EyeQuality.unpack(b)
    assert (u.rw_nr, u.ln_swap, u.ln_out, u.hints, u.ev_total, u.wr_hits, u.events) == (9, 33, 5, q.hints, 77, 4, ev)
    assert u.ln == [ln0, ln1] and u.ln_n == [111, 222]


def test_older_firmware_bodies_say_n_a_and_name_the_firmware():
    q = E.EyeQuality()
    old = E.EyeQuality.unpack(q.pack()[:E.QUALITY_LEN_141])              # a 1.41 body: the first 160 bytes
    old.ln_known = 0                                                      # (the client sets it from the protocol minor, scope.py)
    assert old.ln_known == 0 and old.hints == [] and old.events == []
    d = old.describe()
    for key in ("lines", "events", "install_check"):
        assert d[key]["state"] == "n/a" and "0.4.19" in d[key]["reason"], key
    assert d["install_hints"] == []
    assert d["recessive_width"]["not_reached"] is None
    o128 = E.EyeQuality.unpack(q.pack()[:E.QUALITY_LEN_OLD])
    o128.ln_known = o128.rw_known = 0
    assert o128.describe()["lines"]["state"] == "n/a"


def test_single_ended_lines_are_n_a(eye_cli):
    caps, ps, lut = fixture("2m")
    c1 = _auto(E.EyeConfig.defaults(E.PROBE_CH1))
    c1.nominal_bps, c1.data_bps, c1.phase = 500_000, 2_000_000, E.PHASE_DATA
    eng, body = _same(eye_cli, c1, caps, ps, lut, lut)
    q = E.EyeQuality.unpack(body)
    assert q.ln_state == E.LN_ST_NA and q.ln_reason == E.LN_R_SINGLE and not {E.HINT_SWAP, E.HINT_LEVEL, E.HINT_TERM_HI, E.HINT_LOAD_LO, E.HINT_CM} & set(q.hints)
    d = q.lines_describe()
    assert d["state"] == "n/a" and "single-ended" in d["reason"] and d["dominant"] is None and d["recessive"] is None


def test_information_only_the_grade_does_not_move(eye_cli, oneterm):
    """Everything of the install check is on top of the 0.4.18 numbers: the same engine with the install-check state wiped gives the same grade,
    decider, margin, metrics, counters and the 160-byte body prefix up to the new bytes."""
    caps, ps, lut = oneterm
    eng = run_py(bench_cfg(2_000_000), caps, ps, lut, lut)
    q = eng.quality()
    body = q.pack()
    wiped = dataclasses.replace(q, hints=[], events=[], ev_total=0, wr_valid=0, ln_state=0, ln_valid=0, ln_out=0, ln_swap=0)
    assert wiped.pack()[:156] == body[:156]                                  # every byte of the 0.4.18 body up to rw_nr is untouched


def test_mask_and_verdict_numbers_equal_the_prior_values():
    """The 152 cm sets give the 0.4.18 numbers of test_canfd_eye_mask_mode.py (asserted there unchanged); here the recessive widths of the report."""
    want = {"2m": (122, 487312, 488609, 490397), "5m": (230, 185841, 187480, 188967), "8m": (386, 109911, 111103, 113247)}
    for r, w in want.items():
        caps, ps, lut = fixture(r)
        q = run_py(bench_cfg(RATES[r]), caps, ps, lut, lut).quality()
        assert (q.rw_n, q.rw_min_ps, q.rw_mean_ps, q.rw_max_ps) == w and q.rw_nr == 0


def test_6m3_8m_recessive_width_is_single_bit(long630):
    """0.4.17 counted two-bit pulses of the 6.3 m line at 8 Mbit/s (183 ns of a 125 ns bit); bit recovery counts the single bits (56 ns)."""
    caps, ps, lut = long630
    q = run_py(bench_cfg(8_000_000), caps["8m"], ps, lut, lut).quality()
    assert q.rw_nr == 0 and 50_000 <= q.rw_min_ps and q.rw_max_ps <= 60_000 and 54_000 <= q.rw_mean_ps <= 58_000


# --- simulator, client and tools ---------------------------------------------------------------------------------------------------------


def test_sim_install_check_and_worst_capture(scope):
    setup_bus(scope)
    scope.eye_ctrl(E.A_START)
    for _ in range(4):
        scope.eye_result()
    scope.eye_ctrl(E.A_PAUSE)
    q = scope.eye_quality()
    assert q.ln_known == 1 and len(q.pack()) == 664
    d = q.describe()
    assert d["lines"]["state"] in ("ok", "collecting", "n/a") and "install_hints" in d and "events" in d
    w = scope.eye_worst_capture(0, 0)
    assert w["samples"] == (q.wr_samples if q.wr_valid else 0)
    assert scope.eye_set_quality(overlay=2).overlay == 2 and scope.eye_quality().overlay == 2
    assert scope.eye_set_quality(overlay=False).overlay == 0
    with pytest.raises(Exception):
        scope.eye_set_quality(overlay=3)
    scope.eye_ctrl(E.A_RESET)
    q = scope.eye_quality()
    assert q.ev_total == 0 and q.wr_valid == 0 and scope.eye_worst_capture(0, 0)["samples"] == 0


def test_sim_older_firmware_has_no_install_check(sim_factory):
    s = Scope.connect(sim_factory(proto_minor=41).url)
    try:
        assert not s.has_eye_install_check
        q = s.eye_quality()
        assert q.ln_known == 0 and q.describe()["lines"]["state"] == "n/a"
        with pytest.raises(ScopeError, match="1.42"):
            s.eye_worst_capture(0, 0)
        with pytest.raises(ScopeError, match="1.42"):
            s.eye_set_quality(overlay=2)
    finally:
        s.close()


@pytest.mark.anyio
async def test_tools_install_check_fields_and_worst_capture(sim_factory, tmp_path):
    srv = sim_factory()
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_set_timebase", sample_rate="50MS/s")
        await c.call("scope_set_trigger", total_samples=16000)
        await c.call("scope_canfd_eye_config", auto_setup=False)
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(3):
            r = await c.call("scope_canfd_eye_result")
        q = r["quality"]
        for key in ("lines", "events", "install_check", "install_hints"):
            assert key in q, key
        assert "information only" in q["events"]["note"] or "information" in q["lines"]["note"]
        w = await c.call("scope_canfd_eye_worst_capture")
        assert w["ok"] is True and "kept" in w
        r = await c.call("scope_canfd_eye_config", quality_overlay=2)
        assert r["quality"]["overlay"] is True and r["quality"]["overlay_page"] == 2
        r = await c.call("scope_canfd_eye_config", quality_overlay=False)
        assert r["quality"]["overlay"] is False and r["quality"]["overlay_page"] == 0
        assert await c.fails("scope_canfd_eye_config", quality_overlay=3)


@pytest.mark.anyio
async def test_worst_capture_tool_with_glitches(sim_factory, tmp_path):
    """A simulated bus with a glitch in every frame: the log keeps the worst capture, the tool returns its summary, the saved file and a window."""
    srv = sim_factory(eye_signal={"glitch_prob": 1.0, "glitch_mv": 1500.0, "noise_mv": 8})
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_set_timebase", sample_rate="200MS/s")
        await c.call("scope_set_trigger", total_samples=16000)
        await c.call("scope_canfd_eye_config", auto_setup=False, nominal_bps=500_000, data_bps=2_000_000, phase="data")
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(4):
            r = await c.call("scope_canfd_eye_result")
        ev = r["quality"]["events"]
        assert ev["total"] >= 1 and ev["events"][0]["hits"] >= 1
        assert ev["worst_capture"]["kept"] is True and ev["worst_capture"]["read_with"] == "scope_canfd_eye_worst_capture"
        w = await c.call("scope_canfd_eye_worst_capture", first=100, count=8)
        assert w["kept"] is True and w["samples"] == 16000 and w["hits"] == ev["worst_capture"]["hits"] and w["window"]["count"] == 8
        assert w["window"]["first"] == 100 and len(w["window"]["ch1_volts"]) == 8 and w["ch1_volts"]["max"] > w["ch1_volts"]["min"]
        z = np.load(w["file"])
        assert z["CH1_codes"].shape == (16000,) and z["CH2_volts"].shape == (16000,)
        await c.call("scope_canfd_eye_control", action="pause")
        await c.call("scope_canfd_eye_control", action="reset")
        w = await c.call("scope_canfd_eye_worst_capture")                      # (a reset while paused: nothing folds before the read)
        assert w["kept"] is False and "no capture with mask hits" in w["note"]


@pytest.mark.anyio
async def test_worst_capture_tool_needs_1_42(sim_factory, tmp_path):
    async with client_for(sim_factory(proto_minor=41), tmp_path) as c:
        assert "1.42" in await c.fails("scope_canfd_eye_worst_capture")
