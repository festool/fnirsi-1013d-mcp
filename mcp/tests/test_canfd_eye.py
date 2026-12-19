"""CAN FD eye (protocol 1.35, phase P4): the Python reference against the firmware engine (eye_core.c via eye_cli),
the wire bodies, the synthetic traffic and the PNG."""

from __future__ import annotations

import dataclasses
import shutil
import struct
import subprocess
import zlib
from pathlib import Path

import numpy as np
import pytest

from fnirsi1013d import canfd_eye as E

ROOT = Path(__file__).resolve().parents[2]
SCOPE = ROOT / "firmware" / "scope"


@pytest.fixture(scope="module")
def eye_cli(tmp_path_factory) -> Path:
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc or not (SCOPE / "eye_core.c").exists():
        pytest.skip("no C compiler or no firmware source")
    out = tmp_path_factory.mktemp("eye") / "eye_cli"
    subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{SCOPE}", "-o", str(out),
                    str(SCOPE / "host_tests" / "eye_cli.c"), str(SCOPE / "eye_core.c")], check=True)
    return out


def run_cli(cli: Path, cfg: E.EyeConfig, caps: list[tuple[np.ndarray, np.ndarray]], ps: int, l1, l2):
    n = len(caps[0][0])
    blob = bytearray(b"EYE1" + struct.pack("<III", n, ps, len(caps)))
    blob += cfg.pack()
    blob += np.asarray(l1, "<i2").tobytes() + np.asarray(l2, "<i2").tobytes()
    for a, b in caps:
        blob += np.asarray(a, np.uint8).tobytes() + np.asarray(b, np.uint8).tobytes()
    out = subprocess.run([str(cli)], input=bytes(blob), capture_output=True, check=True).stdout
    res = out[:E.RESULT_LEN]
    m = np.frombuffer(out, "<u2", E.MAP_W * E.MAP_H, E.RESULT_LEN).reshape(E.MAP_H, E.MAP_W)
    off = E.RESULT_LEN + 2 * E.MAP_W * E.MAP_H
    cols = np.frombuffer(out, np.dtype([("min_hi", "<i2"), ("max_lo", "<i2"), ("band", "<u4"), ("total", "<u4")]),
                         E.UI_COLS, off)
    nedges = struct.unpack_from("<I", out, off + 12 * E.UI_COLS)[0]
    return res, m, cols, nedges


def run_py(cfg: E.EyeConfig, caps, ps, l1, l2) -> E.EyeEngine:
    eng = E.EyeEngine(dataclasses.replace(cfg))
    eng.state = E.ST_RUNNING
    for a, b in caps:
        eng.add_capture(a, b, ps, l1, l2)
    return eng


def make_caps(sig: E.CanFdSignal, k: int, seed: int, ps: int = 5000, n: int = 16382, start: str = "sof",
              scale1: E.ChannelScale | None = None, scale2: E.ChannelScale | None = None):
    rng = np.random.default_rng(seed)
    caps, l1, l2 = [], None, None
    for _ in range(k):
        a, b, l1, l2 = E.synth_capture(sig, rng, n=n, sample_ps=ps, start=start, scale1=scale1, scale2=scale2)
        caps.append((a, b))
    return caps, l1, l2


CASES = {
    # name: (signal fields, config fields, sample_ps, start)
    "nominal_clean": ({}, {}, 20000, "sof"),
    "data_ringing_jitter": ({"ring_amp": 0.3, "jitter_ns": 4, "noise_mv": 15}, {"phase": 1}, 5000, "sof"),
    "data_5M_any_edge": ({"data_bps": 5_000_000, "ring_amp": 0.2, "noise_mv": 12},
                         {"phase": 1, "data_bps": 5_000_000}, 5000, "any"),
    "glitches_fail": ({"glitch_prob": 1.0, "noise_mv": 8}, {"phase": 1}, 5000, "sof"),
    "fixed_rising_rect_limits": ({"rate_ppm": 800, "noise_mv": 10},
                                 {"clock": 1, "sync_edge": 1, "mask_shape": 1, "limit_hi_mv": 2300,
                                  "limit_lo_mv": -300, "mask_margin_pct": 30}, 20000, "sof"),
    "classic_1M": ({"nominal_bps": 1_000_000, "data_bps": 0, "noise_mv": 10},
                   {"nominal_bps": 1_000_000, "data_bps": 0, "criterion": 1}, 5000, "any"),
    "wrong_rate": ({"noise_mv": 6}, {"phase": 1, "data_bps": 2_500_000}, 5000, "sof"),
    "rate_off_2pct": ({"rate_ppm": 20000}, {"phase": 1}, 5000, "sof"),
}


