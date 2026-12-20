"""CAN FD eye (caps bit 30, phase P4): the Python reference against the firmware engine (eye_core.c via eye_cli),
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


def run_cli(cli: Path, cfg: E.EyeConfig, caps: list[tuple[np.ndarray, np.ndarray]], ps: int, l1, l2,
            render: bool = False):
    n = len(caps[0][0])
    blob = bytearray(b"EYE1" + struct.pack("<III", n, ps, len(caps)))
    blob += cfg.pack()
    blob += np.asarray(l1, "<i2").tobytes() + np.asarray(l2, "<i2").tobytes()
    for a, b in caps:
        blob += np.asarray(a, np.uint8).tobytes() + np.asarray(b, np.uint8).tobytes()
    out = subprocess.run([str(cli)] + (["render"] if render else []), input=bytes(blob), capture_output=True,
                         check=True).stdout
    res = out[:E.RESULT_LEN]
    m = np.frombuffer(out, "<u2", E.MAP_W * E.MAP_H, E.RESULT_LEN).reshape(E.MAP_H, E.MAP_W)
    off = E.RESULT_LEN + 2 * E.MAP_W * E.MAP_H
    cols = np.frombuffer(out, np.dtype([("min_hi", "<i2"), ("max_lo", "<i2"), ("band", "<u4"), ("total", "<u4")]),
                         E.UI_COLS, off)
    nedges = struct.unpack_from("<I", out, off + 12 * E.UI_COLS)[0]
    if render:
        off += 12 * E.UI_COLS + 4
        fb = np.frombuffer(out, "<u2", E.PANEL_W * E.PANEL_H, off).reshape(E.PANEL_H, E.PANEL_W)
        pal = np.frombuffer(out, "<u2", 256, off + 2 * E.PANEL_W * E.PANEL_H)
        return res, m, cols, nedges, fb, pal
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
           "mask_margin_pct": (101, 46), "criterion": (2, 52), "flags": (0x40, 53), "sp_tol_ppm": (50001, 60)}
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


# --- canfd-render: Graded / Classic -------------------------------------------------------------------------------------

RENDER_CASES = ["data_ringing_jitter", "data_5M_any_edge", "glitches_fail", "nominal_clean"]


def _case(name: str, display: int):
    sd, cd, ps, start = CASES[name]
    sig = E.CanFdSignal.from_dict(sd)
    cfg = E.EyeConfig.defaults()
    for k, v in cd.items():
        setattr(cfg, k, v)
    cfg.display = display
    caps, l1, l2 = make_caps(sig, 3, seed=zlib.crc32(name.encode()) & 0xFFFF, ps=ps, start=start)
    return cfg, caps, ps, l1, l2


@pytest.mark.parametrize("display", [0, E.DISP_SHARP, E.DISP_CLASSIC, E.DISP_LINES, E.PAL_TEAL | E.DISP_LINEAR,
                                     E.PAL_GREEN | E.DISP_LINES | E.DISP_SHARP])
@pytest.mark.parametrize("name", RENDER_CASES)
def test_render_modes_match_c(eye_cli, name, display):
    """Map (lines or dots), counters and, for Graded, every pixel eye_render paints: Python = C."""
    cfg, caps, ps, l1, l2 = _case(name, display)
    res_c, map_c, _, _, fb, pal = run_cli(eye_cli, cfg, caps, ps, l1, l2, render=True)
    eng = run_py(cfg, caps, ps, l1, l2)
    assert res_c == eng.result().pack()
    assert np.array_equal(map_c.astype(np.int64), eng.map)
    assert np.array_equal(pal[:E.LEVELS + 1].astype(np.int64), E.palette565(display)[:E.LEVELS + 1])
    if not display & E.DISP_CLASSIC:
        c565, painted = E.graded_565(eng.map, cfg, eng.mask_hits, eng.map_max)
        want = np.where(painted, c565, 1)
        want = np.repeat(np.repeat(want, 2, 0), 2, 1)
        assert np.array_equal(fb.astype(np.int64), want)


@pytest.mark.parametrize("name", list(CASES))
def test_results_identical_graded_classic(name):
    """The render mode and the trace style change the map only: every result field but map_max, the column statistics
    and the counters are the same with Classic, Graded dots and Graded lines; Graded dots light exactly the cells of
    measured samples (the Classic map, no drawn cell); every dot cell is lit by the lines too."""
    cfg, caps, ps, l1, l2 = _case(name, 0)
    d = run_py(cfg, caps, ps, l1, l2)
    g = run_py(dataclasses.replace(cfg, display=E.DISP_LINES), caps, ps, l1, l2)
    c = run_py(dataclasses.replace(cfg, display=E.DISP_CLASSIC), caps, ps, l1, l2)
    cl = run_py(dataclasses.replace(cfg, display=E.DISP_CLASSIC | E.DISP_LINES), caps, ps, l1, l2)
    assert np.array_equal(d.map, c.map) and np.array_equal(cl.map, c.map)
    assert d.result() == c.result()
    rg, rc = g.result(), c.result()
    assert dataclasses.replace(rg, map_max=0) == dataclasses.replace(rc, map_max=0)
    for f in ("min_hi", "max_lo", "band", "total"):
        assert np.array_equal(getattr(g, f), getattr(c, f))
    assert np.all(g.map[c.map > 0] > 0)
    if rg.samples:
        assert (g.map > 0).sum() > (c.map > 0).sum()


def test_line_cells_exact():
    # horizontal, vertical, diagonal, steep with rounding; the first cell excluded, clipping
    f = E.line_cells(np.array([10, 10, 10, 10]), np.array([5, 5, 5, 5]), np.array([3, 0, 2, 1]), np.array([0, -2, 2, 3]))
    cells = [(int(i) // E.MAP_W, int(i) % E.MAP_W) for i in f]
    assert cells == [(5, 11), (5, 12), (5, 13), (4, 10), (3, 10), (6, 11), (7, 12), (6, 10), (7, 11), (8, 11)]
    assert len(E.line_cells(np.array([-5]), np.array([0]), np.array([3]), np.array([0]))) == 0
    assert len(E.line_cells(np.array([0]), np.array([0]), np.array([0]), np.array([0]))) == 0


def test_palettes_and_levels():
    for d in range(3):
        pal = E.palette565(d)
        rgb = E.rgb565_to_rgb(pal[1:E.LEVELS + 1]).astype(int)
        val = rgb.max(1)
        assert np.all(np.diff(val) >= 0) and val[0] < 45 and E.HIT_565 not in pal[1:E.LEVELS + 1]
        if d:
            luma = rgb @ np.array([299, 587, 114])
            assert np.all(np.diff(luma) >= 0)
    assert len(E.palette565(0, 128)) == 256 and E.palette565(0, 128)[128] != 0
    assert int(E.log2_q8(2)) == 256 and int(E.log2_q8(65536)) == 4096 and int(E.log2_q8(3)) == 406
    top = int(E.log2_q8(1001)) - 256
    lv = E.level(np.arange(0, 2000), top)
    assert lv[0] == 0 and lv[1] == 1 and lv[1000] == E.LEVELS and lv[1999] == E.LEVELS
    assert np.all(np.diff(lv[1:]) >= 0)
    # the 99.5th percentile: one hot cell does not set the scale
    m = np.zeros((E.MAP_H, E.MAP_W), np.int64)
    m[0, :300] = 10
    m[5, 5] = 60000
    t = E.norm_top(m, 60000)
    assert int(E.log2_q8(11)) - 256 <= t < int(E.log2_q8(11)) - 256 + 32


def test_display_cfg_wire_and_merge():
    c = E.EyeConfig.defaults()
    assert c.display == E.DISP_NOGUIDES and c.pack()[62] == 0x20   # ui-restyle v6: the guides are off by default
    c.display = E.PAL_TEAL | E.DISP_CLASSIC
    b = c.pack()
    assert b[62] == 0x12 and b[63] == 0 and E.EyeConfig.unpack(b).display == 0x12
    assert dataclasses.replace(c, display=3).check() == 62
    assert dataclasses.replace(c, display=E.DISP_NOGUIDES).check() is None
    assert dataclasses.replace(c, display=E.DISP_LINES).check() is None
    assert dataclasses.replace(c, display=0x80).check() == 62
    cur = E.EyeConfig.defaults()
    req = dataclasses.replace(cur, display=E.PAL_GREEN, mask=E.M_PERSIST)
    n, eff, bad = E.merge_cfg(cur, req)
    assert bad is None and n.display == E.PAL_GREEN and eff == 0
    n, eff, bad = E.merge_cfg(cur, dataclasses.replace(req, display=E.DISP_CLASSIC))
    assert eff == 0                       # Classic and Graded dots fold the same map
    _, eff, _ = E.merge_cfg(cur, dataclasses.replace(req, display=E.DISP_LINES))
    assert eff == E.E_MAP_CLEARED
    # an old host (no byte 62) reads the default
    assert E.EyeConfig.unpack(E.EyeConfig.defaults().pack()[:62]).display == 0
    d = n.describe()["display"]
    assert d["render"] == "classic"


def test_no_edges_only_when_it_lasts():
    sig = E.CanFdSignal(noise_mv=6)
    cfg = E.EyeConfig.defaults()
    cfg.phase = E.PHASE_DATA
    caps, l1, l2 = make_caps(sig, 1, seed=3)
    eng = E.EyeEngine(cfg)
    eng.state = E.ST_RUNNING
    flat = np.full(4000, 128, np.uint8)
    eng.add_capture(flat, flat, 5000, l1, l2)
    assert eng.warn & E.W_NO_EDGES
    eng.add_capture(*caps[0], 5000, l1, l2)
    assert eng.wfm_tested == 1 and not eng.warn & E.W_NO_EDGES
    for _ in range(E.NOEDGE_CAPS - 1):
        eng.add_capture(flat, flat, 5000, l1, l2)
        assert not eng.warn & E.W_NO_EDGES
    eng.add_capture(flat, flat, 5000, l1, l2)
    assert eng.warn & E.W_NO_EDGES


def test_panel_and_compare_png(tmp_path):
    cfg, caps, ps, l1, l2 = _case("glitches_fail", 0)
    eng = run_py(cfg, caps, ps, l1, l2)
    img, texts = E.panel_rgb(eng.map, cfg, eng.result())
    assert img.shape == (E.PANEL_H, E.PANEL_W, 3)
    assert any(t[3].startswith("Dom 0.90V") for t in texts) and any(t[3] == "SP 75%" for t in texts)
    # fw 0.4.16: the ISO Fixed mask is named as such (not a user mask), 0.5 .. 0.9 V
    assert any(t[3].startswith("Mask 0.50-0.90V ISO") for t in texts)
    # the mask has hits: magenta cells inside it
    assert np.any(np.all(img == E.rgb565_to_rgb(E.HIT_565), -1))
    png = E.render_panel_png([("graded", eng.map, cfg, eng.result(), 32),
                              ("classic", eng.map, dataclasses.replace(cfg, display=E.DISP_CLASSIC), eng.result(), 32)])
    assert png[:8] == b"\x89PNG\r\n\x1a\n"
    assert E.render_png(eng.map, cfg, eng.result())[:4] == b"\x89PNG"


def test_guides_toggle_and_follow_settings():
    """Guides (CFG 62 bit 5 off) are independent of render and palette; they move with the configured values."""
    cfg = dataclasses.replace(E.EyeConfig.defaults(), display=0)        # guides on (the defaults have them off since ui-restyle v6)
    assert E.EyeConfig.defaults().display & E.DISP_NOGUIDES
    m = np.zeros((E.MAP_H, E.MAP_W), np.int64)
    img_on, t_on = E.panel_rgb(m, cfg)
    img_off, t_off = E.panel_rgb(m, dataclasses.replace(cfg, display=E.DISP_NOGUIDES))
    assert not any(t.startswith("Th ") for *_, t in t_off) and any(t.startswith("Th ") for *_, t in t_on)
    assert (img_on != img_off).any()
    moved = dataclasses.replace(cfg, threshold_mv=cfg.threshold_mv + 200)
    _, t_mv = E.panel_rgb(m, moved)
    y0 = next(y for _, y, _, t in t_on if t.startswith("Th "))
    y1 = next(y for _, y, _, t in t_mv if t.startswith("Th "))
    assert y1 < y0
    assert E.display_describe(E.DISP_NOGUIDES | E.PAL_TEAL) == {"render": "graded", "palette": "teal",
                                                                "intensity": "log", "interp": "glow", "glow": True,
                                                                "guides": False}


def test_guide_labels_pushed_apart_and_sp_broken_at_mask():
    cfg = dataclasses.replace(E.EyeConfig.defaults(), display=0)   # guides on
    cfg.band_hi_mv, cfg.threshold_mv, cfg.band_lo_mv = cfg.threshold_mv + 40, cfg.threshold_mv, cfg.threshold_mv - 40
    _, texts = E.panel_rgb(np.zeros((E.MAP_H, E.MAP_W), np.int64), cfg)
    ys = sorted(y for _, y, _, t in texts if t.split()[0] in ("Dom", "Th", "Rec"))
    assert len(ys) == 3 and ys[1] - ys[0] >= 14 and ys[2] - ys[1] >= 14
    img, _ = E.panel_rgb(np.zeros((E.MAP_H, E.MAP_W), np.int64), dataclasses.replace(E.EyeConfig.defaults(), display=0))
    x = E._px_x(E.EyeConfig.defaults().sp_pm())
    lo = E.guide_labels(E.EyeConfig.defaults())
    mlo = next(v for k, v, _ in lo if k == "mask")
    ymid = E._px_y(E.EyeConfig.defaults(), mlo) - 4
    sp = E._c24(0x285A5A)
    assert not (img[ymid - 3:ymid + 3, x] == sp).all(-1).any()   # no SP dots inside the mask
    assert (img[2:10, x] == sp).all(-1).any()


def test_label_stack_as_ui_eye_label_ys():
    # the same cases as host_tests/test_ui.c (screen y, top 49, bottom 390)
    cases = [((200, 216, 232), (186, 202, 218, 232)), ((200, 205, 210), (186, 200, 214, 228)),
             ((370, 380, 385), (356, 370, 384, 342)), ((232, 216, 200), (218, 202, 186, 232)),
             ((50, 52, 54), (52, 66, 80, 94))]
    for lines, want in cases:
        assert tuple(E.label_ys(list(lines), True, 49, 390)) == want
    assert len(E.label_ys([200, 216, 232], False, 49, 390)) == 3


@pytest.mark.parametrize("bps", [2_000_000, 5_000_000, 8_000_000])
def test_right_margin_labels_clear_of_traces(bps):
    """The level and mask labels sit in the right margin (the next bit's middle): no lit cell under them, no overlap
    with each other or the SP / UI labels (7 px per character: font_2 measures "Mask 0.40-1.00V" 93 px, "Dom 0.90V" 60)."""
    sig = E.CanFdSignal.from_dict({"data_bps": bps, "noise_mv": 10, "jitter_ns": 1})
    cfg = E.EyeConfig.defaults()
    cfg.display = 0                                   # guides on: the labels under test are guides (off in the defaults since ui-restyle v6)
    cfg.phase, cfg.data_bps = E.PHASE_DATA, bps
    ps = E.suggest_sample_ps(cfg)
    rng = np.random.default_rng(1)
    eng = E.EyeEngine(cfg)
    eng.state = E.ST_RUNNING
    for _ in range(20):
        a, b, l1, l2 = E.synth_capture(sig, rng, sample_ps=ps)
        eng.add_capture(a, b, ps, l1, l2)
    _, texts = E.panel_rgb(eng.map, cfg, eng.result())
    lit = np.repeat(np.repeat(E.glow(eng.map) > 0, 2, 0), 2, 1)
    boxes = []
    for x, y, _, t in texts:
        if t == "1" or t.endswith(" hits"):
            continue
        w = 7 * len(t.removesuffix("|r"))
        x0 = x - w if t.endswith("|r") else x
        boxes.append((x0, y, x0 + w, y + 14, t))
    right = [b for b in boxes if b[4].endswith("|r")]
    assert any(b[4].startswith("Mask ") for b in right)
    for x0, y0, x1, y1, t in right:
        if t.startswith("Mask ") and bps == 8_000_000:
            # fw 0.4.16: "Mask 0.50-0.90V ISO" is 133 px wide; at 8 Mb/s the tail of the slow falling edge (the glow) reaches
            # its first 14 columns (known, documented in plan section 21): the text stays over a few dim cells, no more
            assert int(lit[y0:y1, x0:x1].any(0).sum()) <= 16, t
            continue
        assert not lit[y0:y1, x0:x1].any(), t
    for i, a in enumerate(boxes):
        for b in boxes[i + 1:]:
            assert a[2] <= b[0] or b[2] <= a[0] or a[3] <= b[1] or b[3] <= a[1], (a[4], b[4])


def test_glow_lights_only_around_measured_samples():
    """Glow (the default, kernel k of docs/plans/glow-ab since fw 0.4.10) is display only: the map is the Classic / Dots map
    (no cell between samples), the painted cells are those where the kernel H [1 6 1] x V [1 2 1] / 32, rounded to nearest,
    is not 0 (a measured cell is at least 1), always within one cell of a measured cell; results are those of Dots."""
    cfg, caps, ps, l1, l2 = _case(list(CASES)[0], 0)
    g = run_py(cfg, caps, ps, l1, l2)
    d = run_py(dataclasses.replace(cfg, display=E.DISP_SHARP), caps, ps, l1, l2)
    assert np.array_equal(g.map, d.map) and g.result() == d.result()
    _, painted = E.graded_565(g.map, dataclasses.replace(cfg, mask_shape=E.MASK_OFF), 0, g.map_max)
    m = g.map.astype(np.int64)
    pad = np.pad(m, 1)
    ref = np.zeros_like(m)
    for dr, wv in enumerate((1, 2, 1)):
        for dc, wh in enumerate((1, 6, 1)):
            ref += wv * wh * pad[dr:dr + E.MAP_H, dc:dc + E.MAP_W]
    ref = (ref + 16) // 32
    ref = np.where(m > 0, np.maximum(ref, 1), ref)
    assert np.array_equal(E.glow(m), ref)
    assert np.array_equal(painted, ref > 0)
    assert painted[m > 0].all()
    p = np.pad(m > 0, 1)
    near = np.zeros_like(m, bool)
    for dr in range(3):
        for dc in range(3):
            near |= p[dr:dr + E.MAP_H, dc:dc + E.MAP_W]
    assert not (painted & ~near).any()
    # the old [1 2 1] x [1 2 1] / 16 rounded up lit every neighbour; the new rounding leaves faint-tail cells dark
    assert painted.sum() < near.sum()
    assert E.interp_name(0) == "glow" and E.interp_name(E.DISP_SHARP) == "dots"
    assert E.interp_name(E.INTERP_BITS["lines"]) == "lines"


# --- canfd-render auto setup: the bus levels -----------------------------------------------------------------------------

RATE_TAIL = 8 + 20 * len(E.RATE_STD)   # eye_cli's tail after auto_caps: rate_caps, total, n1 / nfit / sk / u64 sd per rate


def run_cli_auto(cli: Path, cfg: E.EyeConfig, caps, ps: int, l1, l2, hand: bool = False):
    """eye_cli with CFG byte 63 as the starting status (and ``hand``: data_bps set by hand); also the final CFG and the
    auto fields (the output's tail), the last item the data-rate estimate as eye_cli prints it."""
    n = len(caps[0][0])
    blob = bytearray(b"EYE1" + struct.pack("<III", n, ps, len(caps)))
    blob += cfg.pack()
    blob += np.asarray(l1, "<i2").tobytes() + np.asarray(l2, "<i2").tobytes()
    for a, b in caps:
        blob += np.asarray(a, np.uint8).tobytes() + np.asarray(b, np.uint8).tobytes()
    out = subprocess.run([str(cli)] + (["hand"] if hand else []), input=bytes(blob), capture_output=True,
                         check=True).stdout
    rt = out[-RATE_TAIL:]
    tail = out[-(RATE_TAIL + E.CFG_LEN + 6):-RATE_TAIL]
    m = np.frombuffer(out, "<u2", E.MAP_W * E.MAP_H, E.RESULT_LEN).reshape(E.MAP_H, E.MAP_W)
    rate_caps, total = struct.unpack_from("<II", rt)
    per = [struct.unpack_from("<IIIQ", rt, 8 + 20 * i) for i in range(len(E.RATE_STD))]
    rate = (rate_caps, total, [p[0] for p in per], [p[1] for p in per], [p[2] for p in per], [p[3] for p in per])
    return out[:E.RESULT_LEN], m, tail[:E.CFG_LEN], tail[E.CFG_LEN], tail[E.CFG_LEN + 1], \
        struct.unpack_from("<I", tail, E.CFG_LEN + 2)[0], rate


def rate_of(eng: E.EyeEngine):
    a = eng.rate
    return (eng.rate_caps, a.total, a.n1, a.nfit, a.sk, a.sd)


AUTO_CASES = {
    # name: (signal fields, config fields, probe, sample_ps, captures)
    "diff_strong_bus": ({"dominant_v": 2.4, "noise_mv": 12}, {}, E.PROBE_DIFF, 20000, 3),
    "diff_weak_bus_wrong_thr": ({"dominant_v": 1.0, "noise_mv": 6}, {"threshold_mv": 1200, "band_lo_mv": 1100,
                                                                    "band_hi_mv": 1300}, E.PROBE_DIFF, 20000, 3),
    "diff_ringing": ({"ring_amp": 0.3, "noise_mv": 15}, {"phase": 1}, E.PROBE_DIFF, 5000, 2),
    # fw 0.4.11: dominant rails of the bench (2.3 V both ends terminated, 2.97 V one termination off, 4.0 V): the range follows
    "diff_dom_2v3": ({"dominant_v": 2.3, "ring_amp": 0.1, "noise_mv": 12}, {}, E.PROBE_DIFF, 20000, 3),
    "diff_dom_3v0_one_term": ({"dominant_v": 2.97, "recessive_v": 0.13, "ring_amp": 0.1, "noise_mv": 12}, {}, E.PROBE_DIFF,
                              20000, 3),
    "diff_dom_4v0": ({"dominant_v": 4.0, "common_mode_v": 2.0, "ring_amp": 0.2, "noise_mv": 12}, {}, E.PROBE_DIFF, 20000, 3),
    "diff_range_by_hand": ({"dominant_v": 2.97, "recessive_v": 0.13, "ring_amp": 0.1, "noise_mv": 12},
                           {"flags": E.FLAG_RANGE_HAND, "v_min_mv": -500, "v_max_mv": 3200}, E.PROBE_DIFF, 20000, 3),
    "ch1_canh": ({"noise_mv": 10}, {}, E.PROBE_CH1, 20000, 2),
    "ch2_canl": ({"noise_mv": 10}, {}, E.PROBE_CH2, 20000, 2),
}


@pytest.mark.parametrize("mode", ["rel", "iso"])
@pytest.mark.parametrize("name", list(AUTO_CASES))
def test_auto_setup_matches_c(eye_cli, name, mode):
    """Measuring from CFG byte 63 = PRESET | MEASURING: levels, trigger code, status, result and map, Python = C. fw 0.4.16: the
    cases that check that the mask follows the levels run in Auto-Track (REL: the 0.4.7 .. 0.4.15 behaviour, kept as the reference
    mode); in ISO Fixed (the default) the same bus leaves the mask where the standard puts it."""
    sd, cd, probe, ps, k = AUTO_CASES[name]
    cfg = E.EyeConfig.defaults(probe)
    if probe != E.PROBE_DIFF:
        cfg.v_min_mv, cfg.v_max_mv = 0, 4000
    for key, v in cd.items():
        setattr(cfg, key, v)
    if mode == "rel":
        cfg.flags |= E.FLAG_MASK_REL
        cfg.mask_defaults(True)
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    assert cfg.check() is None
    caps, l1, l2 = make_caps(E.CanFdSignal.from_dict(sd), k, seed=zlib.crc32(name.encode()) & 0xFFFF, ps=ps)
    res_c, map_c, cfg_c, code_c, new_c, caps_c, rate_c = run_cli_auto(eye_cli, cfg, caps, ps, l1, l2)
    eng = run_py(cfg, caps, ps, l1, l2)
    assert cfg_c[8:] == eng.cfg.pack()[8:], (name, E.EyeConfig.unpack(cfg_c), eng.cfg)
    assert (code_c, new_c, caps_c) == (eng.auto_trig_code, eng.auto_trig_new, eng.auto_caps)
    assert rate_c == rate_of(eng)
    assert res_c == eng.result().pack()
    assert np.array_equal(map_c.astype(np.int64), eng.map)
    st = eng.cfg.auto_status
    assert st & E.AUTO_LEVELS and st & E.AUTO_TRIGGER, (name, st)   # (MEASURING: the data rate is next, P3)
    assert eng.result().wfm_tested >= 1
    sig = E.CanFdSignal.from_dict(sd)
    if probe == E.PROBE_DIFF:
        # the threshold near the middle of recessive and dominant (the front end and noise move the peaks a little)
        # (the high rails of the bench cases sit near the front end's range: the measured level is a little low)
        tol = 130 if name in ("diff_dom_3v0_one_term", "diff_dom_4v0", "diff_range_by_hand") else 80
        assert abs(eng.cfg.threshold_mv - 500 * (sig.dominant_v + sig.recessive_v)) < tol, eng.cfg.threshold_mv
        assert abs(eng.cfg.hysteresis_mv - 100 * (sig.dominant_v - sig.recessive_v)) < 25
    if probe == E.PROBE_DIFF and name.startswith("diff_dom") or name == "diff_range_by_hand":
        hi, lo = int(sig.dominant_v * 1000), int(sig.recessive_v * 1000)
        if name == "diff_range_by_hand":
            assert (eng.cfg.v_min_mv, eng.cfg.v_max_mv) == (-500, 3200) and eng.cfg.flags & E.FLAG_RANGE_HAND
        else:
            # the dominant rail has room above it (half a swing, 300 mV at least), the range does not move the threshold or mask
            room = max(0.35 * (hi - lo), 300)   # (half a swing of the measured levels; a rail near the ADC's range reads a little low)
            assert eng.cfg.v_max_mv >= hi + room and eng.cfg.v_min_mv <= lo - room
            assert not eng.cfg.flags & E.FLAG_RANGE_HAND
        if mode == "rel":
            assert abs(eng.cfg.mask_vc_mv - eng.cfg.threshold_mv) <= 1
        else:
            assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == (E.ISO_VC_MV, E.ISO_HH_MV)   # nothing moves the ISO mask
    if name == "diff_weak_bus_wrong_thr":
        # without it the threshold above the dominant level finds no edges: nothing folds
        off = run_py(dataclasses.replace(cfg, auto_status=0), caps, ps, l1, l2).result()
        assert off.wfm_tested == 0 and off.warn & E.W_NO_EDGES


def test_auto_setup_no_signal_matches_c(eye_cli):
    """An idle bus: NO_SIGNAL after 8 captures, measuring ends after 64, the levels stay; Python = C."""
    cfg = E.EyeConfig.defaults()
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    lut = E.code_mv_lut(5120, 128 << 8)
    idle = (np.full(4000, 128, np.uint8), np.full(4000, 128, np.uint8))
    for k, want in ((7, E.AUTO_PRESET | E.AUTO_MEASURING), (8, E.AUTO_PRESET | E.AUTO_MEASURING | E.AUTO_NO_SIGNAL),
                    (64, E.AUTO_PRESET | E.AUTO_NO_SIGNAL)):
        _, _, cfg_c, _, new_c, caps_c, _ = run_cli_auto(eye_cli, cfg, [idle] * k, 5000, lut, lut)
        eng = run_py(cfg, [idle] * k, 5000, lut, lut)
        assert cfg_c[63] == eng.cfg.auto_status == want
        assert caps_c == eng.auto_caps == k and new_c == eng.auto_trig_new == 0
        assert eng.cfg.threshold_mv == 700


def test_two_levels_and_auto_levels():
    """The pure functions on the values test_eye.c checks in C."""
    h = np.zeros(E.AUTO_BINS, np.int64)
    h[100], h[200] = 100, 50
    assert E.two_levels(h, E.AUTO_BINS, 19) == (1608, 3208)
    h[99], h[101] = 50, 0
    h[102] = 100
    assert E.two_levels(h, E.AUTO_BINS, 19)[0] == 1618
    for peaks in ({100: 100}, {100: 30, 200: 30}, {100: 100, 110: 100}, {100: 1000, 200: 20}):
        h = np.zeros(E.AUTO_BINS, np.int64)
        for i, v in peaks.items():
            h[i] = v
        assert E.two_levels(h, E.AUTO_BINS, 19) is None, peaks
    h = np.zeros(E.AUTO_BINS, np.int64)
    h[100:201] = 10
    assert E.two_levels(h, E.AUTO_BINS, 19) is None          # one broad level: no valley
    c = E.EyeConfig.defaults()
    iso = E.auto_levels(c, 0, 2000)[1]                       # fw 0.4.16: ISO Fixed (the default) never moves the mask
    assert (iso.mask_vc_mv, iso.mask_hh_mv) == (700, 200) and E.auto_levels(c, 100, 2300)[1].mask_vc_mv == 700
    assert E.auto_levels(c, 0, 800)[0] == E.AUTO_LEVELS | E.AUTO_MASK_WARN    # 0.5 .. 0.9 V is not clear of a 0 .. 0.8 V swing
    assert E.auto_levels(c, 0, 2000)[0] == E.AUTO_LEVELS
    c.flags |= E.FLAG_MASK_REL                                # Auto-Track: the reference mode, as before 0.4.16
    c.mask_defaults(True)
    st, n = E.auto_levels(c, 0, 2000)
    assert st == E.AUTO_LEVELS
    assert (n.threshold_mv, n.hysteresis_mv, n.band_lo_mv, n.band_hi_mv, n.v_min_mv, n.v_max_mv) == \
        (1000, 200, 800, 1200, -1000, 3000)
    assert (n.mask_vc_mv, n.mask_hh_mv) == (1000, 300)       # fw 0.4.7: a mask nobody set follows the levels
    st, n = E.auto_levels(c, 100, 2300)                      # the 8 Mb/s bench bus: mask 870 .. 1530 mV
    assert st == E.AUTO_LEVELS and (n.threshold_mv, n.mask_vc_mv, n.mask_hh_mv) == (1200, 1200, 330)
    st, n = E.auto_levels(c, 0, 800)
    assert st == E.AUTO_LEVELS and (n.mask_vc_mv, n.mask_hh_mv) == (400, 120)
    assert E.auto_levels(c, 0, 40)[1].mask_hh_mv == 10
    c.flags |= E.FLAG_MASK_HAND                              # set by hand: kept, and only checked
    st, n = E.auto_levels(c, 0, 2000)
    assert st == E.AUTO_LEVELS and (n.mask_vc_mv, n.mask_hh_mv) == (700, 300)
    st, n = E.auto_levels(c, 0, 800)
    assert st == E.AUTO_LEVELS | E.AUTO_MASK_WARN and (n.threshold_mv, n.hysteresis_mv, n.v_min_mv, n.v_max_mv) == \
        (400, 80, -400, 1200)
    c.flags &= ~E.FLAG_MASK_HAND
    assert E.auto_levels(c, 100, 100) == (0, None)
    st, n = E.auto_levels(c, 37, 1290)
    assert (n.threshold_mv, n.hysteresis_mv, n.v_min_mv, n.v_max_mv) == (664, 125, -600, 2000)
    assert E.auto_levels(c, 0, 100)[1].hysteresis_mv == 20
    # fw 0.4.11: range half a swing (300 mV at least) beyond each level; kept when set by hand; no part in threshold / mask
    for lo, hi, want in ((0, 2300, (-1200, 3500)), (130, 2970, (-1300, 4400)), (0, 4000, (-2000, 6000)), (0, 200, (-300, 500)),
                         (2810, 4310, (2000, 5100))):
        st, n = E.auto_levels(c, lo, hi)
        assert st & E.AUTO_LEVELS and (n.v_min_mv, n.v_max_mv) == want, (lo, hi)
    c.flags |= E.FLAG_RANGE_HAND
    c.v_min_mv, c.v_max_mv = -500, 3000
    st2, n2 = E.auto_levels(c, 130, 2970)
    c.flags &= ~E.FLAG_RANGE_HAND
    c.v_min_mv, c.v_max_mv = -1000, 3000
    st1, n1 = E.auto_levels(c, 130, 2970)
    assert st1 == st2 and (n2.v_min_mv, n2.v_max_mv) == (-500, 3000)
    assert dataclasses.replace(n2, v_min_mv=0, v_max_mv=0, flags=0) == dataclasses.replace(n1, v_min_mv=0, v_max_mv=0, flags=0)


def test_range_hand_mark_merges_like_c():
    """fw 0.4.11: a range moved off the probe's defaults is by hand (Auto setup keeps it); the same values keep the mark, the
    defaults (also the setup page's probe step) and DEFAULTS give it back to Auto setup."""
    cur = E.EyeConfig.defaults()
    req = dataclasses.replace(cur, v_min_mv=-1300, v_max_mv=4400, mask=E.M_RANGE)
    n, _, _ = E.merge_cfg(cur, req)
    assert n.flags & E.FLAG_RANGE_HAND
    cur = n
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RANGE))
    assert n.flags & E.FLAG_RANGE_HAND
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(E.EyeConfig.defaults(), mask=E.M_RANGE))
    assert not n.flags & E.FLAG_RANGE_HAND
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_SAMPLE_POINT, sp_data_pm=700))
    assert n.flags & E.FLAG_RANGE_HAND
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_DEFAULTS))
    assert n.flags == 0
    c = E.EyeConfig.defaults()
    c.v_min_mv, c.v_max_mv = -1300, 4400
    ch1 = E.EyeConfig.defaults(E.PROBE_CH1)
    n, _, _ = E.merge_cfg(c, dataclasses.replace(ch1, mask=E.M_PROBE | E.M_LEVELS | E.M_RANGE | E.M_MASK))
    assert not n.flags & E.FLAG_RANGE_HAND


