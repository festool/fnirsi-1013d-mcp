"""CAN FD eye record-start guard (fw 0.4.15, docs/plans/canfd-eye-render.md section 20): the first word of a full-depth record
(2 samples) is the signal two words after the record's end, not the signal of its start. The Python mirror against the firmware engine
(eye_cli with "noguard"), the simulator's stale-start option, and the real captures that showed it (fixture: 12 records of a 2 Mb/s
bus whose first edge at sample 1 was folded, 6 of an 8 Mb/s long wire)."""

from __future__ import annotations

import dataclasses
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pytest
from test_canfd_eye_quality import _auto, _blob, _same

from fnirsi1013d import canfd_eye as E

ROOT = Path(__file__).resolve().parents[2]
SCOPE = ROOT / "firmware" / "scope"
REAL = Path(__file__).parent / "fixtures" / "eye_stale_start_18caps.npz"


@pytest.fixture(scope="module")
def eye_cli(tmp_path_factory) -> Path:
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc or not (SCOPE / "eye_core.c").exists():
        pytest.skip("no C compiler or no firmware source")
    out = tmp_path_factory.mktemp("eyeguard") / "eye_cli"
    subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{SCOPE}", "-o", str(out),
                    str(SCOPE / "host_tests" / "eye_cli.c"), str(SCOPE / "eye_core.c")], check=True)
    return out


def _cli(cli: Path, cfg, caps, ps, l1, l2, guard: bool):
    """(result body, map) of eye_cli with the guard on / off."""
    args = [] if guard else ["noguard"]
    out = subprocess.run([str(cli), *args], input=_blob(cfg, caps, ps, l1, l2), capture_output=True, check=True).stdout
    m = np.frombuffer(out, "<u2", E.MAP_W * E.MAP_H, E.RESULT_LEN).reshape(E.MAP_H, E.MAP_W)
    return out[:E.RESULT_LEN], m


def _py(cfg, caps, ps, l1, l2, guard: bool) -> E.EyeEngine:
    eng = E.EyeEngine(dataclasses.replace(cfg))
    eng.state = E.ST_RUNNING
    eng.rec_guard = E.REC_GUARD if guard else 0
    for a, b in caps:
        eng.add_capture(a, b, ps, l1, l2)
    return eng


def _real(which: str, data_bps: int):
    d = np.load(REAL)
    caps = [(d[f"{which}_ch1"][i], d[f"{which}_ch2"][i]) for i in range(len(d[f"{which}_ch1"]))]
    cfg = E.EyeConfig.defaults()
    cfg.nominal_bps, cfg.data_bps, cfg.phase = 500_000, data_bps, E.PHASE_DATA
    lut = d["lut"].astype(np.int64)
    return cfg, caps, int(d["sample_ps"]), lut, lut


def test_guard_constant_and_default():
    assert E.REC_GUARD == 2
    eng = E.EyeEngine()
    assert eng.rec_guard == E.REC_GUARD


# --- C = Python -----------------------------------------------------------------------------------------------------------


@pytest.mark.parametrize("which,bps", [("pillar", 2_000_000), ("m8", 8_000_000)])
@pytest.mark.parametrize("guard", [True, False])
@pytest.mark.parametrize("auto", [True, False])
def test_real_fixture_bit_exact(eye_cli, which, bps, guard, auto):
    cfg, caps, ps, l1, l2 = _real(which, bps)
    cfg = _auto(cfg) if auto else cfg
    res_c, map_c = _cli(eye_cli, cfg, caps, ps, l1, l2, guard)
    eng = _py(cfg, caps, ps, l1, l2, guard)
    assert res_c == eng.result().pack()
    assert np.array_equal(map_c.astype(np.int64), eng.map)


@pytest.mark.parametrize("which,bps", [("pillar", 2_000_000), ("m8", 8_000_000)])
def test_real_fixture_quality_matches_c(eye_cli, which, bps):
    cfg, caps, ps, l1, l2 = _real(which, bps)
    _same(eye_cli, _auto(cfg), caps, ps, l1, l2)      # the guard is on in eye_cli quality: body, edge histograms, levels, grades


def test_synthetic_stale_start_bit_exact(eye_cli):
    sd, cd = E.SCENARIOS["data_2M_stale_start"]
    sig = E.CanFdSignal.from_dict(sd)
    cfg = E.EyeConfig.defaults()
    for k, v in cd.items():
        setattr(cfg, k, v)
    cfg = _auto(cfg)
    rng = np.random.default_rng(7)
    caps, l1, l2 = [], None, None
    for _ in range(24):
        a, b, l1, l2 = E.synth_capture(sig, rng, sample_ps=5000, start="any")
        caps.append((a, b))
    for guard in (True, False):
        res_c, map_c = _cli(eye_cli, cfg, caps, 5000, l1, l2, guard)
        eng = _py(cfg, caps, 5000, l1, l2, guard)
        assert res_c == eng.result().pack() and np.array_equal(map_c.astype(np.int64), eng.map)


# --- the effect -----------------------------------------------------------------------------------------------------------


