"""CAN FD eye signal quality (fw 0.4.13, protocol 1.38, row 81): the Python reference against the firmware engine (eye_core.c
via eye_cli "quality"), the badge texts, the wire bodies, the simulator, the host client, the MCP tools and the screen
(eye_view.c rendered on the host by host_tests/eye_shot.c)."""

from __future__ import annotations

import dataclasses
import shutil
import struct
import subprocess
from pathlib import Path

import numpy as np
import pytest
from test_canfd_eye import CASES, make_caps
from test_canfd_eye_sim import setup_bus
from test_server import client_for

from fnirsi1013d import canfd_eye as E
from fnirsi1013d import protocol as P
from fnirsi1013d.scope import DeviceError, ScopeError

ROOT = Path(__file__).resolve().parents[2]
SCOPE = ROOT / "firmware" / "scope"
REAL_2M = Path(__file__).parent / "fixtures" / "eye_2M_oneterm_3caps.npz"
GLOW = Path("/Users/tommy/Documents/Projects/ai_agents/fnirsi-test/glowdata")


def _cc() -> str:
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc or not (SCOPE / "eye_core.c").exists():
        pytest.skip("no C compiler or no firmware source")
    return cc


@pytest.fixture(scope="module")
def eye_cli(tmp_path_factory) -> Path:
    out = tmp_path_factory.mktemp("eyeq") / "eye_cli"
    subprocess.run([_cc(), "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{SCOPE}", "-o", str(out),
                    str(SCOPE / "host_tests" / "eye_cli.c"), str(SCOPE / "eye_core.c")], check=True)
    return out


@pytest.fixture(scope="module")
def eye_shot(tmp_path_factory) -> Path:
    out = tmp_path_factory.mktemp("eyeshot") / "eye_shot"
    srcs = ["display_lib.c", "ui_skin.c", "sin_cos_math.c", "ui_eye.c", "eye_core.c", "ui_fmt.c", "spec_fmt.c", "font_2.c",
            "font_3.c", "font_5.c"]
    r = subprocess.run([_cc(), "-std=c99", "-O2", "-w", f"-I{SCOPE}", f"-I{SCOPE / 'host_tests'}", "-o", str(out),
                        str(SCOPE / "host_tests" / "eye_shot.c"), *[str(SCOPE / s) for s in srcs], "-lm"],
                       capture_output=True, text=True)
    if r.returncode:
        pytest.skip("eye_shot does not build here: " + r.stderr[-300:])
    return out


def _blob(cfg: E.EyeConfig, caps, ps: int, l1, l2) -> bytes:
    n = len(caps[0][0])
    blob = bytearray(b"EYE1" + struct.pack("<III", n, ps, len(caps)))
    blob += cfg.pack()
    blob += np.asarray(l1, "<i2").tobytes() + np.asarray(l2, "<i2").tobytes()
    for a, b in caps:
        blob += np.asarray(a, np.uint8).tobytes() + np.asarray(b, np.uint8).tobytes()
    return bytes(blob)


def run_cli_quality(cli: Path, cfg, caps, ps, l1, l2):
    """eye_cli quality: the 664-byte body, the histograms, the edge counts, the levels, the last grades, the final CFG."""
    out = subprocess.run([str(cli), "quality"], input=_blob(cfg, caps, ps, l1, l2), capture_output=True, check=True).stdout
    h = 2 * E.REFL_W * E.REFL_BINS
    body = out[:E.QUALITY_LEN]
    hist = np.frombuffer(out, np.uint8, h, E.QUALITY_LEN).reshape(2, E.REFL_W, E.REFL_BINS)
    off = E.QUALITY_LEN + h
    n0, n1, lo, hi = struct.unpack_from("<IIhh", out, off)
    ok = out[off + 12]
    prev = list(out[off + 13:off + 13 + E.QM_N])
    tail = out[off + 13 + E.QM_N:off + 13 + E.QM_N + 64]
    wn = struct.unpack_from("<H", out, off + 13 + E.QM_N + 64)[0]
    base = off + 13 + E.QM_N + 66
    worst = (out[base:base + wn], out[base + wn:base + 2 * wn]) if wn else None
    run_cli_quality.worst = worst   # fw 0.4.19: the worst capture's raw record (codes of CH1, CH2) or None
    return body, hist, (n0, n1), (lo, hi, ok), prev, tail


def run_py(cfg, caps, ps, l1, l2) -> E.EyeEngine:
    eng = E.EyeEngine(dataclasses.replace(cfg))
    eng.state = E.ST_RUNNING
    for i, (a, b) in enumerate(caps):
        eng.now_ms = 1000 + 50 * i   # fw 0.4.19: the event log's clock (eye_cli does the same)
        eng.add_capture(a, b, ps, l1, l2)
    return eng


def _auto(cfg: E.EyeConfig) -> E.EyeConfig:
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    return cfg