def test_auto_setup_cfg_merge_and_wire():
    """flags split (bit 0 CRITERION, bit 1 PERSIST), the status kept apart from requests, cancel by hand."""
    cur = E.EyeConfig.defaults()
    cur.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING | E.AUTO_NO_SIGNAL
    req = dataclasses.replace(cur, auto_status=0x7F, mask=E.M_PERSIST)
    n, eff, bad = E.merge_cfg(cur, req)
    assert bad is None and eff == 0 and n.auto_status == cur.auto_status
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_LEVELS))
    assert n.auto_status == E.AUTO_PRESET | E.AUTO_CANCELLED
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_DEFAULTS))
    assert n.auto_status == E.AUTO_PRESET | E.AUTO_CANCELLED
    cur.auto_status = E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_MASK_WARN | E.AUTO_TRIGGER
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_RANGE))
    assert n.auto_status == E.AUTO_PRESET | E.AUTO_TRIGGER
    cur.flags = E.FLAG_STOP_ON_FAIL
    n, eff, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_PERSIST, flags=E.FLAG_AUTO_OFF))
    assert n.flags == E.FLAG_STOP_ON_FAIL | E.FLAG_AUTO_OFF and eff == 0
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_CRITERION, flags=E.FLAG_AUTO_OFF))
    assert n.flags == 0
    assert E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_PERSIST, flags=0x40)) == (None, 0, 53)
    assert E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_MASK, flags=0x40))[2] is None
    c = E.EyeConfig.defaults()
    c.flags, c.auto_status = E.FLAG_AUTO_OFF, E.AUTO_PRESET | E.AUTO_LEVELS
    b = c.pack()
    assert b[53] == 2 and b[63] == 5 and E.EyeConfig.unpack(b) == c
    d = c.describe()
    assert d["auto_setup"] == "off" and d["auto_status"]["bits"] == ["preset", "levels"]
    c.flags = 0x40
    assert c.check() == 53


