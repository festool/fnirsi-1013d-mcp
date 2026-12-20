"""CAN FD eye mask mode, reference margins, reflection distance rule and vertical scale (fw 0.4.16, protocol 1.40): the Python mirror
against the firmware engine (eye_cli), the real bench captures (tests/fixtures/eye_iso_bench_caps.npz: 152 cm and 630 cm lines at 2 / 5 /
8 Mb/s), the wire, the simulator, the tools, and the screen of eye_view.c rendered on the host (eye_shot) against the Python renderer.

docs/plans/canfd-eye-render.md section 21 holds the design, the offline table and the limits."""

from __future__ import annotations

import dataclasses
import shutil
import struct
import subprocess
from pathlib import Path

import numpy as np
import pytest
from test_canfd_eye import CASES, make_caps
from test_canfd_eye_quality import _auto, _same, eye_shot, run_py  # noqa: F401  (eye_shot is a fixture)
from test_canfd_eye_sim import scope_of, start_and_poll, to_rel  # noqa: F401  (scope_of is a fixture)
from test_server import client_for

from fnirsi1013d import canfd_eye as E
from fnirsi1013d import protocol as P
from fnirsi1013d.scope import DeviceError, ScopeError

ROOT = Path(__file__).resolve().parents[2]
SCOPE = ROOT / "firmware" / "scope"
BENCH = Path(__file__).parent / "fixtures" / "eye_iso_bench_caps.npz"


@pytest.fixture(scope="module")
def eye_cli(tmp_path_factory) -> Path:
    cc = shutil.which("cc") or shutil.which("gcc") or shutil.which("clang")
    if not cc or not (SCOPE / "eye_core.c").exists():
        pytest.skip("no C compiler or no firmware source")
    out = tmp_path_factory.mktemp("eyemode") / "eye_cli"
    subprocess.run([cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{SCOPE}", "-o", str(out),
                    str(SCOPE / "host_tests" / "eye_cli.c"), str(SCOPE / "eye_core.c")], check=True)
    return out


def rel(cfg: E.EyeConfig) -> E.EyeConfig:
    """The same configuration in Auto-Track (the reference mode)."""
    cfg.flags |= E.FLAG_MASK_REL
    cfg.mask_defaults(True)
    return cfg


def bench_cfg(bps: int, auto_track: bool = False) -> E.EyeConfig:
    """What the setup page gives at the data rate: the rates' preset (sample point, mask width), the data phase, Auto setup measuring."""
    cur = E.EyeConfig.defaults()
    n, _, bad = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RATES | E.M_PHASE, nominal_bps=500_000, data_bps=bps,
                                                     phase=E.PHASE_DATA))
    assert bad is None
    if auto_track:
        rel(n)
    return _auto(n)


def bench_caps(key: str):
    z = np.load(BENCH)
    return list(zip(z[key + "_ch1"], z[key + "_ch2"])), int(z["sample_ps"]), z["lut"]


# --- the two mask modes: defaults, merge, engine ---------------------------------------------------------------------------


def test_iso_is_the_default_in_every_probe_mode():
    d = E.EyeConfig.defaults()
    assert d.flags == 0 and (d.mask_vc_mv, d.mask_hh_mv, d.mask_hw_pm, d.mask_corner_pm) == (700, 200, 150, 50)
    assert (d.mask_vc_mv - d.mask_hh_mv, d.mask_vc_mv + d.mask_hh_mv) == (500, 900)
    ch1, ch2 = E.EyeConfig.defaults(E.PROBE_CH1), E.EyeConfig.defaults(E.PROBE_CH2)
    assert (ch1.mask_vc_mv, ch1.mask_hh_mv) == (2850, 100) and (ch2.mask_vc_mv, ch2.mask_hh_mv) == (2150, 100)
    for c, probe in ((E.EyeConfig.defaults(), E.PROBE_DIFF), (ch1, E.PROBE_CH1), (ch2, E.PROBE_CH2)):
        r = dataclasses.replace(c)
        r.mask_defaults(True)
        assert (r.mask_vc_mv, r.mask_hh_mv) == ((700, 300) if probe == E.PROBE_DIFF else (c.threshold_mv, 150))
    assert E.FLAGS_ALL & E.FLAG_MASK_REL and E.EyeConfig(flags=E.FLAG_MASK_REL).check() is None
    assert E.EyeConfig(flags=0x40).check() == 53


