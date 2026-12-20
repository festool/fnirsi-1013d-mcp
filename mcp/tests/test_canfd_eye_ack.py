"""CAN FD eye ACK edge filter and validity gate (fw 0.4.14, protocol 1.39): the Python mirror against the firmware engine
(eye_cli with "nofilter" / "acks"), the late-ACK scenarios of the simulator, the real captures, the wire and the host client."""

from __future__ import annotations

import dataclasses
import shutil
import struct
import subprocess
from pathlib import Path

import numpy as np
import pytest
from test_canfd_eye import CASES, make_caps
from test_canfd_eye_quality import _auto, _blob, _same, run_cli_quality, run_py
from test_canfd_eye_sim import setup_bus
from test_server import client_for

from fnirsi1013d import canfd_eye as E
from fnirsi1013d import protocol as P
from fnirsi1013d.scope import DeviceError, ScopeError

ROOT = Path(__file__).resolve().parents[2]
SCOPE = ROOT / "firmware" / "scope"
REAL_2M = Path(__file__).parent / "fixtures" / "eye_2M_oneterm_3caps.npz"
GLOW = Path("/Users/tommy/Documents/Projects/ai_agents/fnirsi-test/glowdata")


@pytest.fixture(scope="module")
def eye_cli(tmp_path_factory) -> Path:
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc or not (SCOPE / "eye_core.c").exists():
        pytest.skip("no C compiler or no firmware source")
    out = tmp_path_factory.mktemp("eyeack") / "eye_cli"
    subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{SCOPE}", "-o", str(out),
                    str(SCOPE / "host_tests" / "eye_cli.c"), str(SCOPE / "eye_core.c")], check=True)
    return out


def _cli(cli: Path, cfg, caps, ps, l1, l2, filt: bool):
    """(result body, map, ack_edges, ack_hits) of eye_cli with the filter on / off."""
    args = ["acks"] + ([] if filt else ["nofilter"])
    out = subprocess.run([str(cli), *args], input=_blob(cfg, caps, ps, l1, l2), capture_output=True, check=True).stdout
    m = np.frombuffer(out, "<u2", E.MAP_W * E.MAP_H, E.RESULT_LEN).reshape(E.MAP_H, E.MAP_W)
    ae, ah = struct.unpack_from("<II", out, len(out) - 8)
    return out[:E.RESULT_LEN], m, ae, ah


def _py(cfg, caps, ps, l1, l2, filt: bool) -> E.EyeEngine:
    eng = E.EyeEngine(dataclasses.replace(cfg))
    eng.state = E.ST_RUNNING
    eng.ack_filter = int(filt)
    for i, (a, b) in enumerate(caps):
        eng.now_ms = 1000 + 50 * i   # the clock eye_cli uses (fw 0.4.19 event log)
        eng.add_capture(a, b, ps, l1, l2)
    return eng


def _scenario_caps(name: str, k: int, seed: int):
    sd, cd = E.SCENARIOS[name]
    sig = E.CanFdSignal.from_dict(sd)
    cfg = E.EyeConfig.defaults()
    for key, v in cd.items():
        setattr(cfg, key, v)
    ps = E.suggest_sample_ps(cfg)
    rng = np.random.default_rng(seed)
    caps, l1, l2 = [], None, None
    for _ in range(k):
        a, b, l1, l2 = E.synth_capture(sig, rng, sample_ps=ps)
        caps.append((a, b))
    return cfg, caps, ps, l1, l2


# --- C = Python -----------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("filt", [True, False])
@pytest.mark.parametrize("name", ["data_5M_late_ack", "data_2M_late_ack", "data_2M_clean", "data_2M_ringing_jitter",
                                  "nominal_500k_clean", "data_2M_glitches_fail"])
def test_filter_matches_c_scenarios(eye_cli, name, filt):
    cfg, caps, ps, l1, l2 = _scenario_caps(name, 12, seed=5)
    res_c, map_c, ae, ah = _cli(eye_cli, cfg, caps, ps, l1, l2, filt)
    eng = _py(cfg, caps, ps, l1, l2, filt)
    assert res_c == eng.result().pack()
    assert np.array_equal(map_c.astype(np.int64), eng.map)
    assert (ae, ah) == (eng.ack_edges, eng.ack_hits)
    if not filt:
        assert (ae, ah) == (0, 0)