# --- canfd-render auto setup P3: the data rate from the edge intervals --------------------------------------------------

RATE_CASES = {
    # name: (signal fields, config fields, rate_hand, captures, wanted data_bps, wanted status flags, wanted why)
    "bus_8M_scope_2M": ({"data_bps": 8_000_000, "ring_amp": 0.3, "jitter_ns": 4, "noise_mv": 15}, {}, False, 4,
                        8_000_000, 0, E.RATE_WHY_NONE),
    "bus_5M_scope_2M": ({"data_bps": 5_000_000, "noise_mv": 12}, {}, False, 4, 5_000_000, 0, E.RATE_WHY_NONE),
    "bus_2M_scope_8M": ({"data_bps": 2_000_000}, {"data_bps": 8_000_000}, False, 4, 2_000_000, 0, E.RATE_WHY_NONE),
    "bus_1M_nominal_250k": ({"nominal_bps": 250_000, "data_bps": 1_000_000}, {"nominal_bps": 250_000}, False, 10,
                            1_000_000, 0, E.RATE_WHY_NONE),
    "bus_4M_hand_matches": ({"data_bps": 4_000_000}, {"data_bps": 4_000_000}, True, 4, 4_000_000, 0, E.RATE_WHY_NONE),
    "bus_8M_hand_2M_kept": ({"data_bps": 8_000_000}, {}, True, 4, 2_000_000, E.AUTO_RATE_FAIL, E.RATE_WHY_HAND),
    "bus_3M_no_standard": ({"data_bps": 3_000_000}, {}, False, 14, 2_000_000, E.AUTO_RATE_FAIL, E.RATE_WHY_SNAP),
    "bus_8M_6pct_fast": ({"data_bps": 8_000_000, "rate_ppm": 60000}, {}, False, 2, 2_000_000, E.AUTO_RATE_FAIL,
                         E.RATE_WHY_SNAP),
}