def _same(cli, cfg, caps, ps, l1, l2) -> tuple[E.EyeEngine, bytes]:
    body, hist, nn, lv, prev, tail = run_cli_quality(cli, cfg, caps, ps, l1, l2)
    eng = run_py(cfg, caps, ps, l1, l2)
    assert eng.quality().pack() == body
    assert np.array_equal(eng.refl_h, hist)
    assert tuple(eng.refl_n) == nn
    assert (eng.lvl_lo, eng.lvl_hi, eng.lvl_ok) == lv
    assert eng.q_prev == prev
    assert eng.cfg.pack() == tail
    w = run_cli_quality.worst
    assert (w is None) == (eng.wr is None)
    if w is not None:
        assert w[0] == eng.wr["ch1"].tobytes() and w[1] == eng.wr["ch2"].tobytes()
    return eng, body


# --- C = Python ---------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("name", ["nominal_clean", "data_ringing_jitter", "data_5M_any_edge", "glitches_fail",
                                  "fixed_rising_rect_limits", "classic_1M"])
def test_quality_matches_c_synthetic(eye_cli, name):
    """Grade, metrics, criteria, levels, the first-hit scale and the edge histograms are bit-exact on synthetic traffic,
    with Auto setup measuring the levels (so the height and the edge shape exist) and without it."""
    sig_kw, cfg_kw, ps, start = CASES[name]
    caps, l1, l2 = make_caps(E.CanFdSignal(**sig_kw), 12, seed=21, ps=ps, start=start)
    for auto in (False, True):
        cfg = dataclasses.replace(E.EyeConfig.defaults(), **cfg_kw)
        if auto:
            _auto(cfg)
        eng, _ = _same(eye_cli, cfg, caps, ps, l1, l2)
        q = eng.quality()
        assert q.valid & E.QV_WIDTH
        assert bool(q.valid & E.QV_LEVELS) == auto
        if name == "glitches_fail":
            assert q.margin_pct < 0 and q.grade == E.Q_BAD and q.decider == E.QM_MARGIN


def test_quality_matches_c_single_ended(eye_cli):
    caps, l1, l2 = make_caps(E.CanFdSignal(noise_mv=12), 10, seed=5, ps=20000)
    for probe in (E.PROBE_CH1, E.PROBE_CH2):
        cfg = _auto(E.EyeConfig.defaults(probe))
        eng, _ = _same(eye_cli, cfg, caps, 20000, l1, l2)
        assert eng.quality().dom_low == int(probe == E.PROBE_CH2)


def test_quality_matches_c_hand_criteria_are_not_on_the_wire_of_the_engine(eye_cli):
    """The criteria by hand are outside the CFG body: the C engine in eye_cli never has them, so a Python engine without
    them agrees; with them the grades change but the metrics stay."""
    caps, l1, l2 = make_caps(E.CanFdSignal(noise_mv=10), 12, seed=3, ps=20000)
    cfg = _auto(E.EyeConfig.defaults())
    eng, _ = _same(eye_cli, cfg, caps, 20000, l1, l2)
    q0 = eng.quality()
    eng2 = run_py(cfg, caps, 20000, l1, l2)
    eng2.qcrit_set(E.QM_WIDTH, 999, 998)
    eng2.quality_update()
    q1 = eng2.quality()
    assert (q1.width_pm, q1.margin_pct, q1.tie_pp_pm) == (q0.width_pm, q0.margin_pct, q0.tie_pp_pm)
    assert q1.hand == 1 << E.QM_WIDTH and q1.good[E.QM_WIDTH] == 999 and q1.mgrade[E.QM_WIDTH] == E.Q_BAD


def test_quality_matches_c_real_2m(eye_cli):
    """Three real captures of the bench bus (2 Mb/s, one termination off): C = Python, judged and provisional."""
    d = np.load(REAL_2M)
    caps = [(d["ch1"][i], d["ch2"][i]) for i in range(len(d["ch1"]))]
    cfg = _auto(E.EyeConfig.defaults())
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 2_000_000, E.PHASE_DATA
    eng, _ = _same(eye_cli, cfg, caps, int(d["sample_ps"]), d["lut1"], d["lut2"])
    q = eng.quality()
    # three waveforms: the values are there, the badge says COLLECTING (fw 0.4.14 gate), no grade
    assert q.gate == E.QG_FEW and q.grade == E.Q_NONE and q.valid & E.QV_LEVELS and q.dom_range == E.QD_INSIDE
    assert 2800 < q.dom_mv < 3100 and q.height_pm > 800
    # the same three captures four times over: past the gate, judged and provisional
    eng, _ = _same(eye_cli, cfg, caps * 4, int(d["sample_ps"]), d["lut1"], d["lut2"])
    q = eng.quality()
    assert q.gate == E.QG_OK and q.grade and q.provisional