def test_iso_polygon_is_centred_on_the_sample_point_and_absolute():
    c = E.EyeConfig.defaults()
    poly = E.mask_polygon(c)
    xs = [p[0] for p in poly]
    ys = [p[1] for p in poly]
    assert (min(ys), max(ys)) == (500, 900) and abs((min(xs) + max(xs)) / 2 - c.sp_nominal_pm / 1000) < 1e-4
    assert abs((max(xs) - min(xs)) / 2 - 0.15) < 1e-4
    c.phase, c.sp_data_pm = E.PHASE_DATA, 650
    xs = [p[0] for p in E.mask_polygon(c)]
    assert abs((min(xs) + max(xs)) / 2 - 0.65) < 1e-4          # follows the sample point, not the levels


def test_merge_mode_switch_and_hand_marks():
    cur = E.EyeConfig.defaults()
    req = dataclasses.replace(cur, mask=E.M_PERSIST, flags=E.FLAG_MASK_REL)
    n, eff, bad = E.merge_cfg(cur, req)
    assert bad is None and n.flags == E.FLAG_MASK_REL and (n.mask_vc_mv, n.mask_hh_mv) == (700, 300)
    assert eff == E.E_MAP_CLEARED | E.E_COUNTS_CLEARED                     # another mask: the old verdict and margin are not its
    n2, eff, _ = E.merge_cfg(n, dataclasses.replace(n, mask=E.M_PERSIST))
    assert eff == 0 and n2.flags == E.FLAG_MASK_REL                         # the same mode again: nothing
    back, eff, _ = E.merge_cfg(n, dataclasses.replace(n, mask=E.M_PERSIST, flags=0))
    assert back.flags == 0 and (back.mask_vc_mv, back.mask_hh_mv) == (700, 200) and eff & E.E_COUNTS_CLEARED
    # the old values in the same request (a client that sends the mask it read): ignored; others win and are by hand
    n3, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_PERSIST | E.M_MASK, flags=E.FLAG_MASK_REL))
    assert (n3.mask_vc_mv, n3.mask_hh_mv) == (700, 300) and not n3.flags & E.FLAG_MASK_HAND
    n4, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_PERSIST | E.M_MASK, flags=E.FLAG_MASK_REL, mask_vc_mv=1000,
                                                    mask_hh_mv=250))
    assert (n4.mask_vc_mv, n4.mask_hh_mv) == (1000, 250) and n4.flags & E.FLAG_MASK_HAND and n4.flags & E.FLAG_MASK_REL
    # a hand-edited ISO mask is marked; the mode's own values give it back; a switch ends it
    h, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_MASK, mask_vc_mv=800))
    assert h.flags & E.FLAG_MASK_HAND and not h.flags & E.FLAG_MASK_REL
    h2, _, _ = E.merge_cfg(h, dataclasses.replace(h, mask=E.M_MASK, mask_vc_mv=700))
    assert not h2.flags & E.FLAG_MASK_HAND
    h3, _, _ = E.merge_cfg(h, dataclasses.replace(h, mask=E.M_PERSIST, flags=E.FLAG_MASK_REL))
    assert not h3.flags & E.FLAG_MASK_HAND and h3.mask_vc_mv == 700
    # the defaults restore ISO; PERSIST without the bit also goes back (a request carries the mode it wants)
    d, _, _ = E.merge_cfg(n, dataclasses.replace(n, mask=E.M_DEFAULTS))
    assert d.flags == 0 and (d.mask_vc_mv, d.mask_hh_mv) == (700, 200)
    # a REL hand mask: 700 / 300 is REL's own default, not by hand; 700 / 200 is
    r2, _, _ = E.merge_cfg(n, dataclasses.replace(n, mask=E.M_MASK, mask_hh_mv=200))
    assert r2.flags & E.FLAG_MASK_HAND
    # the probe step carries the mode's own values for the new probe (the setup page): not by hand
    ch1 = E.EyeConfig.defaults(E.PROBE_CH1)
    ch1r = rel(E.EyeConfig.defaults(E.PROBE_CH1))
    for want, mode_rel in ((ch1, False), (ch1r, True)):
        c0 = rel(E.EyeConfig.defaults()) if mode_rel else E.EyeConfig.defaults()
        q, _, _ = E.merge_cfg(c0, dataclasses.replace(want, mask=E.M_PROBE | E.M_LEVELS | E.M_RANGE | E.M_MASK))
        assert not q.flags & E.FLAG_MASK_HAND and (q.mask_vc_mv, q.mask_hh_mv) == (want.mask_vc_mv, want.mask_hh_mv)