@pytest.mark.parametrize("name", list(RATE_CASES))
def test_auto_rate_matches_c(eye_cli, name):
    """Levels, then the data rate (MEASURING with LEVELS): config, estimate sums, result and map, Python = C; the rate
    found replaces a wrong one (the map and counters start again), a hand-set one is kept."""
    sd, cd, hand, k, want_bps, want_flag, want_why = RATE_CASES[name]
    cfg = E.EyeConfig.defaults()
    for key, v in cd.items():
        setattr(cfg, key, v)
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    cfg.rate_hand = int(hand)
    assert cfg.check() is None
    caps, l1, l2 = make_caps(E.CanFdSignal.from_dict(sd), k, seed=zlib.crc32(name.encode()) & 0xFFFF, ps=5000,
                             start="any")
    res_c, map_c, cfg_c, code_c, new_c, caps_c, rate_c = run_cli_auto(eye_cli, cfg, caps, 5000, l1, l2, hand=hand)
    eng = run_py(cfg, caps, 5000, l1, l2)
    eng_cfg = dataclasses.replace(eng.cfg, rate_hand=0)
    assert cfg_c[8:] == eng_cfg.pack()[8:], (name, E.EyeConfig.unpack(cfg_c), eng.cfg)
    assert rate_c == rate_of(eng)
    assert res_c == eng.result().pack()
    assert np.array_equal(map_c.astype(np.int64), eng.map)
    st = eng.cfg.auto_status
    assert st & E.AUTO_LEVELS and not st & E.AUTO_MEASURING, (name, st)
    assert st & E.AUTO_RATE_FAIL == want_flag
    assert eng.cfg.data_bps == want_bps
    assert eng.rate_why == want_why
    assert E.auto_rate_state(st) == ("failed" if want_flag else "ok")