@pytest.mark.skipif(not (GLOW / "8M_longwire_2026-12-20").is_dir(), reason="the bench captures are not on this machine")
def test_quality_matches_c_real_8m_bench(eye_cli):
    """The 8 Mb/s long-wire bench captures (not in the repository): C = Python, and the reference numbers of the design
    (section 18): GOOD with a first reflection step near 83 % / 60 ns."""
    fs = sorted((GLOW / "8M_longwire_2026-12-20").glob("cap_*.npz"))[:60]
    caps = []
    for f in fs:
        d = np.load(f)
        caps.append((np.clip(np.round(d["CH1_codes"]), 0, 255).astype(np.uint8),
                     np.clip(np.round(d["CH2_codes"]), 0, 255).astype(np.uint8)))
    lut = E.code_mv_lut(927734, 32768, 2)
    cfg = _auto(E.EyeConfig.defaults())
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 8_000_000, E.PHASE_DATA
    eng, _ = _same(eye_cli, cfg, caps, 5000, lut, lut)
    q = eng.quality()
    assert q.valid == (E.QV_MARGIN | E.QV_WIDTH | E.QV_HEIGHT | E.QV_TIE | E.QV_LEVELS | E.QV_HMARGIN | E.QV_VMARGIN | E.QV_RATE01)
    assert q.grade == E.Q_GOOD and q.provisional
    r = q.refl[0]
    assert r.ok and r.step and 780 <= r.step_pm <= 880 and 50_000 <= r.width_ps <= 70_000


# --- grading, criteria, bodies, texts -------------------------------------------------------------------------------------


def test_qgrade_boundaries_and_hysteresis():
    g = E.qgrade
    assert [g(v, 200, 0, 3, E.Q_NONE) for v in (200, 199, 0, -1)] == [E.Q_GOOD, E.Q_WARN, E.Q_WARN, E.Q_BAD]
    assert g(199, 200, 0, 3, E.Q_GOOD) == E.Q_WARN and g(-1, 200, 0, 3, E.Q_GOOD) == E.Q_BAD
    assert [g(v, 200, 0, 3, E.Q_WARN) for v in (200, 202, 203)] == [E.Q_WARN, E.Q_WARN, E.Q_GOOD]
    assert [g(v, 200, 0, 3, E.Q_BAD) for v in (0, 2, 3, 202, 203)] == [E.Q_BAD, E.Q_BAD, E.Q_WARN, E.Q_WARN, E.Q_GOOD]
    prev, seq = E.Q_GOOD, []
    for v in (201, 199, 201, 199, 202, 199, 202, 203):
        prev = g(v, 200, 0, 3, prev)
        seq.append(prev)
    assert seq == [1, 2, 2, 2, 2, 2, 2, 1]
    # TIE: lower is better, passed negated
    assert [g(-v, -200, -350, 20, E.Q_NONE) for v in (200, 201, 350, 351)] == [E.Q_GOOD, E.Q_WARN, E.Q_WARN, E.Q_BAD]


def test_criteria_table_and_check():
    d = E.qcrit_default
    assert d(E.QM_MARGIN, 2_000_000) == (20, 0) and d(E.QM_WIDTH, 2_000_000) == (800, 600)
    assert d(E.QM_WIDTH, 5_000_000) == (800, 600) and d(E.QM_WIDTH, 8_000_000) == (750, 600)
    assert d(E.QM_HEIGHT, 8_000_000) == (700, 500) and d(E.QM_TIE, 8_000_000) == (200, 350)
    for m in (E.QM_MARGIN, E.QM_HEIGHT, E.QM_TIE):
        assert d(m, 500_000) == d(m, 8_000_000)
    c = E.qcrit_check
    assert c(E.QM_WIDTH, 800, 600) is None and c(4, 20, 0) == 2
    assert c(E.QM_WIDTH, 1001, 600) == 4 and c(E.QM_WIDTH, 800, -1) == 6
    assert c(E.QM_WIDTH, 600, 600) == 4 and c(E.QM_TIE, 350, 200) == 4 and c(E.QM_TIE, 200, 350) is None
    assert c(E.QM_MARGIN, 301, 0) == 4 and c(E.QM_MARGIN, -100, -101) == 6
    assert E.quality_set_error(0x10, 0, 0, 0, 0)[0] == 0 and E.quality_set_error(E.QS_OVERLAY, 2, 0, 0, 0) is None and E.quality_set_error(E.QS_OVERLAY, 3, 0, 0, 0)[0] == 1
    assert E.quality_set_error(E.QS_CRITERION, 0, 4, 20, 0)[0] == 2
    assert E.quality_set_error(E.QS_FILTER, 0, 0, 0, 0, 2)[0] == 3 and E.quality_set_error(E.QS_FILTER, 0, 0, 0, 0, 1) is None
    assert E.quality_set_error(E.QS_OVERLAY, 0, 0, 0, 0, 7) is None    # the filter byte is only read with FILTER
    assert E.quality_set_error(E.QS_CRITERION, 0, E.QM_WIDTH, 500, 600)[0] == 4
    assert E.quality_set_error(E.QS_OVERLAY | E.QS_DEFAULTS, 1, 99, 0, 0) is None   # metric is only read with CRITERION