@pytest.mark.parametrize("name", list(CASES))
def test_python_matches_c(eye_cli, name):
    sd, cd, ps, start = CASES[name]
    sig = E.CanFdSignal.from_dict(sd)
    cfg = E.EyeConfig.defaults()
    for k, v in cd.items():
        setattr(cfg, k, v)
    assert cfg.check() is None
    caps, l1, l2 = make_caps(sig, 4, seed=zlib.crc32(name.encode()) & 0xFFFF, ps=ps, start=start)
    res_c, map_c, cols_c, ne_c = run_cli(eye_cli, cfg, caps, ps, l1, l2)
    eng = run_py(cfg, caps, ps, l1, l2)
    res_p = eng.result()
    assert E.EyeResult.unpack(res_c) == res_p, name
    assert res_c == res_p.pack()
    assert np.array_equal(map_c.astype(np.int64), eng.map)
    assert np.array_equal(cols_c["min_hi"].astype(np.int64), eng.min_hi)
    assert np.array_equal(cols_c["max_lo"].astype(np.int64), eng.max_lo)
    assert np.array_equal(cols_c["band"].astype(np.int64), eng.band)
    assert np.array_equal(cols_c["total"].astype(np.int64), eng.total)
    assert ne_c == eng.nedges
    # the cases are not trivially equal: everything but the wrong rate folds samples, the glitches hit the mask
    assert (res_p.samples > 0) == (name != "wrong_rate")
    if name == "glitches_fail":
        assert res_p.mask_hits > 0 and res_p.verdict == E.V_FAIL
    if name == "rate_off_2pct":
        assert res_p.warn & E.W_RATE or res_p.wfm_tested == 0


def test_single_ended_matches_c(eye_cli):
    sig = E.CanFdSignal(noise_mv=10)
    for probe in (E.PROBE_CH1, E.PROBE_CH2):
        cfg = E.EyeConfig.defaults(probe)
        cfg.v_min_mv, cfg.v_max_mv = 0, 4000   # the default scale puts 0 V at code 64
        caps, l1, l2 = make_caps(sig, 3, seed=7 + probe, ps=20000)
        res_c, map_c, _, _ = run_cli(eye_cli, cfg, caps, 20000, l1, l2)
        eng = run_py(cfg, caps, 20000, l1, l2)
        assert res_c == eng.result().pack()
        assert np.array_equal(map_c.astype(np.int64), eng.map)
        assert eng.result().wfm_tested == 3


def test_expected_behaviour():
    """What the eye shows for the scenarios (the numbers, not only C = Python)."""
    sig = E.CanFdSignal(noise_mv=8)
    cfg = E.EyeConfig.defaults()
    cfg.phase = E.PHASE_DATA
    caps, l1, l2 = make_caps(sig, 6, seed=3)
    r = run_py(cfg, caps, 5000, l1, l2).result()
    assert r.verdict == E.V_PASS and r.mask_hits == 0 and r.wfm_tested == 6
    assert 1800 <= r.eye_height_mv <= 2100
    assert r.sp_lo_pm < 150 and r.sp_hi_pm > 900 and r.sp_rec_pm == 750
    assert r.spu_x10 == 1000 and r.ui_ps == 500_000

    # glitches at the data sample point: FAIL, the failed waveforms counted
    g = E.CanFdSignal(noise_mv=8, glitch_prob=1.0)
    caps, l1, l2 = make_caps(g, 6, seed=3)
    r = run_py(cfg, caps, 5000, l1, l2).result()
    assert r.verdict == E.V_FAIL and r.mask_hits > 0 and r.wfm_failed >= 1 and r.uis_failed >= 1

    # a wrong data rate folds nothing (no run is on its grid)
    cfg2 = dataclasses.replace(cfg, data_bps=2_500_000)
    caps, l1, l2 = make_caps(sig, 3, seed=5)
    r = run_py(cfg2, caps, 5000, l1, l2).result()
    assert r.wfm_tested == 0 and r.verdict == E.V_NONE

    # a transmitter 0.3 % fast: the recovered clock measures it
    f = E.CanFdSignal(noise_mv=4, rate_ppm=3000)
    caps, l1, l2 = make_caps(f, 4, seed=9, ps=20000)
    r = run_py(E.EyeConfig.defaults(), caps, 20000, l1, l2).result()
    assert 2000 < r.rate_ppm < 4000

    # stop after N waveforms
    cfg3 = dataclasses.replace(cfg, test_waveforms=2)
    eng = run_py(cfg3, make_caps(sig, 4, seed=2)[0], 5000, l1, l2)
    assert eng.state == E.ST_DONE and eng.wfm_tested == 2 and eng.captures == 2