def test_rate_watch_and_pretrigger_match_c(eye_cli):
    """fw 0.4.9: the bus changes its data rate after Auto setup decided (5 -> 8 -> 2 Mb/s): the watch reads it again,
    Python = C in the configuration, the estimate sums, the result and the map; a hand-set rate is kept and flagged. The
    pretrigger table is the C one (test_eye.c test_rate_watch)."""
    for nom, pre in ((125_000, 8192), (250_000, 6416), (500_000, 3216), (1_000_000, 1616), (2_000_000, 816), (0, 3216),
                     (83_333, 8192)):
        assert E.preset_pretrigger(nom) == pre
    seq = [(5_000_000, 6, 11), (8_000_000, 14, 12), (2_000_000, 14, 13)]
    caps, l1, l2 = [], None, None
    for bps, k, seed in seq:
        c, l1, l2 = make_caps(E.CanFdSignal.from_dict({"data_bps": bps, "noise_mv": 12}), k, seed=seed, ps=5000, start="any")
        caps += c
    for hand in (False, True):
        cfg = E.EyeConfig.defaults()
        cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
        cfg.rate_hand = int(hand)
        res_c, map_c, cfg_c, code_c, new_c, caps_c, rate_c = run_cli_auto(eye_cli, cfg, caps, 5000, l1, l2, hand=hand)
        eng = run_py(cfg, caps, 5000, l1, l2)
        assert cfg_c[8:] == dataclasses.replace(eng.cfg, rate_hand=0).pack()[8:], (hand, E.EyeConfig.unpack(cfg_c), eng.cfg)
        assert rate_c == rate_of(eng)
        assert res_c == eng.result().pack()
        assert np.array_equal(map_c.astype(np.int64), eng.map)
        if hand:   # 5 and 8 Mb/s differ from the hand-set 2 Mb/s (flagged, kept); the last bus is 2 Mb/s again: said no more
            assert eng.cfg.data_bps == 2_000_000 and eng.reest == 0
            assert not eng.cfg.auto_status & E.AUTO_RATE_FAIL and eng.rate_why == E.RATE_WHY_NONE
        else:
            assert eng.cfg.data_bps == 2_000_000 and eng.reest >= 2     # 2 -> 5 (start), 5 -> 8, 8 -> 2
            assert eng.rate_why == E.RATE_WHY_REEST and eng.cfg.auto_status == (
                E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER)