def test_hand_criteria_and_defaults():
    eng = E.EyeEngine(E.EyeConfig.defaults())
    assert eng.quality().good == [20, 800, 700, 200] and eng.quality().warn == [0, 600, 500, 350]   # also before any waveform
    eng.quality_set(E.QS_CRITERION, 0, E.QM_WIDTH, 900, 700)
    q = eng.quality()
    assert q.hand == 2 and q.good[E.QM_WIDTH] == 900 and q.warn[E.QM_WIDTH] == 700
    eng.clear_counts()
    eng.set_cfg(dataclasses.replace(eng.cfg, phase=E.PHASE_DATA))
    assert eng.quality().hand == 2                       # survives the counters and a new configuration
    eng.quality_set(E.QS_DEFAULTS | E.QS_OVERLAY, 1)
    assert eng.quality().hand == 0 and eng.quality().overlay == 1
    eng.quality_set(E.QS_OVERLAY, 0)
    assert eng.quality().overlay == 0


def test_pack_unpack_and_label_vectors():
    q = E.EyeQuality(grade=E.Q_GOOD, provisional=0, decider=E.QM_MARGIN, valid=0x1F, mgrade=[1, 1, 1, 1], margin_pct=35,
                     width_pm=857, height_mv=2030, height_pm=890, tie_pp_ps=16400, tie_pp_pm=131, scale_pm=1350,
                     dom_mv=2350, rec_mv=60, wfm_tested=292, good=[20, 800, 700, 200], warn=[0, 600, 500, 350])
    q.refl[0] = E.EyeRefl(1, 1, 1, 3, 40, 78000, 625, 828, 60000, 60)
    b = q.pack()
    assert len(b) == E.QUALITY_LEN == 664 and E.EyeQuality.unpack(b) == q and b[116:128] == bytes([0, 1, 0, 0]) + bytes(8)   # gate OK, filter on (default), no counters
    assert b[128:160] == bytes(32) and E.EyeQuality.unpack(b[:E.QUALITY_LEN_OLD]).rw_state == 0   # 1.41: the recessive bit width block (state 0 = collecting, all zero)
    assert b[160:161] == bytes(1) and b[161] == E.LN_R_FEW and not any(b[162:])                    # 1.42: collecting line levels (reason: too few samples), no hints, no events
    assert E.quality_label(q) == "GOOD - Margin +35%"
    L = E.quality_label
    q.grade, q.provisional, q.decider, q.width_pm = E.Q_WARN, 1, E.QM_WIDTH, 620
    assert L(q) == "Prov. WARN - Width 0.62 UI"
    q.grade, q.provisional, q.decider, q.margin_pct = E.Q_BAD, 0, E.QM_MARGIN, -12
    assert L(q) == "BAD - Margin -12%"
    q.grade = E.Q_GOOD
    assert [L(dataclasses.replace(q, margin_pct=v)) for v in (100, 99, 0)] == \
        ["GOOD - Margin +100%+", "GOOD - Margin +99%", "GOOD - Margin +0%"]
    q.decider = E.QM_HEIGHT
    assert L(q) == "GOOD - Height 89%"
    q.decider = E.QM_TIE
    assert L(q) == "GOOD - TIE 13.1% UI"
    assert L(E.EyeQuality()) == "Quality --"
    for m in range(E.QM_N):
        for prov in (0, 1):
            assert len(L(dataclasses.replace(q, decider=m, provisional=prov, margin_pct=-100, width_pm=1000,
                                             height_pm=1000, tie_pp_pm=1000))) <= 88


def test_describe_object():
    q = E.EyeQuality(grade=E.Q_WARN, provisional=1, decider=E.QM_TIE, valid=0x1F, mgrade=[1, 1, 1, 2], margin_pct=150,
                     width_pm=857, height_mv=2030, height_pm=890, tie_pp_ps=70700, tie_pp_pm=250, scale_pm=2500,
                     dom_mv=2350, rec_mv=60, wfm_tested=40, wfm_failed=2, hand=1 << E.QM_TIE, dom_range=E.QD_INSIDE,
                     good=[20, 800, 700, 200], warn=[0, 600, 500, 350])
    d = q.describe()
    assert d["grade"] == "WARN" and d["provisional"] and d["deciding_metric"] == "tie" and d["mask_margin_pct"] == 150
    assert d["label"] == "Prov. WARN - TIE 25.0% UI"
    m = d["metrics"]
    assert m["mask_margin"]["shown"] == "+100%+" and m["mask_margin"]["value"] == 150
    assert m["eye_width"]["value"] == 0.857 and m["eye_width"]["good"] == 0.8 and m["eye_width"]["criterion"] == "default"
    assert m["eye_height"]["value"] == 89.0 and m["eye_height"]["mv"] == 2030
    assert m["tie"]["value"] == 25.0 and m["tie"]["ns"] == 70.7 and m["tie"]["criterion"] == "hand"
    assert m["tie"]["direction"] == "lower is better"
    assert d["levels"]["swing_mv"] == 2290 and d["levels"]["dominant_range"] == "inside"
    assert "unverified" in d["levels"]["dominant_range_note"]
    assert d["waveforms"] == {"tested": 40, "failed": 2, "mask_fail_rate": 0.05, "provisional_below": 100}
    assert "not part of the grade" in d["reflection_info"]["note"] and d["criteria_by_hand"] == ["tie"]
    assert E.EyeQuality().describe()["grade"] is None