@pytest.mark.parametrize("filt", [True, False])
@pytest.mark.parametrize("name", list(CASES))
def test_filter_matches_c_cases(eye_cli, name, filt):
    sd, cd, ps, start = CASES[name]
    cfg = dataclasses.replace(E.EyeConfig.defaults(), **cd)
    caps, l1, l2 = make_caps(E.CanFdSignal.from_dict(sd), 5, seed=17, ps=ps, start=start)
    res_c, map_c, ae, ah = _cli(eye_cli, cfg, caps, ps, l1, l2, filt)
    eng = _py(cfg, caps, ps, l1, l2, filt)
    assert res_c == eng.result().pack() and (ae, ah) == (eng.ack_edges, eng.ack_hits)
    assert np.array_equal(map_c.astype(np.int64), eng.map)


@pytest.mark.parametrize("filt", [True, False])
def test_quality_body_matches_c_with_the_filter(eye_cli, filt):
    """The 128-byte body (gate, filter, counters at 116..127) with the filter on and off, Auto measuring the levels."""
    cfg, caps, ps, l1, l2 = _scenario_caps("data_2M_late_ack", 14, seed=9)
    _auto(cfg)
    args = [] if filt else ["nofilter"]
    out = subprocess.run([str(eye_cli), "quality", *args], input=_blob(cfg, caps, ps, l1, l2), capture_output=True,
                         check=True).stdout
    eng = _py(cfg, caps, ps, l1, l2, filt)
    assert eng.quality().pack() == out[:E.QUALITY_LEN]
    q = E.EyeQuality.unpack(out[:E.QUALITY_LEN])
    assert q.filter == int(filt) and q.gate == eng.quality().gate


# --- the pillar: filter on / off ------------------------------------------------------------------------------------------


@pytest.mark.parametrize("name,min_off_hits", [("data_2M_late_ack", 5), ("data_5M_late_ack", 0)])
def test_late_ack_pillar_filter_on_off(name, min_off_hits):
    out = {}
    for filt in (True, False):
        cfg, caps, ps, l1, l2 = _scenario_caps(name, 60, seed=3)
        _auto(cfg)
        eng = _py(cfg, caps, ps, l1, l2, filt)
        out[filt] = (eng.result(), eng.quality(), eng)
    (r1, q1, e1), (r0, q0, e0) = out[True], out[False]
    assert r1.mask_hits == 0 and r1.verdict == E.V_PASS and q1.grade == E.Q_GOOD and q1.gate == E.QG_OK
    assert e1.ack_edges > 0 and e0.ack_edges == 0 and e0.ack_hits == 0
    assert r0.mask_hits >= min_off_hits and r0.tie_pp_ps > 2 * r1.tie_pp_ps          # the ACK edge is the TIE outlier
    assert q0.grade == E.Q_BAD and q0.margin_pct < 0 and q1.margin_pct > 20
    # the hits of the stub are counted apart and never in the grade
    assert r1.mask_hits == 0 and e1.ack_hits >= 0


def test_clean_bus_nothing_to_lose():
    """An ACK on the data grid: the filter takes the same edges out of the TIE, no hits either way, the grade stays GOOD."""
    for filt in (True, False):
        cfg, caps, ps, l1, l2 = _scenario_caps("data_2M_clean", 40, seed=3)
        eng = _py(_auto(cfg), caps, ps, l1, l2, filt)
        q = eng.quality()
        assert eng.result().mask_hits == 0 and q.grade == E.Q_GOOD