def test_auto_rate_classic_can_gives_up_matches_c(eye_cli):
    """No data phase: 128 captures after the levels, FAIL (few edges), the rate left; Python = C."""
    cfg = E.EyeConfig.defaults()
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    caps, l1, l2 = make_caps(E.CanFdSignal.from_dict({"data_bps": 0}), 1, seed=9, ps=5000, start="any")
    for k, want in ((127, E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER | E.AUTO_MEASURING),
                    (128, E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER | E.AUTO_RATE_FAIL)):
        _, _, cfg_c, _, _, _, rate_c = run_cli_auto(eye_cli, cfg, caps * k, 5000, l1, l2)
        eng = run_py(cfg, caps * k, 5000, l1, l2)
        assert cfg_c[63] == eng.cfg.auto_status == want
        assert rate_c == rate_of(eng) and rate_c[0] == k   # the capture that found the levels counts
        assert eng.cfg.data_bps == 2_000_000
    assert eng.rate_why == E.RATE_WHY_FEW


def test_rate_functions():
    """rate_add / rate_pick on intervals (ps) the way test_eye.c's test_rate_functions does."""
    pat = [1, 1, 2, 1, 3, 1, 2, 1, 1, 4, 1, 2, 1, 5, 1, 2]

    def run(nominal, bps, scale=1.0, reps=8):
        ui = 10**12 // bps
        t, et = 1000, []
        for i in range(16 * reps + 1):
            et.append(t)
            t += int(pat[i % 16] * ui * scale + 0.5)
        a = E.RateAcc()
        E.rate_add(a, et, 65536, nominal)
        return E.rate_pick(a, nominal), a.total

    for bps in E.RATE_STD:
        (r, got, err), total = run(500_000, bps)
        assert (r, got, err) == (1, bps, 0)
        assert total == {1_000_000: 88, 2_000_000: 120}.get(bps, 128)
        assert run(500_000, bps, reps=3)[0][0] == 0
    assert run(2_000_000, 8_000_000)[0][:2] == (1, 8_000_000)
    assert run(500_000, 8_000_000, 1.03)[0] == (1, 8_000_000, 30000)
    assert run(500_000, 5_000_000, 0.97)[0] == (1, 5_000_000, -30000)
    assert run(500_000, 5_000_000, 1.06)[0] == (-1, 5_000_000, 60000)
    for bps in (3_000_000, 6_666_667, 10_000_000):
        assert run(500_000, bps)[0][0] == 0
    a = E.RateAcc()
    E.rate_add(a, [1000 + 2_000_000 * i for i in range(9)], 65536, 500_000)    # the nominal grid
    assert a.total == 0
    E.rate_add(a, [1000 + 17_000_000 * i for i in range(9)], 65536, 500_000)   # idle (beyond 8 nominal bits)
    E.rate_add(a, [1000 + 50_000 * i for i in range(9)], 65536, 500_000)       # glitches
    assert a.total == 0


def test_auto_rate_cfg_merge_hand_and_cancel():
    """rate_hand from M_RATES that changes data_bps, kept until the defaults; a hand-set rate ends the rate stage."""
    lv = E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER
    cur = E.EyeConfig.defaults()
    req = dataclasses.replace(cur, mask=E.M_RATES, nominal_bps=250_000)
    n, _, _ = E.merge_cfg(cur, req)
    assert n.rate_hand == 0                                  # a nominal-rate change carries the same data rate
    req.data_bps = 5_000_000
    n, eff, _ = E.merge_cfg(cur, req)
    assert n.rate_hand == 1 and eff == E.E_MAP_CLEARED | E.E_COUNTS_CLEARED
    cur = dataclasses.replace(n, rate_hand=1)
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_PHASE))
    assert n.rate_hand == 1
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_DEFAULTS))
    assert n.rate_hand == 0
    req.data_bps = 2_000_000
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_DEFAULTS | E.M_RATES))
    assert n.rate_hand == 1      # Defaults keep the rates in force (here 2 Mb/s differs from the 5 Mb/s: by hand)
    # the stage: MEASURING with LEVELS ends (CANCELLED); the levels' stage and a finished one do not
    cur = E.EyeConfig.defaults()
    req = dataclasses.replace(cur, mask=E.M_RATES, data_bps=4_000_000)
    cur.auto_status = lv | E.AUTO_MEASURING
    assert E.merge_cfg(cur, req)[0].auto_status == lv | E.AUTO_CANCELLED
    cur.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    assert E.merge_cfg(cur, req)[0].auto_status == E.AUTO_PRESET | E.AUTO_MEASURING
    cur.auto_status = lv | E.AUTO_RATE_FAIL
    assert E.merge_cfg(cur, req)[0].auto_status == lv
    assert E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_MASK))[0].auto_status == lv | E.AUTO_RATE_FAIL
    assert E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_DEFAULTS))[0].auto_status == E.AUTO_PRESET | E.AUTO_TRIGGER
    cur.auto_status = lv | E.AUTO_MEASURING
    assert E.merge_cfg(cur, dataclasses.replace(req, mask=E.M_LEVELS))[0].auto_status == \
        E.AUTO_PRESET | E.AUTO_TRIGGER | E.AUTO_CANCELLED
    # wire: byte 63 carries bit 7; rate_hand has no byte
    cur.rate_hand, cur.auto_status = 1, lv | E.AUTO_RATE_FAIL
    b = cur.pack()
    assert b[63] == 0xA5
    u = E.EyeConfig.unpack(b)
    assert u.rate_hand == 0 and u.auto_status == 0xA5
    d = cur.describe()["auto_status"]
    assert "rate_fail" in d["bits"] and "data rate not read" in d["text"]


def test_auto_rate_status_texts():
    lv = E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER
    c = E.EyeConfig.defaults()
    assert E.auto_rate_state(E.AUTO_PRESET | E.AUTO_MEASURING) == "n/a"
    assert E.auto_rate_state(lv | E.AUTO_MEASURING) == "measuring"
    assert E.auto_rate_state(lv) == "ok"
    assert E.auto_rate_state(lv | E.AUTO_CANCELLED) == "set_by_hand"
    assert E.auto_rate_state(lv | E.AUTO_RATE_FAIL) == "failed"
    assert E.auto_status_text(lv, c).endswith("data rate matches the bus (2 Mb/s)")
    assert E.auto_status_text(lv | E.AUTO_MEASURING).endswith("measuring the data rate")
    assert "data rate set by hand" in E.auto_status_text(lv | E.AUTO_CANCELLED)
    # a firmware before 0.4.6 has no rate stage: LEVELS means the levels only
    assert E.auto_status_text(lv, c, rate=False) == "levels set from the bus (Th 700 mV, hyst 100 mV), trigger level set"