# --- the wire, the simulator, the client -----------------------------------------------------------------------------------


def test_constants_and_tables():
    C = P.Cmd
    assert (int(C.EYE_GET_QUALITY), int(C.EYE_SET_QUALITY)) == (0x0605, 0x0606)
    assert P.QUALITY_MINOR == 38 and P.ACK_FILTER_MINOR == 39 and P.MASK_MODE_MINOR == 40 and P.RECWIDTH_MINOR == 41 and P.INSTALL_CHECK_MINOR == P.PROTO_MINOR == 42
    for c in (C.EYE_GET_QUALITY, C.EYE_SET_QUALITY):
        assert P.CMD_CAP[c] == P.Caps.CANFD_EYE
    assert P.REQUEST_SIZES[C.EYE_GET_QUALITY] == 0 and P.REQUEST_SIZES[C.EYE_SET_QUALITY] == 16 == E.QSET.size
    assert C.EYE_GET_QUALITY in P.LOG_ALLOWED and C.EYE_SET_QUALITY not in P.LOG_ALLOWED
    assert E.pack_quality_set(E.QS_CRITERION | E.QS_OVERLAY, 1, E.QM_WIDTH, 900, 700) == \
        bytes([3, 1, 1, 0]) + struct.pack("<hh", 900, 700) + bytes(8)


def test_sim_get_set_quality(scope):
    q = scope.eye_quality()
    assert q.grade == E.Q_NONE and q.decider == 0xFF and q.overlay == 0 and q.hand == 0
    assert q.good == [20, 800, 700, 200] and q.warn == [0, 600, 500, 350]
    assert scope.eye_set_quality(overlay=True).overlay == 1 and scope.eye_quality().overlay == 1
    q = scope.eye_set_quality(metric=E.QM_WIDTH, good=900, warn=700)
    assert q.hand == 1 << E.QM_WIDTH and q.good[E.QM_WIDTH] == 900 and q.overlay == 1       # the overlay stays
    q = scope.eye_set_quality(metric=E.QM_TIE, good=150, warn=300)
    assert q.hand == (1 << E.QM_WIDTH) | (1 << E.QM_TIE)
    q = scope.eye_set_quality(defaults=True, overlay=False)
    assert q.hand == 0 and q.overlay == 0 and q.good[E.QM_WIDTH] == 800
    # errors: nothing applied, the detail names the field
    for kw, detail in (({"metric": 4, "good": 20, "warn": 0}, 2), ({"metric": E.QM_WIDTH, "good": 1001, "warn": 600}, 4),
                       ({"metric": E.QM_WIDTH, "good": 800, "warn": -1}, 6),
                       ({"metric": E.QM_TIE, "good": 350, "warn": 200}, 4)):
        with pytest.raises(DeviceError) as e:
            scope.eye_set_quality(**kw)
        assert e.value.status == P.Status.E_BAD_ARG and e.value.detail == detail
    assert scope.eye_quality().hand == 0
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.EYE_SET_QUALITY, bytes(15))
    assert e.value.status == P.Status.E_BAD_LEN
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.EYE_SET_QUALITY, bytes([0x10]) + bytes(15))
    assert e.value.status == P.Status.E_BAD_ARG and e.value.detail == 0
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.EYE_SET_QUALITY, bytes([1, 3]) + bytes(14))      # page 2 is valid from 1.42
    assert e.value.detail == 1
    with pytest.raises(ScopeError):
        scope.eye_set_quality(metric=1, good=800)         # a criterion needs all three


def test_sim_quality_follows_the_eye(scope):
    setup_bus(scope)
    scope.eye_ctrl(E.A_START)
    for _ in range(4):
        scope.eye_result()
    scope.eye_ctrl(E.A_PAUSE)                      # nothing folds between the two reads
    q = scope.eye_quality()
    r = scope.eye_result()
    assert q.grade != E.Q_NONE and q.provisional and q.wfm_tested == r.wfm_tested > 0 and q.wfm_failed == r.wfm_failed
    assert q.valid & E.QV_WIDTH and q.mgrade[q.decider] == q.grade
    scope.eye_ctrl(E.A_RESET)
    assert scope.eye_quality().grade == E.Q_NONE


def test_old_firmware_has_no_quality(sim_factory):
    from fnirsi1013d.scope import Scope
    srv = sim_factory(proto_minor=37)
    s = Scope.connect(srv.url)
    try:
        assert s.has_eye and not s.has_eye_quality
        with pytest.raises(ScopeError, match="1.38"):
            s.eye_quality()
        with pytest.raises(DeviceError) as e:
            s._req(P.Cmd.EYE_GET_QUALITY)
        assert e.value.status == P.Status.E_UNKNOWN_CMD
    finally:
        s.close()