def test_set_filter_clears_map_and_counters():
    cfg, caps, ps, l1, l2 = _scenario_caps("data_2M_late_ack", 6, seed=3)
    eng = _py(cfg, caps, ps, l1, l2, True)
    assert eng.ack_edges > 0 and eng.map.sum() > 0
    eng.quality_set(E.QS_FILTER, filt=1)                # the same value: nothing cleared
    assert eng.ack_edges > 0
    eng.quality_set(E.QS_FILTER, filt=0)
    assert eng.ack_filter == 0 and eng.ack_edges == 0 and eng.map.sum() == 0 and eng.wfm_tested == 0
    q = eng.quality()
    assert q.filter == 0 and "off" in q.excluded_describe(0)["note"]
    eng.quality_set(E.QS_FILTER, filt=1)
    assert eng.ack_filter == 1


# --- the real captures --------------------------------------------------------------------------------------------------


def _real_2m_caps():
    d = np.load(REAL_2M)
    caps = [(d["ch1"][i], d["ch2"][i]) for i in range(len(d["ch1"]))]
    cfg = E.EyeConfig.defaults()
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 2_000_000, E.PHASE_DATA
    return cfg, caps, int(d["sample_ps"]), d["lut1"], d["lut2"]


@pytest.mark.parametrize("filt", [True, False])
def test_real_2m_fixture_bit_exact(eye_cli, filt):
    cfg, caps, ps, l1, l2 = _real_2m_caps()
    for c in (cfg, _auto(dataclasses.replace(cfg))):
        res_c, map_c, ae, ah = _cli(eye_cli, c, caps, ps, l1, l2, filt)
        eng = _py(c, caps, ps, l1, l2, filt)
        assert res_c == eng.result().pack() and (ae, ah) == (eng.ack_edges, eng.ack_hits)
        assert np.array_equal(map_c.astype(np.int64), eng.map)


def test_real_2m_fixture_the_filter_costs_little():
    """On the real 2 Mb/s one-termination bus the ACK sits on the data grid: the filter changes no verdict and leaves out
    well under 2 % of the edges (the three captures of the fixture)."""
    cfg, caps, ps, l1, l2 = _real_2m_caps()
    cfg = _auto(cfg)
    caps = caps * 4
    on, off = _py(cfg, caps, ps, l1, l2, True), _py(cfg, caps, ps, l1, l2, False)
    r1, r0 = on.result(), off.result()
    assert r0.edges_used > 0 and r0.mask_hits == r1.mask_hits == 0
    assert on.ack_edges == r0.edges_used - r1.edges_used >= 0
    assert on.ack_edges <= 0.02 * r0.edges_used and r1.verdict == r0.verdict


@pytest.mark.skipif(not (GLOW / "8M_longwire_2026-12-20").is_dir(), reason="the bench captures are not on this machine")
def test_real_8m_bench_bit_exact_and_rate(eye_cli):
    fs = sorted((GLOW / "8M_longwire_2026-12-20").glob("cap_*.npz"))[:40]
    caps = []
    for f in fs:
        d = np.load(f)
        caps.append((np.clip(np.round(d["CH1_codes"]), 0, 255).astype(np.uint8),
                     np.clip(np.round(d["CH2_codes"]), 0, 255).astype(np.uint8)))
    lut = E.code_mv_lut(927734, 32768, 2)
    cfg = E.EyeConfig.defaults()
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, 8_000_000, E.PHASE_DATA
    cfg = _auto(cfg)
    res_c, _, ae, ah = _cli(eye_cli, cfg, caps, 5000, lut, lut, True)
    eng = _py(cfg, caps, 5000, lut, lut, True)
    assert res_c == eng.result().pack() and (ae, ah) == (eng.ack_edges, eng.ack_hits)
    assert eng.ack_edges <= 0.01 * eng.result().edges_used      # ~0.7 % of the records hold a frame end at 8 Mb/s


# --- wire, simulator, host client ---------------------------------------------------------------------------------------