# --- canfd-render rate presets (eye_core.h eye_preset_*; the table is test_presets' in test_eye.c, value for value) -------

PRESET_TABLE = [
    # nominal, data, sp_nominal, sp_data, tol, hw, corner
    (500_000, 0, 800, 750, 1000, 150, 50), (500_000, 1_000_000, 800, 800, 1000, 150, 50),
    (500_000, 2_000_000, 800, 750, 1000, 150, 50), (500_000, 4_000_000, 800, 700, 1500, 130, 45),
    (500_000, 5_000_000, 800, 700, 2000, 120, 40), (500_000, 8_000_000, 800, 650, 3000, 100, 30),
    (125_000, 2_500_000, 800, 750, 1000, 150, 50), (1_000_000, 8_000_000, 800, 650, 3000, 100, 30),
    (500_000, 3_200_000, 800, 700, 1500, 130, 45), (500_000, 6_600_000, 800, 650, 3000, 100, 30),
    (250_000, 0, 800, 750, 1000, 150, 50),
]


@pytest.mark.parametrize("row", PRESET_TABLE)
def test_preset_table(row):
    nom, data, spn, spd, tol, hw, corner = row
    assert E.preset_for(nom, data) == {"sp_nominal_pm": spn, "sp_data_pm": spd, "sp_tol_ppm": tol, "mask_hw_pm": hw,
                                       "mask_corner_pm": corner}


def test_preset_defaults_equal_the_fixed_defaults():
    for probe in range(3):
        assert E.preset_hand(E.EyeConfig.defaults(probe)) == []


def test_preset_merge_follow_hand_restore_defaults():
    cur = E.EyeConfig.defaults()
    req = dataclasses.replace(cur, mask=E.M_RATES, data_bps=8_000_000)
    n, eff, _ = E.merge_cfg(cur, req)
    assert (n.sp_data_pm, n.sp_tol_ppm, n.mask_hw_pm, n.mask_corner_pm) == (650, 3000, 100, 30)
    assert E.preset_hand(n) == [] and eff == E.E_MAP_CLEARED | E.E_COUNTS_CLEARED
    # by hand stays through rate changes; the preset's own value hands it back
    cur = n
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_SAMPLE_POINT | E.M_SP_TOL, sp_data_pm=725,
                                                   sp_tol_ppm=4000))
    assert E.preset_hand(n) == ["sp_data_pm", "sp_tol_ppm"]
    cur = n
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RATES, data_bps=4_000_000))
    assert (n.sp_data_pm, n.sp_tol_ppm, n.mask_hw_pm, n.mask_corner_pm) == (725, 4000, 130, 45)
    cur = n
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_SAMPLE_POINT, sp_data_pm=700))
    assert E.preset_hand(n) == ["sp_tol_ppm"]
    # the same rates again change nothing; rates with a setting in one request: the setting as sent
    cur = n
    n2, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RATES))
    assert dataclasses.replace(n2, mask=0) == dataclasses.replace(cur, mask=0)
    cur = E.EyeConfig.defaults()
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RATES | E.M_SAMPLE_POINT, data_bps=8_000_000,
                                                   sp_data_pm=700))
    assert n.sp_data_pm == 700 and E.preset_hand(n) == ["sp_data_pm"] and n.sp_tol_ppm == 3000
    # defaults keep the rates and the settings by hand go back; rate_hand ends
    cur = dataclasses.replace(n, rate_hand=1, threshold_mv=1234, sp_tol_ppm=9000)
    n, eff, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_DEFAULTS))
    assert (n.data_bps, n.nominal_bps, n.sp_data_pm, n.sp_tol_ppm, n.threshold_mv, n.rate_hand) == \
        (8_000_000, 500_000, 650, 3000, 700, 0)
    assert E.preset_hand(n) == []
    # no data phase: the nominal rate's row
    cur = E.EyeConfig.defaults()
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RATES, nominal_bps=1_000_000, data_bps=0))
    assert (n.sp_data_pm, n.mask_hw_pm) == (750, 150) and E.preset_hand(n) == []


# --- fw 0.4.7: the mask and the phase Auto setup sets, and the marks that keep it away --------------------------------------

def test_hand_marks_merge_like_c():
    cur = E.EyeConfig.defaults()
    assert cur.flags == 0
    # a margin / shape change is not a mask centre change; a moved centre or half height is by hand
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_MASK, mask_margin_pct=10, mask_shape=E.MASK_RECT))
    assert not n.flags & E.FLAG_MASK_HAND
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_MASK, mask_vc_mv=1200))
    assert n.flags & E.FLAG_MASK_HAND
    n2, _, _ = E.merge_cfg(n, dataclasses.replace(n, mask=E.M_MASK))               # the same values keep the mark
    assert n2.flags & E.FLAG_MASK_HAND
    n2, _, _ = E.merge_cfg(n, dataclasses.replace(n, mask=E.M_MASK, mask_vc_mv=700))   # back at the defaults
    assert not n2.flags & E.FLAG_MASK_HAND
    # the setup page's probe step carries the new probe's default mask
    req = dataclasses.replace(E.EyeConfig.defaults(E.PROBE_CH1), mask=E.M_PROBE | E.M_LEVELS | E.M_RANGE | E.M_MASK)
    n, _, _ = E.merge_cfg(cur, req)
    assert not n.flags & E.FLAG_MASK_HAND
    # phase: alone = by hand, with a rate change = a consequence, the same phase = nothing
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_PHASE, phase=E.PHASE_DATA))
    assert n.flags & E.FLAG_PHASE_HAND
    d = dataclasses.replace(cur, phase=E.PHASE_DATA)
    n, _, _ = E.merge_cfg(d, dataclasses.replace(d, mask=E.M_RATES | E.M_PHASE, phase=E.PHASE_NOMINAL, data_bps=0))
    assert not n.flags & E.FLAG_PHASE_HAND and n.phase == E.PHASE_NOMINAL
    n, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_PHASE))
    assert not n.flags & E.FLAG_PHASE_HAND
    # read only in a request; the defaults clear both
    req = dataclasses.replace(cur, mask=E.M_PERSIST, flags=E.FLAG_MASK_HAND | E.FLAG_PHASE_HAND)
    n, _, bad = E.merge_cfg(cur, req)
    assert bad is None and n.flags == 0
    both = dataclasses.replace(cur, flags=E.FLAG_MASK_HAND | E.FLAG_PHASE_HAND)
    n, _, _ = E.merge_cfg(both, dataclasses.replace(both, mask=E.M_DEFAULTS))
    assert n.flags == 0
    assert both.check() is None and dataclasses.replace(cur, flags=0x40).check() == 53


def test_auto_phase_and_mask_match_c(eye_cli):
    """8 Mb/s bus, the scope at 2 Mb/s with the default mask: levels (the mask follows), rate (the phase follows); C = Python.
    With the phase / mask by hand they stay."""
    sd = {"data_bps": 8_000_000, "ring_amp": 0.3, "jitter_ns": 4, "noise_mv": 15}
    # fw 0.4.16: the mask follows only in Auto-Track (REL); ISO Fixed leaves it at 700 / 200 mV in every case
    for flags, want_phase, want_mask_follows, rel in ((0, E.PHASE_DATA, True, 1), (E.FLAG_PHASE_HAND, E.PHASE_NOMINAL, True, 1),
                                                      (E.FLAG_MASK_HAND, E.PHASE_DATA, False, 1), (0, E.PHASE_DATA, False, 0),
                                                      (E.FLAG_PHASE_HAND, E.PHASE_NOMINAL, False, 0)):
        cfg = E.EyeConfig.defaults()
        cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
        cfg.flags = flags | (E.FLAG_MASK_REL if rel else 0)
        cfg.mask_defaults(bool(rel))
        caps, l1, l2 = make_caps(E.CanFdSignal.from_dict(sd), 4, seed=77 + flags, ps=5000, start="any")
        res_c, map_c, cfg_c, code_c, new_c, caps_c, rate_c = run_cli_auto(eye_cli, cfg, caps, 5000, l1, l2)
        eng = run_py(cfg, caps, 5000, l1, l2)
        assert cfg_c[8:] == dataclasses.replace(eng.cfg, rate_hand=0).pack()[8:]
        assert res_c == eng.result().pack() and np.array_equal(map_c.astype(np.int64), eng.map)
        assert eng.cfg.data_bps == 8_000_000 and eng.cfg.phase == want_phase
        assert (eng.cfg.mask_vc_mv == eng.cfg.threshold_mv) == want_mask_follows
        if want_mask_follows:
            assert eng.cfg.mask_hh_mv >= 100            # 15 % of a swing of about 1 V or more
        else:
            assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == ((700, 300) if rel else (E.ISO_VC_MV, E.ISO_HH_MV))