@pytest.fixture
def anyio_backend():
    return "asyncio"


@pytest.mark.anyio
async def test_tools_quality(sim_factory, tmp_path):
    srv = sim_factory()
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_set_timebase", sample_rate="50MS/s")
        await c.call("scope_set_trigger", total_samples=16000)
        await c.call("scope_canfd_eye_config", auto_setup=False)
        r = await c.call("scope_canfd_eye_result")
        assert r["quality"]["grade"] is None and r["quality"]["label"] == "Quality --"
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(3):
            r = await c.call("scope_canfd_eye_result")
        await c.call("scope_canfd_eye_control", action="pause")          # nothing folds between the reads below
        r = await c.call("scope_canfd_eye_result")
        q = r["quality"]
        assert q["grade"] in ("GOOD", "WARN", "BAD") and q["provisional"] is True
        assert set(q["metrics"]) == {"mask_margin", "eye_width", "eye_height", "tie"}
        assert q["waveforms"]["tested"] == r["result"]["waveforms"]["tested"] and "mask_fail_rate" in q["waveforms"]
        assert "reflection_info" in q and q["overlay"] is False
        assert any("recommended" in x and "not verified" in x for x in r["caveats"])
        assert any("never graded" in x for x in r["caveats"])
        # the configuration tool: overlay, one criterion in the user's units, then back to the defaults
        r = await c.call("scope_canfd_eye_config", quality_overlay=True)
        assert r["quality"]["overlay"] is True and r["effects"] == []
        r = await c.call("scope_canfd_eye_config", quality_criterion="eye_width", quality_good=0.9, quality_warn=0.7)
        m = r["quality"]["metrics"]["eye_width"]
        assert (m["good"], m["warn"], m["criterion"]) == (0.9, 0.7, "hand") and r["quality"]["criteria_by_hand"] == ["eye_width"]
        assert r["quality"]["overlay"] is True and r["effects"] == []          # the overlay stays, nothing cleared
        r = await c.call("scope_canfd_eye_config", quality_criterion="tie", quality_good=15, quality_warn=30)
        assert r["quality"]["metrics"]["tie"]["good"] == 15.0
        r = await c.call("scope_canfd_eye_config", quality_defaults=True, quality_overlay=False)
        assert r["quality"]["criteria_by_hand"] == [] and r["quality"]["overlay"] is False
        assert "good" in await c.fails("scope_canfd_eye_config", quality_criterion="tie", quality_good=40, quality_warn=30)
        assert "together" in await c.fails("scope_canfd_eye_config", quality_criterion="tie", quality_good=10)
        r = await c.call("scope_canfd_eye_result")
        assert r["quality"]["criteria_by_hand"] == []
        img = await c.session.call_tool("scope_canfd_eye_image", {})
        assert not img.isError and img.structuredContent["quality"]["label"]


@pytest.mark.anyio
async def test_tools_quality_on_old_firmware(sim_factory, tmp_path):
    async with client_for(sim_factory(proto_minor=37), tmp_path) as c:
        r = await c.call("scope_canfd_eye_result")
        assert "quality" not in r and any("predates fw 0.4.13" in x for x in r["caveats"])
        assert "0.4.13" in await c.fails("scope_canfd_eye_config", quality_overlay=True)


# --- the screen -----------------------------------------------------------------------------------------------------------