def test_set_cfg_switch_with_known_levels():
    """eye_set_cfg: Auto-Track puts the mask on the measured levels at once, ISO takes the absolute window back; the warning is judged
    again for the mask in force."""
    eng = E.EyeEngine(E.EyeConfig.defaults())
    eng.lvl_lo, eng.lvl_hi, eng.lvl_ok, eng.lvl_probe = 100, 2300, 1, E.PROBE_DIFF
    c = dataclasses.replace(eng.cfg, auto_status=E.AUTO_PRESET | E.AUTO_LEVELS, threshold_mv=1200)
    eng.set_cfg(c)
    assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == (700, 200) and not eng.cfg.auto_status & E.AUTO_MASK_WARN
    r = dataclasses.replace(c, flags=E.FLAG_MASK_REL)
    eng.set_cfg(r)
    assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == (1200, 330)          # the 8 Mb/s bench bus: 870 .. 1530 mV
    assert r.mask_vc_mv == 700                                              # (the caller's copy is untouched)
    eng.set_cfg(dataclasses.replace(eng.cfg, flags=0))
    assert eng.cfg.mask_vc_mv == 1200                                       # ISO's own values come from merge_cfg, not from here
    # the warning: a 0 .. 800 mV bus does not leave the ISO window clear
    eng2 = E.EyeEngine(E.EyeConfig.defaults())
    eng2.lvl_lo, eng2.lvl_hi, eng2.lvl_ok, eng2.lvl_probe = 0, 800, 1, E.PROBE_DIFF
    eng2.set_cfg(dataclasses.replace(eng2.cfg, flags=E.FLAG_MASK_REL, auto_status=E.AUTO_PRESET | E.AUTO_LEVELS))
    assert eng2.cfg.mask_vc_mv == 400 and not eng2.cfg.auto_status & E.AUTO_MASK_WARN
    eng2.set_cfg(dataclasses.replace(eng2.cfg, flags=0, mask_vc_mv=700, mask_hh_mv=200))
    assert eng2.cfg.auto_status & E.AUTO_MASK_WARN


def test_iso_mask_does_not_move_under_the_level_watch():
    """A bus whose levels change mid-run: the level watch measures again (threshold, band, range) and leaves ISO's mask; Auto-Track's
    follows."""
    sig_a = E.CanFdSignal(dominant_v=2.3, noise_mv=12, ring_amp=0.1)
    sig_b = E.CanFdSignal(dominant_v=2.97, recessive_v=0.13, noise_mv=12, ring_amp=0.1)
    ca, l1, l2 = make_caps(sig_a, 4, seed=5, ps=20000)
    cb, _, _ = make_caps(sig_b, 14, seed=6, ps=20000)
    for mode_rel in (False, True):
        cfg = _auto(E.EyeConfig.defaults())
        if mode_rel:
            rel(cfg)
        eng = run_py(cfg, ca + cb, 20000, l1, l2)
        assert eng.relv >= 1 and eng.cfg.threshold_mv > 1400
        if mode_rel:
            assert eng.cfg.mask_vc_mv == eng.cfg.threshold_mv and eng.cfg.mask_hh_mv > 300
        else:
            assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == (700, 200)


# --- C = Python: the reference margins, the histogram, the n/a flag ------------------------------------------------------------


@pytest.mark.parametrize("auto_track", [False, True])
@pytest.mark.parametrize("name", ["nominal_clean", "data_ringing_jitter", "data_5M_any_edge", "glitches_fail",
                                  "fixed_rising_rect_limits"])
def test_reference_values_match_c_on_synthetic(eye_cli, name, auto_track):
    sig_kw, cfg_kw, ps, start = CASES[name]
    caps, l1, l2 = make_caps(E.CanFdSignal(**sig_kw), 14, seed=21, ps=ps, start=start)
    cfg = dataclasses.replace(E.EyeConfig.defaults(), **cfg_kw)
    if auto_track:
        rel(cfg)
    eng, _ = _same(eye_cli, _auto(cfg), caps, ps, l1, l2)
    q = eng.quality()
    assert q.valid & (E.QV_HMARGIN | E.QV_VMARGIN) == (E.QV_HMARGIN | E.QV_VMARGIN) and q.ref == int(auto_track)
    assert q.valid & E.QV_RATE01
    if name == "glitches_fail":
        assert q.margin_pct < 0 and q.vmargin_mv < 0 and q.rate01_pct < 0 or q.hmargin_pm < 0


@pytest.mark.parametrize("key,bps", [("2m_152cm", 2_000_000), ("5m_152cm", 5_000_000), ("8m_152cm", 8_000_000),
                                     ("8m_630cm", 8_000_000)])
@pytest.mark.parametrize("auto_track", [False, True])
def test_reference_values_match_c_on_real_captures(eye_cli, key, bps, auto_track):
    caps, ps, lut = bench_caps(key)
    eng, body = _same(eye_cli, bench_cfg(bps, auto_track), caps, ps, lut, lut)
    q = eng.quality()
    assert E.EyeQuality.unpack(body).hmargin_pm == q.hmargin_pm and E.EyeQuality.unpack(body).refl[0].dist_ok == int(bps <= 2_000_000)