def test_sim_filter_get_set_and_excluded(scope):
    setup_bus(scope)
    q = scope.eye_quality()
    assert q.filter == 1 and q.ack_edges == 0 and q.ack_known
    scope.eye_ctrl(E.A_START)
    for _ in range(3):
        scope.eye_result()
    scope.eye_ctrl(E.A_PAUSE)
    q = scope.eye_quality()
    assert q.filter == 1 and q.wfm_tested > 0
    q = scope.eye_set_quality(ack_filter=False)
    assert q.filter == 0 and q.ack_edges == 0 and scope.eye_result().wfm_tested == 0      # the map started again
    assert scope.eye_quality().excluded_describe(0)["ack_filter"] == "off"
    q = scope.eye_set_quality(ack_filter=True)
    assert q.filter == 1
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.EYE_SET_QUALITY, bytes([E.QS_FILTER, 0, 0, 2]) + bytes(12))
    assert e.value.status == P.Status.E_BAD_ARG and e.value.detail == 3
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.EYE_SET_QUALITY, bytes([0x10]) + bytes(15))
    assert e.value.detail == 0


def test_old_protocol_has_no_filter(sim_factory):
    from fnirsi1013d.scope import Scope
    srv = sim_factory(proto_minor=38)
    s = Scope.connect(srv.url)
    try:
        q = s.eye_quality()
        assert not q.ack_known and q.excluded_describe(0) is None and q.filter == 0 and q.gate == 0   # 1.38: bytes 116.. are zero
        assert not s.has_eye_ack_filter
        with pytest.raises(ScopeError, match="1.39"):
            s.eye_set_quality(ack_filter=False)
    finally:
        s.close()


def test_pack_tail_and_describe():
    q = E.EyeQuality(grade=E.Q_NONE, gate=E.QG_RATE, filter=0, ack_edges=7, ack_hits=3)
    b = q.pack()
    assert b[116] == E.QG_RATE and b[117] == 0 and struct.unpack_from("<II", b, 120) == (7, 3)
    u = E.EyeQuality.unpack(b)
    assert (u.gate, u.filter, u.ack_edges, u.ack_hits) == (E.QG_RATE, 0, 7, 3)
    assert E.quality_label(u) == "N/A - rate mismatch"
    d = u.describe()
    assert d["grade"] == "N/A" and d["gate"]["state"] == "n/a" and d["gate"]["reason"] == E.QG_NAMES[E.QG_RATE]
    for g, text in ((E.QG_AUTO, "COLLECTING - Auto setup"), (E.QG_COOL, "COLLECTING - re-measured"),
                    (E.QG_NODATA, "N/A - no data phase"), (E.QG_CLIP, "N/A - clipped")):
        assert E.quality_label(E.EyeQuality(gate=g)) == text and len(text) <= 88
    assert E.quality_label(E.EyeQuality(gate=E.QG_FEW, wfm_tested=4)) == "COLLECTING 4/10"
    assert E.quality_label(E.EyeQuality(gate=E.QG_FEW, wfm_tested=600)) == "COLLECTING 10/10"


# --- the MCP tools ------------------------------------------------------------------------------------------------------


@pytest.fixture
def anyio_backend():
    return "asyncio"


@pytest.mark.anyio
async def test_tool_excluded_and_ack_filter(sim_factory, tmp_path):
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
        await c.call("scope_canfd_eye_control", action="pause")
        r = await c.call("scope_canfd_eye_result")
        ex = r["excluded"]
        assert ex["ack_filter"] == "on" and ex["ack_edges"] >= 0 and ex["ack_hits"] >= 0 and "never graded" in ex["note"]
        assert ex["edges_kept"] == r["result"]["edges_used"]
        r = await c.call("scope_canfd_eye_config", ack_filter=False)
        assert r["ack_filter"] == "off" and any("ACK edge filter" in x for x in r["caveats"])
        r = await c.call("scope_canfd_eye_result")
        assert r["excluded"]["ack_filter"] == "off" and r["result"]["waveforms"]["tested"] == 0      # the map started again
        r = await c.call("scope_canfd_eye_config", ack_filter=True)
        assert r["ack_filter"] == "on"


@pytest.mark.anyio
async def test_tool_excluded_on_old_firmware(sim_factory, tmp_path):
    async with client_for(sim_factory(proto_minor=38), tmp_path) as c:
        r = await c.call("scope_canfd_eye_result")
        assert "excluded" not in r or r["excluded"] is None
        assert "0.4.14" in await c.fails("scope_canfd_eye_config", ack_filter=False)