def _shot(cli: Path, cfg, caps, ps, l1, l2, overlay: bool) -> np.ndarray:
    out = subprocess.run([str(cli)] + (["overlay"] if overlay else []), input=_blob(cfg, caps, ps, l1, l2),
                         capture_output=True, check=True).stdout
    px = np.frombuffer(out, "<u2", 800 * 480).reshape(480, 800).astype(np.int32)
    return np.stack([(px >> 11 & 31) * 255 // 31, (px >> 5 & 63) * 255 // 63, (px & 31) * 255 // 31], -1)


def _shot_raw(cli: Path, cfg, caps, ps, l1, l2, overlay: bool) -> np.ndarray:
    out = subprocess.run([str(cli)] + (["overlay"] if overlay else []), input=_blob(cfg, caps, ps, l1, l2),
                         capture_output=True, check=True).stdout
    return np.frombuffer(out, "<u2", 800 * 480).reshape(480, 800).astype(np.int64)


def _tone_pixels(img: np.ndarray, x0: int, x1: int, y0: int, y1: int) -> dict[str, int]:
    box = img[y0:y1, x0:x1].reshape(-1, 3)
    r, g, b = box[:, 0], box[:, 1], box[:, 2]
    return {"green": int(((g > 150) & (r < 120) & (b < 150)).sum()), "red": int(((r > 200) & (g < 110) & (b < 110)).sum()),
            "amber": int(((r > 200) & (g > 130) & (g < 200) & (b < 60)).sum())}


def test_screen_badge_and_overlay(eye_shot):
    """eye_view.c on the host (display_lib.c): the badge in the top right corner (clear of the button row, whose pixels the
    badge and overlay never touch) in the grade's colour, the overlay panel dimming the plot behind it, the Quality button."""
    sig, cfg_kw, ps, start = CASES["nominal_clean"]
    caps, l1, l2 = make_caps(E.CanFdSignal(noise_mv=8), 12, seed=21, ps=5000, start="sof")
    cfg = _auto(E.EyeConfig.defaults())
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 2_000_000, E.PHASE_DATA
    off = _shot(eye_shot, cfg, caps, 5000, l1, l2, False)
    on = _shot(eye_shot, cfg, caps, 5000, l1, l2, True)
    eng = run_py(cfg, caps, 5000, l1, l2)
    q = eng.quality()
    badge = _tone_pixels(off, 470, 728, 83, 102)
    assert q.grade == E.Q_GOOD and badge["green"] > 40 and badge["red"] == 0, (q.grade, badge)
    # nothing but the badge in that corner changes when the overlay opens: the badge is identical
    assert np.array_equal(off[83:102, 470:728], on[83:102, 470:728])
    # the panel: dimmed (darker) behind its text, a frame, nothing outside it and the button row changed
    px_off, px_on = off[110:370, 700:724].astype(int).sum(), on[110:370, 700:724].astype(int).sum()    # right of the text
    assert px_off > 0 and px_on < px_off // 3
    assert np.array_equal(off[:, :298], on[:, :298]) and np.array_equal(off[384:, :], on[384:, :]) is False   # the button lit
    assert np.array_equal(off[384:430, :], on[384:430, :])           # the numbers line and the sample point labels untouched
    assert (on[104, 300:727] != off[104, 300:727]).any()
    # the Quality button is drawn lit while the overlay shows; the other four are the same
    xb = [726 - 5 * 84 - 4 * 6 + i * 90 for i in range(5)]
    for i in range(5):
        a, b = off[432:476, xb[i]:xb[i] + 84], on[432:476, xb[i]:xb[i] + 84]
        assert np.array_equal(a, b) == (i != 2)


def test_screen_overlay_dims_to_a_sixteenth(eye_shot):
    """fw 0.4.15: what is behind the overlay panel is dimmed to a sixteenth per colour channel (0.4.13 / 0.4.14: a quarter, so the map
    and the guide text behind showed through the panel's text). Over the panel's text-free right margin the screen with the overlay
    is canfd_eye.q_overlay_dim565 of the screen without it, pixel for pixel; outside the panel nothing but the Quality button changes."""
    caps, l1, l2 = make_caps(E.CanFdSignal(noise_mv=8), 12, seed=21, ps=5000, start="sof")
    cfg = _auto(E.EyeConfig.defaults())
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 2_000_000, E.PHASE_DATA
    off = _shot_raw(eye_shot, cfg, caps, 5000, l1, l2, False)
    on = _shot_raw(eye_shot, cfg, caps, 5000, l1, l2, True)
    box = (slice(132, 370), slice(704, 724))      # below the page tag "1/2" (fw 0.4.19) in the title line
    assert np.array_equal(on[box], E.q_overlay_dim565(off[box]))
    assert (off[box] != 0).any() and (on[box] >> 12).max() <= 0          # the map / guides are there without it, near black with it
    luma = lambda px: ((px >> 11) * 8 + ((px >> 5) & 63) * 4 + (px & 31) * 8).astype(int)       # noqa: E731
    assert luma(on[box]).max() <= 40
    assert np.array_equal(off[:, :298], on[:, :298]) and np.array_equal(off[:, 728:], on[:, 728:])    # nothing outside the panel
    assert np.array_equal(off[:100], on[:100]) and np.array_equal(off[384:430], on[384:430])
    assert (on[104, 300:727] != off[104, 300:727]).any()               # the frame stays


def test_screen_badge_is_red_with_mask_hits(eye_shot):
    sig, cfg_kw, ps, start = CASES["glitches_fail"]
    caps, l1, l2 = make_caps(E.CanFdSignal(**sig), 12, seed=21, ps=ps, start=start)
    cfg = dataclasses.replace(E.EyeConfig.defaults(), **cfg_kw)
    img = _shot(eye_shot, cfg, caps, ps, l1, l2, False)
    eng = run_py(cfg, caps, ps, l1, l2)
    assert eng.quality().grade == E.Q_BAD
    t = _tone_pixels(img, 470, 728, 83, 102)
    assert t["red"] > 40 and t["green"] == 0, t


def _hit_screen(cli: Path, *args: str) -> np.ndarray:
    """A glitchy bus (a few mask hits) through eye_view.c on the host; extra eye_shot arguments (steady, tick=N)."""
    return _hit_screen_disp(cli, None, *args)


def _hit_screen_disp(cli: Path, display, *args: str) -> np.ndarray:
    caps, l1, l2 = make_caps(E.CanFdSignal(glitch_prob=0.3, noise_mv=8), 12, seed=21, ps=5000, start="sof")
    cfg = _auto(E.EyeConfig.defaults())
    if display is not None:
        cfg.display = display
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 2_000_000, E.PHASE_DATA
    out = subprocess.run([str(cli), *args], input=_blob(cfg, caps, 5000, l1, l2), capture_output=True, check=True).stdout
    return np.frombuffer(out, "<u2", 800 * 480).reshape(480, 800).astype(np.int64)


def test_screen_mask_hits_blink(eye_shot):
    """canfd-render: a mask hit (one magenta 2 x 2 cell in the amber fill) blinks, like a camera's highlight warning, at its own size:
    white in the lit half second, magenta in the dark half; a clean eye has no magenta."""
    WHITE, HIT = 0xFFFF, 0xF81F
    dark = _hit_screen(eye_shot, "tick=0", "steady")             # 3 s on: phase 0, the dark half
    lit = _hit_screen(eye_shot, "tick=500", "steady")            # 3.5 s: the lit half
    ys, xs = np.nonzero(dark[:, :728] == HIT)
    assert len(xs) >= 4, "the glitchy bus must have hits"
    assert all(lit[y, x] == WHITE for x, y in zip(xs, ys))       # every pixel of a hit cell turns white
    assert not (lit[:, :728] == HIT).any()
    assert (dark[:, :728] == 0xF800).any()                       # the outline is red while there are hits, in both halves
    # the cells keep their size, and the outline keeps its colour: the lit picture differs from the dark one in the hit pixels only
    assert (lit[49:449, :728] != dark[49:449, :728]).sum() == len(xs)
    caps, l1, l2 = make_caps(E.CanFdSignal(noise_mv=8), 12, seed=21, ps=5000, start="sof")
    clean = _shot_raw(eye_shot, _auto(E.EyeConfig.defaults()), caps, 5000, l1, l2, False)
    assert not (clean[:, :728] == HIT).any()


def test_screen_mask_derivation_guides(eye_shot):
    """canfd-render: with the guides on, the screen shows how the mask is placed: a ring at the threshold crossing of the 0 UI line, a ruler
    on the threshold line to the sample point, the half width bracket under the mask and the top / bottom leaders; with them off, none of it
    (the pictures differ only there) and the top line names the mask by its numbers, not by ISO."""
    BLUE, AMBER = 0x6CCCFF, 0xFFBB44

    def rgb565(c):
        r, g, b = (c >> 16) & 255, (c >> 8) & 255, c & 255
        return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)

    on = _hit_screen_disp(eye_shot, 0, "tick=500", "steady")
    off = _hit_screen_disp(eye_shot, 0x20, "tick=500", "steady")            # EYE_DISP_NOGUIDES
    assert (on[:, :728] == rgb565(BLUE)).sum() > 100, "the sample-point ruler"
    assert (on[:, :728] == rgb565(AMBER)).sum() > 60, "the half-width bracket and the 0.9 / 0.5 V leaders"
    assert (off[:, :728] == rgb565(BLUE)).sum() == 0 and (off[:, :728] == rgb565(AMBER)).sum() == 0


def test_screen_sp_scale_spans_zero_to_one_ui(eye_shot):
    """canfd-render: the thin scale line under the plot runs exactly from the 0 UI line to the 1 UI line (end ticks on the lines, a tick at the
    sample point); the usable sample-point window is a thicker bar one row above it that ends inside, where 'SP usable' says."""
    BAR = 0x609C9C

    def rgb565(c):
        return (((c >> 16) & 255) >> 3 << 11) | ((((c >> 8) & 255) >> 2) << 5) | ((c & 255) >> 3)

    img = _hit_screen_disp(eye_shot, 0, "tick=500", "steady")
    x0, x1 = 2 + 500 * 728 // 2000, 2 + 1500 * 728 // 2000                      # the 0 UI and 1 UI lines
    col = rgb565(BAR)
    n = lambda y: int((img[y, x0:x1 + 1] == col).sum())
    full = [y for y in range(380, 430) if n(y) > (x1 - x0) * 0.9]               # a row coloured over the whole 0..1 UI span: the thin scale line
    assert len(full) == 1, full
    ys = full[0]
    xs = np.nonzero(img[ys, :728] == col)[0]
    assert xs.min() <= x0 + 1 and xs.max() >= x1 - 1, (xs.min(), xs.max(), x0, x1)
    bars = [y for y in range(ys - 5, ys) if 50 < n(y) < (x1 - x0) * 0.9]        # the usable-window bar rows, shorter than the scale
    assert len(bars) == 3, bars
    on = np.concatenate(([0], (img[bars[1], :728] == col).astype(int), [0]))
    d = np.diff(on)
    st, en = np.nonzero(d == 1)[0], np.nonzero(d == -1)[0] - 1                  # runs of the bar colour (the 0 / 1 UI lines' end ticks are 1 px runs)
    k = int(np.argmax(en - st))
    assert en[k] - st[k] > 50 and st[k] > x0 + 1 and en[k] < x1 - 1             # the bar itself lies inside the scale, not on the lines