def test_real_captures_iso_and_reference_numbers():
    """The 152 cm line, two terminations (the normal reference): ISO Fixed gives PASS with a positive margin at 2 / 5 / 8 Mb/s. The
    630 cm line at 8 Mb/s: a negative margin, reported as it is (plan section 21: the Dominant-to-recessive reflection plateau at
    0.8 V ends inside the window; the sample point itself reads about 0.2 V)."""
    for key, bps in (("2m_152cm", 2_000_000), ("5m_152cm", 5_000_000), ("8m_152cm", 8_000_000)):
        caps, ps, lut = bench_caps(key)
        eng = run_py(bench_cfg(bps), caps, ps, lut, lut)
        q, r = eng.quality(), eng.result()
        assert r.verdict == E.V_PASS and r.mask_hits == 0 and q.margin_pct > 0 and q.grade == E.Q_GOOD and not q.ref
        assert q.hmargin_pm > 0 and q.vmargin_mv > 0 and q.rate01_pct > 0
        assert (eng.cfg.mask_vc_mv, eng.cfg.mask_hh_mv) == (700, 200)
        assert E.quality_label(q).endswith("Margin +%s%%" % q.margin_pct if q.margin_pct < 100 else "Margin +100%+")
        assert q.describe()["grade"] == "GOOD"
    caps, ps, lut = bench_caps("2m_152cm")
    q = run_py(bench_cfg(2_000_000), caps, ps, lut, lut).quality()
    assert (q.margin_pct, q.hmargin_pm, q.vmargin_mv, q.rate01_pct) == (68, 102, 283, 73)
    r0, r1 = q.refl                                                          # 152 cm: Rec>Dom 1.5 m (-1 %), Dom>Rec 2.0 m (+30 %)
    assert (r0.dist_dm, r1.dist_dm, r0.dist_ok) == (15, 20, 1)
    caps, ps, lut = bench_caps("8m_630cm")
    eng = run_py(bench_cfg(8_000_000), caps, ps, lut, lut)
    q, r = eng.quality(), eng.result()
    assert r.verdict == E.V_FAIL and r.mask_hits == 9 and q.margin_pct == -4 and q.grade == E.Q_BAD and q.hmargin_pm < 0
    assert (q.hmargin_pm, q.vmargin_mv, q.rate01_pct) == (-13, -8, 20) and q.wfm_failed == 6


def test_auto_track_is_a_reference_everywhere():
    caps, ps, lut = bench_caps("2m_152cm")
    eng = run_py(bench_cfg(2_000_000, True), caps, ps, lut, lut)
    q = eng.quality()
    assert q.ref == 1 and q.grade == E.Q_GOOD and q.margin_pct > 0
    assert E.quality_label(q) == "Prov. REF - Margin +63%" and "GOOD" not in E.quality_label(q)
    d = q.describe()
    assert d["grade"] == "REF" and d["reference_grade"] == "GOOD" and d["mask"]["mode"] == "auto_track" and d["mask"]["reference"]
    assert all(m["grade"] is None and "reference_grade" in m for m in d["metrics"].values())
    iso = run_py(bench_cfg(2_000_000), caps, ps, lut, lut).quality().describe()
    assert iso["grade"] == "GOOD" and iso["mask"]["mode"] == "iso_fixed" and not iso["mask"]["reference"]
    assert iso["reference_grade"] is None and iso["metrics"]["mask_margin"]["grade"] == "GOOD"
    assert E.quality_label(E.EyeQuality(ref=1)) == "REF --"
    assert E.quality_label(E.EyeQuality(ref=1, gate=E.QG_FEW, wfm_tested=4)) == "COLLECTING 4/10"     # the gate comes first
    labels = [t for _, _, _, t in E.panel_rgb(eng.map, dataclasses.replace(eng.cfg, display=eng.cfg.display & ~E.DISP_NOGUIDES), eng.result())[1] if t.startswith("Mask ")]
    assert len(labels) == 1 and labels[0].endswith("V REL|r") and not labels[0].endswith("ISO|r")
    # the mask outline in the reference blue
    img, _ = E.panel_rgb(eng.map, eng.cfg, eng.result())
    assert (img == np.array([0x80, 0xB0, 0xFF], np.uint8)).all(-1).any()
    img, _ = E.panel_rgb(run_py(bench_cfg(2_000_000), caps, ps, lut, lut).map, bench_cfg(2_000_000), None)
    assert not (img == np.array([0x80, 0xB0, 0xFF], np.uint8)).all(-1).any()