def test_real_2m_pillar_edges_gone():
    """The 4 records of the fixture whose first edge (sample 1, -0.15 UI) was folded: TIE pk-pk 80+ ns without the guard, one run's
    jitter with it, and exactly those 4 edges are the difference."""
    cfg, caps, ps, l1, l2 = _real("pillar", 2_000_000)
    cfg = _auto(cfg)
    off, on = _py(cfg, caps, ps, l1, l2, False), _py(cfg, caps, ps, l1, l2, True)
    r0, r1 = off.result(), on.result()
    assert r0.tie_pp_ps > 70_000 and r1.tie_pp_ps < 15_000, (r0.tie_pp_ps, r1.tie_pp_ps)
    assert r0.edges_used - r1.edges_used == 4
    assert on.quality().grade == E.Q_GOOD and r1.verdict == E.V_PASS


def test_real_8m_two_records_lose_an_edge():
    cfg, caps, ps, l1, l2 = _real("m8", 8_000_000)
    cfg = _auto(cfg)
    off, on = _py(cfg, caps, ps, l1, l2, False), _py(cfg, caps, ps, l1, l2, True)
    r0, r1 = off.result(), on.result()
    assert r0.edges_used - r1.edges_used == 2 and r0.mask_hits == r1.mask_hits == 0
    assert r1.tie_pp_ps <= r0.tie_pp_ps


def _stale_run(stale: int, guard: bool, start: str, seed: int = 5, k: int = 120) -> E.EyeEngine:
    sd, cd = E.SCENARIOS["data_2M_stale_start"]
    sd = dict(sd, stale_start=stale)
    sig = E.CanFdSignal.from_dict(sd)
    cfg = E.EyeConfig.defaults()
    for key, v in cd.items():
        setattr(cfg, key, v)
    cfg = _auto(cfg)
    rng = np.random.default_rng(seed)
    eng = E.EyeEngine(cfg)
    eng.state = E.ST_RUNNING
    eng.rec_guard = E.REC_GUARD if guard else 0
    for _ in range(k):
        a, b, l1, l2 = E.synth_capture(sig, rng, sample_ps=5000, start=start)
        eng.add_capture(a, b, 5000, l1, l2)
    return eng


def test_simulator_stale_start_reproduces_without_guard_and_vanishes_with_it():
    off, on = _stale_run(2, False, "any"), _stale_run(2, True, "any")
    clean = _stale_run(0, True, "any")
    r0, r1, rc = off.result(), on.result(), clean.result()
    assert r0.tie_pp_ps > 100_000                      # the false first edge, ~ -0.15 UI of 500 ns off the grid
    assert r1.tie_pp_ps < 40_000 and rc.tie_pp_ps < 40_000
    assert off.quality().grade != E.Q_GOOD and on.quality().grade == E.Q_GOOD
    assert r0.edges_used > r1.edges_used


def test_simulator_stale_start_off_is_the_old_synth():
    """stale_start 0 draws the same random numbers and builds the same records as before the option existed."""
    sig = E.CanFdSignal(noise_mv=8)
    a1 = E.synth_capture(sig, np.random.default_rng(3), sample_ps=5000)
    a2 = E.synth_capture(dataclasses.replace(sig, stale_start=0), np.random.default_rng(3), sample_ps=5000)
    assert all(np.array_equal(x, y) for x, y in zip(a1, a2, strict=True))
    s = E.synth_capture(dataclasses.replace(sig, stale_start=2), np.random.default_rng(3), sample_ps=5000)
    assert len(s[0]) == 16382


def test_guard_keeps_the_time_axis():
    """The guard drops samples from the detection, not from the record: a step at sample 100 is at 100 with and without it."""
    lut = E.code_mv_lut(20_000 * 256, 128 * 256, 2)
    a = np.full(2000, 128, np.uint8)
    a[100:] = 228
    b = np.full(2000, 128, np.uint8)
    cfg = E.EyeConfig.defaults()
    cfg.flags |= E.FLAG_AUTO_OFF
    ts = []
    for g in (0, E.REC_GUARD):
        eng = E.EyeEngine(dataclasses.replace(cfg))
        eng.state = E.ST_RUNNING
        eng.rec_guard = g
        eng.add_capture(a, b, 5000, lut, lut)
        ts.append(list(eng._et))
    assert ts[0] == ts[1] and len(ts[0]) == 1 and ts[0][0] >> 16 == 99


def test_guard_boundary():
    lut = E.code_mv_lut(20_000 * 256, 128 * 256, 2)
    cfg = E.EyeConfig.defaults()
    cfg.flags |= E.FLAG_AUTO_OFF
    b = np.full(2000, 128, np.uint8)

    def edges_of(stale: int, guard: int) -> int:
        a = np.full(2000, 128, np.uint8)
        a[:stale] = 228
        eng = E.EyeEngine(dataclasses.replace(cfg))
        eng.state = E.ST_RUNNING
        eng.rec_guard = guard
        eng.add_capture(a, b, 5000, lut, lut)
        return eng.nedges

    assert (edges_of(2, 0), edges_of(2, 1), edges_of(2, 2)) == (1, 1, 0)
    assert (edges_of(3, 2), edges_of(3, 3)) == (1, 0)


def test_guard_short_record_taken_whole():
    lut = E.code_mv_lut(20_000 * 256, 128 * 256, 2)
    a = np.array([228, 228, 128], np.uint8)
    eng = E.EyeEngine()
    eng.state = E.ST_RUNNING
    eng.add_capture(a, np.full(3, 128, np.uint8), 5000, lut, lut)
    assert eng.nedges == 1