# --- fw 0.4.12: the level watch -------------------------------------------------------------------------------------------

REAL_2M = Path(__file__).parent / "fixtures" / "eye_2M_oneterm_3caps.npz"


def _real_caps():
    """Three real captures of the bench bus with one termination off (2 Mb/s data, long wire, x10 probe): the differential
    levels are 0.06 V and 2.98 V, with a mid level of 1.97 V (the ACK driven by another transmitter) and reflection steps;
    the record of 16382 samples, 200 MS/s."""
    d = np.load(REAL_2M)
    return [(d["ch1"][i], d["ch2"][i]) for i in range(len(d["ch1"]))], int(d["sample_ps"]), d["lut1"], d["lut2"]


def test_auto_levels_on_real_one_termination_bus(eye_cli):
    """Bench 2026-12-20: with a termination off the dominant level is 2.98 V, not the 2.3 V of a terminated bus. Auto setup
    measures it from the first capture (threshold 1520 mV, range -1400 .. 4500): the estimate is right on the real bus (the
    mid level and the steps do not fool it); C = Python."""
    caps, ps, l1, l2 = _real_caps()
    cfg = E.EyeConfig.defaults()
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    cfg.nominal_bps, cfg.data_bps = 500_000, 2_000_000
    for k in (1, 3):
        res_c, map_c, cfg_c, code_c, new_c, caps_c, rate_c = run_cli_auto(eye_cli, cfg, caps[:k], ps, l1, l2)
        eng = run_py(cfg, caps[:k], ps, l1, l2)
        assert cfg_c[8:] == eng.cfg.pack()[8:] and (code_c, new_c) == (eng.auto_trig_code, eng.auto_trig_new)
        c = eng.cfg
        assert c.auto_status & E.AUTO_LEVELS and c.flags & E.FLAG_RANGE_HAND == 0
        assert 1480 <= c.threshold_mv <= 1560 and 2800 <= c.threshold_mv * 2 - 60 <= 3200 + 0
        assert (c.v_min_mv, c.v_max_mv) == (-1400, 4500) and c.mask_vc_mv == E.ISO_VC_MV   # fw 0.4.16: ISO does not follow
        assert E.auto_levels(cfg, 62, 2977)[1].threshold_mv == c.threshold_mv


def _level_bus_caps(k_a: int, k_b: int, dom_a: float, dom_b: float, seed: int = 7):
    """k_a captures of a bus with the dominant level dom_a, then k_b of dom_b (the same luts)."""
    cm = 2.0 if max(dom_a, dom_b) > 3.5 else 2.5      # (CANH 4.5 V is beyond the model's ADC range)
    ca, l1, l2 = make_caps(E.CanFdSignal(dominant_v=dom_a, noise_mv=12, ring_amp=0.1, common_mode_v=cm), k_a, seed=seed, ps=20000)
    cb, _, _ = make_caps(E.CanFdSignal(dominant_v=dom_b, noise_mv=12, ring_amp=0.1, common_mode_v=cm), k_b, seed=seed + 1,
                         ps=20000)
    return ca + cb, l1, l2


@pytest.mark.parametrize("dom_a,dom_b", [(2.3, 2.97), (2.3, 4.0), (2.97, 2.3)])
def test_level_watch_matches_c(eye_cli, dom_a, dom_b):
    """A bus whose levels change after Auto measured them (a termination taken off / put back): the watch measures them again
    after 3 windows (every 2nd capture), map and counters start again, the cooldown holds; Python = C."""
    caps, l1, l2 = _level_bus_caps(6, 24, dom_a, dom_b)
    cfg = E.EyeConfig.defaults()
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    res_c, map_c, cfg_c, code_c, new_c, caps_c, rate_c = run_cli_auto(eye_cli, cfg, caps, 20000, l1, l2)
    eng = run_py(cfg, caps, 20000, l1, l2)
    assert cfg_c[8:] == eng.cfg.pack()[8:], (E.EyeConfig.unpack(cfg_c), eng.cfg)
    assert (code_c, new_c, caps_c) == (eng.auto_trig_code, eng.auto_trig_new, eng.auto_caps)
    assert res_c == eng.result().pack() and np.array_equal(map_c.astype(np.int64), eng.map)
    assert eng.relv == 1 and eng.rate_why == E.RATE_WHY_RELV
    c = eng.cfg
    assert abs(c.threshold_mv - 500 * dom_b) < 130 and c.v_max_mv >= int(dom_b * 1000) + 600
    assert c.auto_status & E.AUTO_LEVELS and eng.captures < 24


def test_level_watch_ignores_a_short_disturbance_and_hand_settings():
    caps, l1, l2 = _level_bus_caps(6, 4, 2.3, 2.97)               # two windows of the other bus
    more, _, _ = make_caps(E.CanFdSignal(dominant_v=2.3, noise_mv=12, ring_amp=0.1), 10, seed=9, ps=20000)
    cfg = E.EyeConfig.defaults()
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    eng = run_py(cfg, caps + more, 20000, l1, l2)
    assert eng.relv == 0 and eng.rate_why == E.RATE_WHY_NONE
    # levels set by hand end the watch; a range and a mask by hand are kept by the new levels
    caps, l1, l2 = _level_bus_caps(6, 24, 2.3, 2.97)
    cfg.flags |= E.FLAG_RANGE_HAND | E.FLAG_MASK_HAND
    cfg.v_min_mv, cfg.v_max_mv, cfg.mask_vc_mv, cfg.mask_hh_mv = -300, 3000, 600, 100
    eng = run_py(cfg, caps, 20000, l1, l2)
    assert eng.relv == 1 and (eng.cfg.v_min_mv, eng.cfg.v_max_mv) == (-300, 3000)
    assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == (600, 100) and 1300 < eng.cfg.threshold_mv < 1700
    cfg = E.EyeConfig.defaults()
    cfg.flags |= E.FLAG_AUTO_OFF
    cfg.auto_status = 0
    eng = run_py(cfg, caps, 20000, l1, l2)
    assert eng.relv == 0 and eng.cfg.threshold_mv == 700


def test_level_watch_on_the_real_bus_after_a_terminated_start():
    """The hypothesis of the 2026-12-20 bench: Auto measured the terminated bus (dominant 2.3 V, threshold 1.2 V, range
    -1100 .. 3500) and the termination was taken off afterwards. The real captures of the open bus then move the levels
    (threshold 1520, range -1400 .. 4500) after the confirming windows; before 0.4.12 the eye stayed at 1.2 V."""
    caps, ps, l1, l2 = _real_caps()
    a, la1, la2 = make_caps(E.CanFdSignal(dominant_v=2.3, noise_mv=12, ring_amp=0.1), 6, seed=3, ps=ps)
    cfg = E.EyeConfig.defaults()
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    eng = E.EyeEngine(cfg)
    eng.state = E.ST_RUNNING
    for x, y in a:
        eng.add_capture(x, y, ps, la1, la2)
    assert 1100 < eng.cfg.threshold_mv < 1300 and eng.cfg.v_max_mv <= 3600
    for k in range(12):
        x, y = caps[k % 3]
        eng.add_capture(x, y, ps, l1, l2)
    assert eng.relv == 1 and eng.rate_why == E.RATE_WHY_RELV
    assert abs(eng.cfg.threshold_mv - 1520) <= 3 and (eng.cfg.v_min_mv, eng.cfg.v_max_mv) == (-1400, 4500)