def test_reference_values_in_the_quality_object():
    caps, ps, lut = bench_caps("2m_152cm")
    d = run_py(bench_cfg(2_000_000), caps, ps, lut, lut).quality().describe()
    ref = d["reference_values"]
    assert ref["horizontal_margin_ui"] == 0.102 and ref["vertical_margin_mv"] == 283 and ref["margin_at_0_1pct_hit_rate_pct"] == 73
    assert "not graded" in ref["note"]
    assert E.EyeQuality().describe()["reference_values"]["horizontal_margin_ui"] is None
    old = E.EyeQuality(valid=0xFF, hmargin_pm=5, mask_known=0).describe()["reference_values"]
    assert old["horizontal_margin_ui"] is None                                    # a firmware before 1.40: bytes mean nothing
    ri = d["reflection_info"]
    assert ri["representative_edge"] == "rec_to_dom" and ri["assumptions"]["round_trip_ns_per_m"] == 10
    assert ri["assumptions"]["velocity_factor"] == 0.66 and ri["assumptions"]["detected_up_to_bps"] == 2_000_000
    assert ri["rec_to_dom"]["estimated_reflection_distance_m"] == 1.5 and ri["rec_to_dom"]["distance_available"]


def test_distance_is_n_a_above_2m():
    """A step is only detected up to 2 Mb/s (decided by the shown data rate): 5 / 8 Mb/s say n/a, whatever the engine measured."""
    for key, bps in (("5m_152cm", 5_000_000), ("8m_630cm", 8_000_000)):
        caps, ps, lut = bench_caps(key)
        q = run_py(bench_cfg(bps), caps, ps, lut, lut).quality()
        assert q.refl[0].dist_ok == 0 and q.refl[1].dist_ok == 0
        d = q.describe()["reflection_info"]
        for k in ("rec_to_dom", "dom_to_rec"):
            assert d[k]["estimated_reflection_distance_m"] is None and d[k]["distance_available"] is False
        assert d["dom_to_rec"]["estimated_reflection_distance_text"] == "n/a (2M only)"
    caps, ps, lut = bench_caps("2m_152cm")
    q = run_py(bench_cfg(2_000_000), caps, ps, lut, lut).quality()
    assert q.refl[0].describe()["estimated_reflection_distance_m"] == 1.5
    # the shown rate decides: the nominal phase of a 5 Mb/s bus is a 500 kb/s eye
    cfg = bench_cfg(5_000_000)
    cfg.phase, cfg.auto_status = E.PHASE_NOMINAL, 0
    assert run_py(cfg, bench_caps("5m_152cm")[0][:1], 5000, lut, lut).refl()[0].dist_ok == 1


def test_wire_roundtrip_of_the_new_fields():
    q = E.EyeQuality(grade=E.Q_GOOD, valid=0xFF, ref=1, hmargin_pm=-18, vmargin_mv=-27, rate01_pct=-3, margin_pct=-4,
                     refl=[E.EyeRefl(ok=1, dist_ok=0), E.EyeRefl(ok=1, dist_ok=1)])
    b = q.pack()
    assert len(b) == E.QUALITY_LEN and b[12] == 1 and struct.unpack_from("<bh", b, 13)[0] == -3 and \
        struct.unpack_from("<h", b, 14)[0] == -27 and struct.unpack_from("<h", b, 118)[0] == -18
    assert b[60 + 22] == 0 and b[60 + 28 + 22] == 1
    u = E.EyeQuality.unpack(b)
    assert (u.ref, u.hmargin_pm, u.vmargin_mv, u.rate01_pct, u.margin_pct) == (1, -18, -27, -3, -4)
    assert [r.dist_ok for r in u.refl] == [0, 1]
    # the old bytes stay where they were: gate / filter / counters (118..119 were reserved)
    assert struct.unpack_from("<BBhII", b, 116) == (0, 1, -18, 0, 0)


# --- the tools and the simulator ------------------------------------------------------------------------------------------------


@pytest.mark.anyio
async def test_tool_mask_mode_and_defaults(sim_factory, tmp_path):
    async with client_for(sim_factory(), tmp_path) as c:
        r = await c.call("scope_canfd_eye_config")
        assert r["config"]["mask"]["mode"] == "iso_fixed" and r["config"]["mask"]["centre_mv"] == 700
        assert r["config"]["mask"]["half_height_mv"] == 200 and "ISO Fixed" in r["config"]["mask"]["kind"]
        r = await c.call("scope_canfd_eye_config", mask_mode="auto_track")
        assert r["config"]["mask"]["mode"] == "auto_track" and r["config"]["mask"]["half_height_mv"] == 300
        assert "MAP_CLEARED" in r["effects"] and "COUNTS_CLEARED" in r["effects"]
        assert any("REFERENCE" in x for x in r["caveats"]) and any("mask_mode auto_track" in x for x in r["caveats"])
        r = await c.call("scope_canfd_eye_config", mask_mode="auto_track")
        assert r["effects"] == []                                            # the same mode: nothing cleared
        r = await c.call("scope_canfd_eye_config", mask_centre_mv=900)
        assert r["config"]["mask"]["by_hand"] and r["config"]["mask"]["mode"] == "auto_track"
        r = await c.call("scope_canfd_eye_config", mask_mode="iso_fixed", mask="rect")      # old values in the same request: ignored
        assert r["config"]["mask"]["mode"] == "iso_fixed" and r["config"]["mask"]["centre_mv"] == 700
        assert not r["config"]["mask"]["by_hand"] and r["config"]["mask"]["shape"] == "rect"
        await c.call("scope_canfd_eye_config", mask_mode="auto_track")
        r = await c.call("scope_canfd_eye_config", defaults=True)
        assert r["config"]["mask"]["mode"] == "iso_fixed"                          # defaults restore ISO
        r = await c.call("scope_canfd_eye_config", defaults=True, mask_mode="auto_track")
        assert r["config"]["mask"]["mode"] == "auto_track"