def test_config_wire_and_check():
    c = E.EyeConfig.defaults()
    assert c.check() is None
    b = c.pack()
    assert len(b) == E.CFG_LEN
    assert E.EyeConfig.unpack(b) == c
    assert struct.unpack_from("<I", b, 8)[0] == 500_000
    assert struct.unpack_from("<h", b, 20)[0] == 700
    for probe in (1, 2):
        d = E.EyeConfig.defaults(probe)
        assert d.check() is None and d.band_lo_mv < d.threshold_mv < d.band_hi_mv
    bad = {"nominal_bps": (5000, 8), "data_bps": (400_000, 12), "probe": (3, 17), "sync_edge": (3, 19),
           "band_hi_mv": (500, 26), "v_max_mv": (-900, 30), "sp_data_pm": (990, 34), "mask_corner_pm": (151, 40),
           "mask_margin_pct": (101, 46), "criterion": (2, 52), "flags": (2, 53), "sp_tol_ppm": (50001, 60)}
    for f, (v, off) in bad.items():
        assert dataclasses.replace(c, **{f: v}).check() == off, f
    assert dataclasses.replace(c, sp_nominal_pm=900).check() == 38
    assert dataclasses.replace(c, sp_nominal_pm=900, mask_shape=0).check() is None
    assert dataclasses.replace(c, data_bps=0, phase=1).check() == 16
    r = E.EyeResult(state=1, verdict=2, mask_hits=5, samples=1 << 40, seq=7)
    assert E.EyeResult.unpack(r.pack()) == r
    assert len(r.pack()) == E.RESULT_LEN
    d = r.describe()
    assert d["verdict"] == "FAIL" and d["state"] == "running"


def test_map_wire():
    eng = E.EyeEngine()
    eng.map[5, 10] = 3
    eng.map_max = 3
    hdr, rows = E.unpack_map_rows(E.pack_map_rows(eng, 0, E.MAP_ROWS_MAX))
    assert hdr["nrows"] == E.MAP_ROWS_MAX and rows[5, 10] == 3 and hdr["max"] == 3
    assert len(E.pack_map_rows(eng, 0, E.MAP_ROWS_MAX)) <= 66560
    hdr, cols = E.unpack_col_stats(E.pack_col_stats(eng))
    assert len(cols) == E.UI_COLS and cols["min_hi"][0] == 32767


def test_png_and_demo(tmp_path):
    s = E.demo(tmp_path, captures=3, seed=2)
    assert set(s) == set(E.SCENARIOS)
    for name in E.SCENARIOS:
        png = (tmp_path / f"eye_{name}.png").read_bytes()
        assert png[:8] == b"\x89PNG\r\n\x1a\n"
    assert s["data_2M_glitches_fail"]["verdict"] == "FAIL"
    assert s["data_2M_clean"]["verdict"] == "PASS"


def test_code_lut_matches_firmware_formula():
    # 20 mV per code, 0 V at code 64, 10x probe: code 74 -> 10 codes x 20 mV x 10 = 2000 mV
    lut = E.code_mv_lut(20_000 * 256, 64 * 256, 2)
    assert lut[74] == 2000 and lut[64] == 0 and lut[54] == -2000
    lut = E.code_mv_lut(20_000 * 256, 64 * 256, 0)   # 0.5x
    assert lut[74] == 100