@pytest.mark.anyio
async def test_tool_result_reads_ref_in_auto_track(sim_factory, tmp_path):
    srv = sim_factory(eye_signal={"data_bps": 2_000_000, "noise_mv": 12})
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(12):
            r = await c.call("scope_canfd_eye_result")
        assert r["result"]["mask_mode"] == "iso_fixed" and r["result"]["verdict"] in ("PASS", "FAIL")
        assert r["config"]["mask_mode"] == "iso_fixed" and not r["quality"]["mask"]["reference"]
        assert r["quality"]["grade"] in ("GOOD", "WARN", "BAD", "COLLECTING") and "reference_values" in r["quality"]
        await c.call("scope_canfd_eye_config", mask_mode="auto_track")
        for _ in range(12):
            r = await c.call("scope_canfd_eye_result")
        assert r["result"]["verdict"].startswith("REF ") and r["quality"]["grade"] in ("REF", "COLLECTING")
        assert r["quality"]["mask"]["mode"] == "auto_track" and r["quality"]["label"].startswith(("REF", "Prov. REF", "COLLECTING"))
        assert any("quality REF" in x or "REFERENCE" in x for x in r["caveats"])


@pytest.mark.anyio
async def test_tool_mask_mode_needs_the_new_firmware(sim_factory, tmp_path):
    async with client_for(sim_factory(proto_minor=39), tmp_path) as c:
        assert "0.4.16" in await c.fails("scope_canfd_eye_config", mask_mode="auto_track")
        r = await c.call("scope_canfd_eye_config")
        assert "mode" not in r["config"]["mask"] and "by_hand" not in r["config"]["mask"]
        r = await c.call("scope_canfd_eye_result")
        assert r["result"]["mask_mode"] == "iso_fixed"          # (the field reads the flag; a 1.39 firmware never sets it)


def test_old_protocol_refuses_the_mode_bit(sim_factory):
    from fnirsi1013d.scope import Scope
    s = Scope.connect(sim_factory(proto_minor=39).url)
    try:
        c = s.eye_get_cfg()
        with pytest.raises(DeviceError) as e:
            s.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST, flags=E.FLAG_MASK_REL))
        assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, 53)
        q = s.eye_quality()
        assert not q.mask_known and all(r.dist_ok == 1 for r in q.refl) and not s.has_eye_mask_mode
    finally:
        s.close()


def test_simulator_mode_switch_clears_and_follows(scope_of):
    srv, scope = scope_of(eye_signal={"data_bps": 2_000_000, "noise_mv": 12})
    c0 = scope.eye_get_cfg()
    assert c0.flags == 0 and (c0.mask_vc_mv, c0.mask_hh_mv) == (700, 200)
    c = start_and_poll(scope)
    assert (c.mask_vc_mv, c.mask_hh_mv) == (700, 200) and c.auto_status & E.AUTO_LEVELS
    for _ in range(3):
        r = scope.eye_result()
    assert r.captures > 0
    out = scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST, effects=0, flags=c.flags | E.FLAG_MASK_REL))
    assert out.effects & E.E_COUNTS_CLEARED and out.flags & E.FLAG_MASK_REL
    assert out.mask_vc_mv == out.threshold_mv and not out.auto_status & E.AUTO_MASK_WARN      # at once on the known levels
    assert scope.eye_result().captures <= 2
    back = scope.eye_set_cfg(dataclasses.replace(out, mask=E.M_PERSIST, effects=0, flags=0))
    assert (back.mask_vc_mv, back.mask_hh_mv) == (700, 200) and back.effects & E.E_MAP_CLEARED
    scope.eye_set_cfg(dataclasses.replace(back, mask=E.M_PERSIST, effects=0, flags=E.FLAG_MASK_REL))
    assert scope.eye_set_cfg(E.EyeConfig(mask=E.M_DEFAULTS)).flags == 0


# --- the vertical scale of the screen -----------------------------------------------------------------------------------------


@pytest.mark.parametrize("lo,hi,first,step,n", [(-1000, 3000, -1000, 500, 9), (-300, 1900, 0, 500, 4), (-150, 1850, 0, 200, 10),
                                                  (-30000, 30000, -30000, 10000, 7), (0, 4000, 0, 500, 9), (500, 3500, 500, 500, 7),
                                                  (-1400, 4500, -1000, 1000, 6), (0, 800, 0, 100, 9), (-100, 100, -100, 100, 3)])
def test_vertical_scale_rule(lo, hi, first, step, n):
    c = dataclasses.replace(E.EyeConfig.defaults(), v_min_mv=lo, v_max_mv=hi)
    got = E.vticks(c)
    assert got == (first, step, min(n, E.VT_MAX))
    assert hi - lo <= 10 * step or step == E.VT_LADDER[-1]
    assert got[2] <= 11 or step == E.VT_LADDER[-1]
    assert E.vtick_label(-1000) == "-1V" and E.vtick_label(0) == "0" and E.vtick_label(500) == "0.5V" and \
        E.vtick_label(-250) == "-0.25V" and E.vtick_label(1200) == "1.2V" and E.vtick_label(10000) == "10V"
    assert E.scale_text(c) == "diff " + ("0.1" if step == 100 else "0.2" if step == 200 else "0.5" if step == 500 else
                                         f"{step // 1000}") + " V/div"
    assert E.scale_text(dataclasses.replace(c, probe=E.PROBE_CH1)).startswith("CH1 ")


def test_vertical_scale_labels_keep_out_of_the_text_zones():
    for lo, hi in ((-1000, 3000), (-1100, 3500), (0, 4000), (-300, 1900), (500, 3500), (-1400, 4500)):
        c = dataclasses.replace(E.EyeConfig.defaults(), v_min_mv=lo, v_max_mv=hi)
        for y, y0, lab in E.vscale_labels(c):
            assert y0 >= E.VT_TOP_END                                           # clear of the counter lines and the Auto note
            sy = y0 + E.PANEL_Y0
            assert not (sy + 14 > E.NUMBERS_Y_SCREEN and sy < E.NUMBERS_Y_SCREEN + 14)       # clear of the numbers line
            assert 7 * len(lab) + 8 < 100                                        # narrow: well left of the sample-point / guide labels
        img, texts = E.panel_rgb(np.zeros((E.MAP_H, E.MAP_W), np.int64), c)
        scale = [t for t in texts if t[3].endswith("V/div")]
        assert len(scale) == 1 and scale[0][:2] == (6, E.PANEL_H + 8)            # under the plot's bottom left corner


def _shot_blank(cli: Path, cfg: E.EyeConfig) -> np.ndarray:
    """eye_shot without captures: the screen with the grid, the vertical scale, the guides and the mask (RGB565 -> RGB888)."""
    lut = E.code_mv_lut(927734, 32768, 2)
    blob = b"EYE1" + struct.pack("<III", 16382, 5000, 0) + cfg.pack() + np.asarray(lut, "<i2").tobytes() * 2
    out = subprocess.run([str(cli)], input=blob, capture_output=True, check=True).stdout
    px = np.frombuffer(out, "<u2", 800 * 480).reshape(480, 800).astype(np.int32)
    r, g, b = px >> 11 & 31, px >> 5 & 63, px & 31
    return np.stack([r << 3 | r >> 2, g << 2 | g >> 4, b << 3 | b >> 2], -1)


@pytest.mark.parametrize("lo,hi,probe", [(-1000, 3000, E.PROBE_DIFF), (-1100, 3500, E.PROBE_DIFF), (-300, 1900, E.PROBE_DIFF),
                                         (0, 4000, E.PROBE_CH1), (500, 3500, E.PROBE_CH2), (-1400, 4500, E.PROBE_DIFF)])
def test_vertical_scale_pixels_match_the_screen(eye_shot, lo, hi, probe):
    """The tick lines (dotted, with the stub at the left edge) and the labels of eye_view.c are the Python renderer's: every pixel of
    each tick row outside the text boxes and the button row is the same; each kept label has text drawn in its box, a dropped one none."""
    cfg = dataclasses.replace(E.EyeConfig.defaults(probe), v_min_mv=lo, v_max_mv=hi, flags=E.FLAG_AUTO_OFF)
    scr = _shot_blank(eye_shot, cfg)
    panel = scr[E.PANEL_Y0:E.PANEL_Y0 + E.PANEL_H, E.PANEL_X0:E.PANEL_X0 + E.PANEL_W]
    img, texts = E.panel_rgb(np.zeros((E.MAP_H, E.MAP_W), np.int64), cfg)
    first, step, n = E.vticks(cfg)
    kept = {(y, y0) for y, y0, _ in E.vscale_labels(cfg)}
    for i in range(n):
        y = E._px_y(cfg, first + i * step)
        row_c, row_p = panel[y].astype(int), img[y].astype(int)
        ok = np.abs(row_c - row_p).max(-1) <= 8
        ok[:6] = np.abs(row_c[:6] - row_p[:6]).max(-1) <= 8                       # the stub
        for tx, ty, _, t in texts:                                                # text of either renderer
            w = 7 * len(t.removesuffix("|r")) + 4
            x0 = tx - w + 4 if t.endswith("|r") else tx
            if ty - 2 <= y < ty + 16:
                ok[max(x0, 0):x0 + w] = True
        amber = lambda r: (r[:, 0] > 200) & (r[:, 1] > 100) & (r[:, 2] < 90)         # the mask outline's own pixels (line raster differs)
        guide = lambda r: (np.abs(r - np.array([40, 90, 90])).max(-1) <= 10)          # the decision guides drawn over the scale (own tests)
        ok |= amber(row_c) | amber(row_p) | guide(row_c) | guide(row_p)
        ok[280:] |= y >= 380                                                      # the button row
        ok[:] |= 363 <= y < 378                                                   # the eye's numbers line (text over the line)
        ok[:] |= y < E.VT_TOP_END                                                 # the counter lines at the top left
        ok[540:] |= y < 100                                                       # the badge
        assert ok.all(), (lo, hi, y, np.nonzero(~ok)[0][:8])
        assert (row_c[:6] != 0).any()                                             # the stub is drawn
    for y, y0, lab in E.vscale_labels(cfg):
        box = scr[E.PANEL_Y0 + y0:E.PANEL_Y0 + y0 + 14, E.PANEL_X0 + 8:E.PANEL_X0 + 8 + 7 * len(lab)]
        assert (box.max(-1) > 100).any(), lab                                      # text pixels (the labels are grey 0x808080)
    # the scale text under the plot, clear of the button row
    st = scr[E.PANEL_Y0 + E.PANEL_H + 8:E.PANEL_Y0 + E.PANEL_H + 22, E.PANEL_X0 + 6:E.PANEL_X0 + 6 + 7 * len(E.scale_text(cfg))]
    assert (st.max(-1) > 100).any()


def test_scale_does_not_touch_overlay_badge_buttons_or_mask_label(eye_shot):
    """On a rendered screen the scale occupies x < 100 (labels) / x < 110 (the note) of the plot's left edge; the ISO mask label sits
    in the right margin; the badge and buttons keep their pixels (the scale never draws there)."""
    cfg = dataclasses.replace(E.EyeConfig.defaults(), flags=E.FLAG_AUTO_OFF, display=0)      # guides on (off in the defaults since ui-restyle v6): the Mask label is a guide
    scr = _shot_blank(eye_shot, cfg)
    ref = _shot_blank(eye_shot, dataclasses.replace(cfg, v_min_mv=-1000, v_max_mv=3000))
    assert np.array_equal(scr, ref)
    for y, y0, lab in E.vscale_labels(cfg):
        assert 8 + 7 * len(lab) < 282
    first, step, n = E.vticks(cfg)
    texts = E.panel_rgb(np.zeros((E.MAP_H, E.MAP_W), np.int64), cfg)[1]
    mask_lab = next(t for t in texts if t[3].startswith("Mask "))
    assert mask_lab[3] == "Mask 0.50-0.90V ISO|r"
    x0 = mask_lab[0] - 7 * len(mask_lab[3].removesuffix("|r"))
    assert x0 > 100 + 8                                                           # nowhere near the scale on the left
    # the button row and the Auto-setup / badge area are untouched by the scale: the same pixels with a different range's scale
    other = _shot_blank(eye_shot, dataclasses.replace(cfg, v_min_mv=-300, v_max_mv=1900))
    # (the tick lines run to the plot's bottom edge under the button row, which is painted after them: only their dim dots differ)
    dd = np.abs(scr[432:, 282:] - other[432:, 282:]).max(-1) > 0
    assert dd.sum() < 400 and max(scr[432:, 282:][dd].max(), other[432:, 282:][dd].max()) <= 80
    assert np.array_equal(scr[:49, :], other[:49, :])                             # the screen above the plot: untouched
    # the badge / legend corner: only the dim tick dots differ (the badge, painted after, covers them)
    dd = np.abs(scr[49:100, 530:] - other[49:100, 530:]).max(-1) > 0
    assert max(scr[49:100, 530:][dd].max(), other[49:100, 530:][dd].max()) <= 80
