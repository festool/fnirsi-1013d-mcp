"""The CAN FD eye (canfd-p4, caps bit 30 CANFD_EYE, row 79, no minor of its own): EYE_* 0x0600..0x0604 in the protocol tables, the simulator's model
(the Python reference engine fed by synthetic CAN FD traffic at the live time base and channel scales), the host client
and the four MCP tools."""

from __future__ import annotations

import base64
import dataclasses
import itertools
import json
import struct

import pytest
from test_server import client_for

from fnirsi1013d import canfd_eye as E
from fnirsi1013d import protocol as P
from fnirsi1013d.scope import DeviceError, Scope, ScopeError


def auto_off(s: Scope) -> None:
    """Auto setup off (CFG flags bit 1 under PERSIST): a start keeps the settings the test made."""
    c = s.eye_get_cfg()
    s.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST, effects=0, flags=c.flags | E.FLAG_AUTO_OFF))


def setup_bus(s: Scope, ui_index: int = 26) -> None:
    """CH1 / CH2 at 1 V/div (40 mV per code), 20 ns per sample, a 16,000-sample record; auto setup off."""
    auto_off(s)
    for ch in (0, 1):
        s.set_channel(ch, range_index=2, enable=True)
    s.set_timebase(ui_index=ui_index)
    s.set_trigger(total_samples=16000, pretrigger_samples=8000)


# --- protocol tables ----------------------------------------------------------------------------------------


def test_eye_constants():
    C = P.Cmd
    assert [int(c) for c in (C.EYE_GET_CFG, C.EYE_SET_CFG, C.EYE_CTRL, C.EYE_GET_RESULT, C.EYE_READ_MAP)] == \
        list(range(0x0600, 0x0605))
    assert P.Caps.CANFD_EYE == 1 << 30 and P.EYE_FIRST_MINOR == 36 <= P.PROTO_MINOR
    assert (P.Caps.UI_CONTROL, P.Caps.UI_DISPLAY, P.Caps.REBOOT) == (1 << 28, 1 << 29, 1 << 31)
    for c in (C.EYE_GET_CFG, C.EYE_SET_CFG, C.EYE_CTRL, C.EYE_GET_RESULT, C.EYE_READ_MAP):
        assert P.CMD_CAP[c] == P.Caps.CANFD_EYE
    assert [P.REQUEST_SIZES[c] for c in (C.EYE_GET_CFG, C.EYE_SET_CFG, C.EYE_CTRL, C.EYE_GET_RESULT,
                                         C.EYE_READ_MAP)] == [0, 64, 4, 0, 8]
    assert {C.EYE_GET_CFG, C.EYE_GET_RESULT, C.EYE_READ_MAP} <= P.LOG_ALLOWED
    assert C.EYE_SET_CFG not in P.LOG_ALLOWED and C.EYE_CTRL not in P.LOG_ALLOWED
    assert P.DisplayMode(6) == P.DisplayMode.CANFD_EYE
    assert E.MAP_REQ.size == 8 and E.MAP_HDR.size == 16
    assert 16 + E.MAP_ROWS_MAX * E.MAP_W * 2 <= 66560 < 16 + (E.MAP_ROWS_MAX + 1) * E.MAP_W * 2 + 66560


def test_merge_cfg_rules():
    cur = E.EyeConfig.defaults()
    assert E.merge_cfg(cur, E.EyeConfig(mask=1 << 13))[2] == 0
    assert E.merge_cfg(cur, E.EyeConfig(mask=E.M_PERSIST, effects=1))[2] == 4
    n, eff, bad = E.merge_cfg(cur, E.EyeConfig(mask=0))
    assert bad is None and eff == 0 and n == cur
    n, eff, _ = E.merge_cfg(cur, E.EyeConfig(mask=E.M_PERSIST | E.M_SP_TOL, persist=3, sp_tol_ppm=0))
    assert eff == 0 and (n.persist, n.sp_tol_ppm, n.threshold_mv) == (3, 0, 700)
    n, eff, _ = E.merge_cfg(cur, E.EyeConfig(mask=E.M_SAMPLE_POINT, sp_nominal_pm=700, sp_data_pm=700))
    assert eff == E.E_COUNTS_CLEARED
    assert E.merge_cfg(cur, E.EyeConfig(mask=E.M_RATES | E.M_PHASE, data_bps=0, phase=1))[2] == 16
    n, eff, _ = E.merge_cfg(cur, E.EyeConfig(mask=E.M_DEFAULTS | E.M_PROBE | E.M_PERSIST, probe=2, persist=1))
    assert eff == E.E_MAP_CLEARED | E.E_COUNTS_CLEARED and (n.probe, n.threshold_mv, n.persist) == (2, 2150, 1)
    cur1 = dataclasses.replace(cur, probe=1)
    assert E.merge_cfg(cur1, E.EyeConfig(mask=E.M_DEFAULTS, probe=0))[0].threshold_mv == 2850
    for off in (0, 4, 16, 38, 60):
        assert E.cfg_error_text(off) and "offset" not in E.cfg_error_text(off)


# --- simulator and client ---------------------------------------------------------------------------------


def test_caps_gate(sim_factory):
    s = Scope.connect(sim_factory(canfd_eye=False).url)
    try:
        assert not s.has_eye and not s.info.caps & P.Caps.CANFD_EYE
        with pytest.raises(ScopeError, match="CANFD_EYE"):
            s.eye_result()
        with pytest.raises(DeviceError) as e:  # without the bit the client refuses before sending
            s._req(P.Cmd.EYE_GET_RESULT)
        assert e.value.status == P.Status.E_UNSUPPORTED
    finally:
        s.close()
    s = Scope.connect(sim_factory(proto_minor=35).url)  # builds below 1.36 have no eye
    try:
        assert not s.has_eye
    finally:
        s.close()


def test_cfg_roundtrip_and_errors(scope):
    assert scope.has_eye and scope.info.proto_minor == P.PROTO_MINOR  # gated on the bit (no minor of its own)
    c = scope.eye_get_cfg()
    assert c.mask == E.M_ALL and c.effects == 0 and c == dataclasses.replace(E.EyeConfig.defaults(), mask=E.M_ALL)
    out = scope.eye_set_cfg(E.EyeConfig(mask=E.M_RATES | E.M_PHASE, nominal_bps=1_000_000, data_bps=5_000_000,
                                        phase=1))
    assert (out.nominal_bps, out.data_bps, out.phase, out.effects) == (1_000_000, 5_000_000, 1, 3)
    assert out.threshold_mv == 700  # untouched groups keep their values
    for req, detail in ((E.EyeConfig(mask=1 << 15), 0), (E.EyeConfig(mask=E.M_PERSIST, effects=2), 4),
                        (E.EyeConfig(mask=E.M_LEVELS, threshold_mv=700, band_lo_mv=900, band_hi_mv=900), 26),
                        (E.EyeConfig(mask=E.M_MASK, mask_shape=2, mask_hw_pm=200, mask_margin_pct=100,
                                     mask_hh_mv=300), 38)):
        with pytest.raises(DeviceError) as e:
            scope.eye_set_cfg(req)
        assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, detail)
    assert scope.eye_get_cfg().data_bps == 5_000_000  # nothing changed by the refused requests
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.EYE_SET_CFG, bytes(60))
    assert e.value.status == P.Status.E_BAD_LEN


def test_live_accumulation_pass(sim, scope):
    setup_bus(scope)
    r = scope.eye_result()
    assert r.state == E.ST_OFF and r.captures == 0
    assert scope.status().display_mode == P.DisplayMode.SCOPE
    r = scope.eye_ctrl(E.A_START)
    assert r.state == E.ST_RUNNING and r.captures == 2  # the start's poll folded eye_per_poll captures
    assert scope.status().display_mode == P.DisplayMode.CANFD_EYE
    assert scope.get_view().display_mode == 6
    seen = []
    for _ in range(6):
        r = scope.eye_result()
        seen.append((r.captures, r.wfm_tested, r.uis_tested, r.seq))
    # cumulative in real time: every poll adds captures, tested waveforms and bits
    assert all(b[0] == a[0] + 2 and b[2] > a[2] and b[3] > a[3] for a, b in itertools.pairwise(seen))
    d = r.describe()
    assert d["verdict"] == "PASS" and r.mask_hits == 0 and r.wfm_failed == 0 and not d["warnings"]
    assert 1800 <= r.eye_height_mv <= 2100 and r.eye_width_pm > 850
    assert r.sp_lo_pm < 100 and r.sp_hi_pm > 900 and r.sp_rec_pm == 800
    assert abs(r.rate_ppm) < 2000 and r.spu_x10 == 1000
    hdr, m = scope.eye_read_map()
    assert m.shape == (200, 364) and int(m.max()) == hdr["max"] == r.map_max > 0 and not hdr["torn"]
    assert hdr["seq"] == r.seq
    assert m[:, :182].sum() > 0 and m[:, 182:].sum() > 0
    _, cols = scope.eye_col_stats()
    assert len(cols) == 182 and int(cols["total"].sum()) > 0
    # pause: nothing more folds; resume; reset clears; exit leaves the view, the data stays readable
    assert scope.eye_ctrl(E.A_PAUSE).state == E.ST_PAUSED
    n = scope.eye_result().captures
    assert scope.eye_result().captures == n
    assert scope.eye_ctrl(E.A_START).captures == n + 2
    r = scope.eye_ctrl(E.A_EXIT)
    assert r.state == E.ST_OFF and r.captures == n + 2
    assert scope.status().display_mode == P.DisplayMode.SCOPE
    assert scope.eye_read_map()[1].sum() > 0
    r = scope.eye_ctrl(E.A_RESET)
    assert r.captures == 0 and r.map_max == 0 and r.verdict == E.V_NONE and r.state == E.ST_OFF


def test_data_phase_glitches_fail_and_stop(sim, scope):
    setup_bus(scope, ui_index=28)  # 5 ns per sample
    sim.device.eye_set_signal(glitch_prob=0.5)
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_PHASE | E.M_CRITERION, phase=1, criterion=E.CRIT_WAVEFORMS,
                                  fail_limit=0, flags=E.FLAG_STOP_ON_FAIL))
    scope.eye_ctrl(E.A_START)
    for _ in range(30):
        r = scope.eye_result()
        if r.state == E.ST_DONE:
            break
    assert r.state == E.ST_DONE and r.verdict == E.V_FAIL and r.wfm_failed == 1 and r.mask_hits > 0
    n = r.captures
    assert scope.eye_result().captures == n  # done: nothing folds until a reset
    r = scope.eye_ctrl(E.A_RESET)
    assert r.state == E.ST_RUNNING and r.captures == 0


def test_warnings_and_view_rules(sim, scope):
    auto_off(scope)
    for ch in (0, 1):
        scope.set_channel(ch, range_index=2)
    scope.set_timebase(ui_index=22)  # 500 ns per sample: 4 samples per nominal bit
    r = scope.eye_ctrl(E.A_START)
    assert r.warn & E.W_FEW_SPU and r.spu_x10 == 40
    scope.set_channel(1, enable=False)
    r = scope.eye_result()
    assert r.warn == E.W_CH_OFF
    scope.set_channel(1, enable=True)
    scope.set_channel(0, range_index=5)  # 0.1 V/div: CANH clips
    scope.set_timebase(ui_index=26)
    assert scope.eye_result().warn & E.W_CLIPPED
    # a display mode from SET_VIEW leaves the eye view; start again from the spectrum closes it
    scope.set_view(display_mode=1)
    assert scope.eye_result().state == E.ST_OFF
    assert scope.status().display_mode == P.DisplayMode.SPECTRUM
    scope.eye_ctrl(E.A_START)
    assert scope.status().display_mode == P.DisplayMode.CANFD_EYE
    assert not sim.device.spec_active
    # roll leaves it as well
    scope.set_timebase(ui_index=3)
    assert scope.eye_result().state == E.ST_OFF
    with pytest.raises(DeviceError) as e:
        scope.eye_ctrl(9)
    assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, 0)


def test_read_map_requests(scope):
    def raw(what, first, n):
        return scope._req(P.Cmd.EYE_READ_MAP, E.MAP_REQ.pack(what, 0, first, n, 0))

    hdr, rows = E.unpack_map_rows(raw(0, 150, 0))
    assert (hdr["first_row"], hdr["nrows"], rows.shape) == (150, 50, (50, 364))
    assert E.unpack_map_rows(raw(0, 0, 200))[0]["nrows"] == E.MAP_ROWS_MAX
    for what, first, detail in ((3, 0, 0), (0, 200, 2)):
        with pytest.raises(DeviceError) as e:
            raw(what, first, 1)
        assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, detail)
    b = raw(1, 0, 0)
    assert len(b) == 16 + 182 * 12 and struct.unpack_from("<HHHH", b) == (364, 200, 0, 182)


# --- MCP tools --------------------------------------------------------------------------------------------


@pytest.fixture
def anyio_backend():
    return "asyncio"


@pytest.mark.anyio
async def test_tools(sim_factory, tmp_path):
    srv = sim_factory()
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_set_timebase", sample_rate="50MS/s")
        await c.call("scope_set_trigger", total_samples=16000)
        r = await c.call("scope_canfd_eye_config")
        assert r["config"]["nominal_bps"] == 500_000 and r["effects"] == [] and r["applied"] is None
        assert r["config"]["auto_setup"] == "on"
        r = await c.call("scope_canfd_eye_config", auto_setup=False)
        assert r["config"]["auto_setup"] == "off" and r["effects"] == []
        assert any("unverified" in x for x in r["caveats"])
        r = await c.call("scope_canfd_eye_config", nominal_bps=500_000, data_bps=2_000_000, mask="rect",
                         mask_half_width_pct=10, sample_point_pct=75, criterion="waveforms", test_waveforms=6)
        cfg = r["config"]
        assert cfg["mask"]["shape"] == "rect" and cfg["mask"]["half_width_ui"] == 0.1
        assert cfg["sample_point_pct"]["nominal"] == 75 and cfg["test_waveforms"] == 6
        assert r["effects"] == ["MAP_CLEARED", "COUNTS_CLEARED"]
        assert r["suggested_sample_rate"]["sample_rate_hz"] == 50_000_000
        r = await c.call("scope_canfd_eye_config", persistence="5s")
        assert r["effects"] == [] and r["config"]["persistence"] == "5s" and r["config"]["mask"]["shape"] == "rect"
        assert "the band's upper edge" in await c.fails("scope_canfd_eye_config", band_mv=[900, 500])
        r = await c.call("scope_canfd_eye_control", action="start")
        assert r["result"]["state"] == "running" and r["applied"] == {"action": "start"}
        assert r["auto_setup"] == {"enabled": False, "status": {"bits": [], "text": ""}, "changed": {}}
        for _ in range(3):
            r = await c.call("scope_canfd_eye_result")
        res = r["result"]
        assert res["state"] == "done" and res["verdict"] == "PASS" and res["waveforms"]["tested"] == 6
        assert any("test ended" in x for x in r["caveats"])
        r = await c.call("scope_canfd_eye_result", columns=True)
        assert len(r["columns"]["min_high_mv"]) == 182
        img = await c.session.call_tool("scope_canfd_eye_image", {})
        assert not img.isError and img.content[0].type == "image"
        assert base64.b64decode(img.content[0].data)[:8] == b"\x89PNG\r\n\x1a\n"
        nums = json.loads(img.content[1].text)
        assert nums["result"]["verdict"] == "PASS" and img.structuredContent["result"]["captures"] >= 6
        r = await c.call("scope_canfd_eye_control", action="reset")
        assert r["result"]["captures"] == 0 and r["result"]["state"] == "running"  # done -> running
        r = await c.call("scope_canfd_eye_config", defaults=True, probe="ch2")
        assert r["config"]["probe"] == "ch2" and r["config"]["threshold_mv"] == 2150
        r = await c.call("scope_canfd_eye_control", action="exit")
        assert r["result"]["state"] == "off"
        assert (await c.call("scope_status"))["display_mode"] == "scope"


@pytest.mark.anyio
async def test_tools_without_cap(sim_factory, tmp_path):
    async with client_for(sim_factory(canfd_eye=False), tmp_path) as c:
        assert "CANFD_EYE" in await c.fails("scope_canfd_eye_result")
        assert "CANFD_EYE" in await c.fails("scope_canfd_eye_control", action="start")


# --- canfd-render auto setup ------------------------------------------------------------------------------------------


def test_auto_setup_preset_and_levels(sim, scope):
    """Start from off with auto setup on (the default): the preset on the simulated scope, then the levels from the
    bus and the trigger level; a resume changes nothing; off leaves the settings."""
    for ch in (0, 1):
        scope.set_channel(ch, range_index=2, enable=True)
    scope.set_timebase(ui_index=22)
    scope.set_trigger(total_samples=4000, pretrigger_samples=200, mode=1, source=1, edge=1)
    scope.set_decim("cic2")
    scope.stop()
    c = scope.eye_get_cfg()
    assert not c.flags & E.FLAG_AUTO_OFF and c.auto_status == 0
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_LEVELS, threshold_mv=1500, band_lo_mv=1400, band_hi_mv=1600))
    r = scope.eye_ctrl(E.A_START)
    assert r.state == E.ST_RUNNING
    t, tb = scope.get_trigger(cached=False), scope.get_timebase(cached=False)
    assert (t.source, t.edge, t.mode, t.pretrigger_samples, t.total_samples) == (0, 0, 0, E.preset_pretrigger(500_000),
                                                                                 E.PRESET_TOTAL)
    assert tb.timeperdiv_index == E.PRESET_TIMEBASE and tb.sample_rate_hz == 200_000_000
    assert scope.get_decim().filter == 0 and scope.status().run_state == P.RunState.RUN
    c = scope.eye_get_cfg()
    # the start's poll already folded captures: the levels are measured (0 / 2 V differential in the model)
    assert c.auto_status == E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER, E.auto_status_describe(c.auto_status)
    assert 850 <= c.threshold_mv <= 1150 and 150 <= c.hysteresis_mv <= 250
    assert c.band_lo_mv < c.threshold_mv < c.band_hi_mv
    # the trigger level: CH1 (CANH) midway between its recessive and dominant codes, written once
    lvl = scope.get_trigger(cached=False).level
    assert lvl == sim.device.eye.auto_trig_code and sim.device.eye.auto_trig_new == 0
    luts = E.code_mv_lut(sim.device.uv_q8(0), sim.device.zero_q8(0))
    assert 2800 <= luts[lvl] <= 3200, int(luts[lvl])     # CANH 2.5 V recessive, 3.5 V dominant
    for _ in range(4):
        r = scope.eye_result()
    assert r.wfm_tested > 0 and r.verdict == E.V_PASS
    # resume: the preset is not applied again
    scope.eye_ctrl(E.A_PAUSE)
    scope.set_trigger(total_samples=8000)
    scope.eye_ctrl(E.A_START)
    assert scope.get_trigger(cached=False).total_samples == 8000
    # off: a start from off keeps the settings; status 0
    scope.eye_ctrl(E.A_EXIT)
    auto_off(scope)
    scope.eye_ctrl(E.A_START)
    assert scope.get_trigger(cached=False).total_samples == 8000 and scope.eye_get_cfg().auto_status == 0


@pytest.mark.parametrize("dom,rec,ring", [(2.3, 0.0, 0.1), (2.97, 0.13, 0.3), (4.0, 0.0, 0.3)])
def test_auto_range_follows_the_dominant_rail(scope_of, dom, rec, ring):
    """fw 0.4.11, bench (RPi, one termination off: dominant 2.97 V differential): the display range, not only the threshold,
    comes from the measured levels, so the dominant rail does not sit at the top edge under the note and the statistics. Buses of
    2.3 / 2.97 / 4.0 V: half a swing (300 mV at least) beyond each level, the threshold and mask on the middle, PASS."""
    srv, scope = scope_of(eye_signal={"dominant_v": dom, "recessive_v": rec, "ring_amp": ring, "noise_mv": 12})
    to_rel(scope)
    c = start_and_poll(scope, range_index=1)
    assert c.auto_status & E.AUTO_LEVELS and not c.flags & E.FLAG_RANGE_HAND
    hi, lo = int(dom * 1000), int(rec * 1000)
    room = max(0.45 * (hi - lo), 300)
    assert c.v_max_mv >= hi + room and c.v_min_mv <= lo - room, (c.v_min_mv, c.v_max_mv)
    assert abs(c.threshold_mv - (hi + lo) / 2) < 0.12 * (hi - lo) and c.mask_vc_mv == c.threshold_mv
    # the rail is well inside the picture: not in the top 15 % of the map
    assert (c.v_max_mv - hi) / (c.v_max_mv - c.v_min_mv) > 0.15
    for _ in range(6):
        r = scope.eye_result()
    assert r.wfm_tested > 0 and r.verdict == E.V_PASS


def test_auto_range_set_by_hand_is_kept(scope_of):
    """A range set by hand (MCP range_mv / the host) stays through the next Auto start; levels and mask are still measured;
    the defaults give it back."""
    srv, scope = scope_of(eye_signal={"dominant_v": 2.97, "recessive_v": 0.13, "noise_mv": 12})
    c = scope.eye_get_cfg()
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RANGE, v_min_mv=-500, v_max_mv=3300))
    assert scope.eye_get_cfg().flags & E.FLAG_RANGE_HAND
    c = start_and_poll(scope, range_index=1)
    assert c.auto_status & E.AUTO_LEVELS and (c.v_min_mv, c.v_max_mv) == (-500, 3300) and c.flags & E.FLAG_RANGE_HAND
    assert abs(c.threshold_mv - 1550) < 150
    scope.eye_ctrl(E.A_EXIT)
    c = scope.eye_get_cfg()
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_DEFAULTS))
    assert not scope.eye_get_cfg().flags & E.FLAG_RANGE_HAND
    c = start_and_poll(scope, range_index=1)
    assert c.auto_status & E.AUTO_LEVELS and c.v_max_mv >= 4300


def test_auto_setup_cancel_by_hand(sim, scope):
    """Levels set by hand while measuring end it (CANCELLED); the status is never taken from a request."""
    sim.device.eye_set_signal(dominant_v=2.0)
    for ch in (0, 1):
        scope.set_channel(ch, range_index=2, enable=True)
    c = scope.eye_get_cfg()
    c.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
    sim.device.eye.cfg = c                                # as right after a start, before a capture folded
    out = scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_LEVELS, auto_status=0x7F, threshold_mv=800,
                                                band_lo_mv=600, band_hi_mv=1000))
    assert out.auto_status == E.AUTO_PRESET | E.AUTO_CANCELLED and out.threshold_mv == 800
    with pytest.raises(DeviceError) as e:
        scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST, flags=0x40))
    assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, 53)


@pytest.mark.anyio
async def test_tools_auto_setup_and_capture_keeps_run(sim_factory, tmp_path):
    srv = sim_factory()
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_set_trigger", total_samples=4000)
        r = await c.call("scope_canfd_eye_control", action="start")
        a = r["auto_setup"]
        assert a["enabled"] and "preset" in a["status"]["bits"]
        assert a["changed"]["total_samples"] == [4000, E.PRESET_TOTAL]
        assert a["changed"]["sample_rate_hz"][1] == 200_000_000
        assert any(x.startswith("auto setup changed the acquisition") for x in r["caveats"])
        assert r["config"]["auto_setup"] == "on" and "levels" in r["config"]["auto_status"]["bits"]
        # a host single while the eye view shows: RUN comes back (the eye keeps folding)
        r = await c.call("scope_capture", channels=["CH1"])
        assert any("RUN was restored" in x for x in r["caveats"])
        assert not any("now in STOP" in x for x in r["caveats"])
        assert (await c.call("scope_status"))["run_state"] == "RUN"
        n = (await c.call("scope_canfd_eye_result"))["result"]["captures"]
        assert (await c.call("scope_canfd_eye_result"))["result"]["captures"] > n
        # resume and status do not report a preset
        await c.call("scope_canfd_eye_control", action="pause")
        r = await c.call("scope_canfd_eye_control", action="resume")
        assert "auto_setup" not in r
        # outside the eye view a capture leaves STOP as before
        await c.call("scope_canfd_eye_control", action="exit")
        r = await c.call("scope_capture", channels=["CH1"])
        assert any("now in STOP" in x for x in r["caveats"])


@pytest.fixture
def scope_of(sim_factory):
    """(simulator, Scope) for a SimConfig given as keywords."""
    opened = []

    def make(**kw):
        srv = sim_factory(**kw)
        s = Scope.connect(srv.url)
        opened.append(s)
        return srv, s

    yield make
    for s in opened:
        s.close()


# --- canfd-render auto setup P3: the data rate from the bus -------------------------------------------------------------

LV = E.AUTO_PRESET | E.AUTO_LEVELS | E.AUTO_TRIGGER


def to_rel(scope: Scope) -> E.EyeConfig:
    """fw 0.4.16: the tests of what Auto setup does to the mask run in Auto-Track (the 0.4.7 .. 0.4.15 mask, kept as the reference
    mode): ISO Fixed (the default) never follows the levels (test_iso_fixed_mask_*)."""
    c = scope.eye_get_cfg()
    return scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST, flags=c.flags | E.FLAG_MASK_REL))


def start_and_poll(scope: Scope, polls: int = 12, range_index: int = 2) -> E.EyeConfig:
    """Channels on, auto setup on (the default), start from off, then a few polls (each folds two captures)."""
    for ch in (0, 1):
        scope.set_channel(ch, range_index=range_index, enable=True)
    scope.eye_ctrl(E.A_START)
    for _ in range(polls):
        scope.eye_result()
        if not scope.eye_get_cfg().auto_status & E.AUTO_MEASURING:
            break
    return scope.eye_get_cfg()


@pytest.mark.parametrize("bus,expect", [(8_000_000, 8_000_000), (5_000_000, 5_000_000), (4_000_000, 4_000_000),
                                        (2_000_000, 2_000_000), (1_000_000, 1_000_000)])
def test_auto_rate_from_bus(scope_of, bus, expect):
    """The scope's data_bps is the default 2 Mb/s (what a reboot leaves): Auto setup reads the bus's rate after the
    levels and sets it; the map and counters start again with it."""
    srv, scope = scope_of(eye_signal={"data_bps": bus, "noise_mv": 12})
    c = start_and_poll(scope)
    assert c.data_bps == expect, E.auto_status_describe(c.auto_status)
    assert c.auto_status == LV and E.auto_rate_state(c.auto_status) == "ok"
    for _ in range(4):
        r = scope.eye_result()
    if bus != 1_000_000:       # at 1 Mb/s over a 500 kb/s nominal rate a bit run is two nominal-grid intervals: sparse
        assert r.wfm_tested > 0 and r.verdict == E.V_PASS


def test_defaults_on_a_running_eye_run_auto_setup_again(scope_of):
    """fw 0.4.20 (pc_eye_defaults_rearm): defaults while the eye runs put it back into the auto-configured state, as an exit and a start
    would: status PRESET | MEASURING, the acquisition preset (trigger Auto again), then the levels, the data rate and the data phase from
    the bus. Levels / range / rates / phase in the same request are by hand: nothing is armed. A paused eye is armed, its acquisition kept."""
    srv, scope = scope_of(eye_signal={"data_bps": 5_000_000, "noise_mv": 12})
    c = start_and_poll(scope)
    assert c.auto_status == LV and c.data_bps == 5_000_000 and c.phase == E.PHASE_DATA
    scope.set_trigger(mode=2)                                   # the user's Normal
    out = scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_DEFAULTS, effects=0))
    assert out.phase == E.PHASE_NOMINAL and out.threshold_mv == 700 and out.data_bps == 5_000_000
    assert out.auto_status == E.AUTO_PRESET | E.AUTO_MEASURING
    assert scope.get_trigger(cached=False).mode == 0
    for _ in range(30):
        scope.eye_result()
        if not scope.eye_get_cfg().auto_status & E.AUTO_MEASURING:
            break
    c = scope.eye_get_cfg()
    assert c.auto_status == LV and c.phase == E.PHASE_DATA and c.data_bps == 5_000_000, E.auto_status_describe(c.auto_status)
    assert 850 <= c.threshold_mv <= 1150

    out = scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_DEFAULTS | E.M_LEVELS, effects=0, threshold_mv=800, hysteresis_mv=150,
                                                band_lo_mv=600, band_hi_mv=1000))
    assert not out.auto_status & E.AUTO_MEASURING and out.threshold_mv == 800

    scope.eye_ctrl(E.A_PAUSE)
    scope.set_trigger(mode=2)
    out = scope.eye_set_cfg(dataclasses.replace(out, mask=E.M_DEFAULTS, effects=0))
    assert out.auto_status == E.AUTO_PRESET | E.AUTO_MEASURING and scope.get_trigger(cached=False).mode == 2
    scope.eye_ctrl(E.A_EXIT)
    out = scope.eye_set_cfg(dataclasses.replace(out, mask=E.M_DEFAULTS, effects=0))
    assert not out.auto_status & E.AUTO_MEASURING                # off: a start arms it


def _poll_until(scope, srv, want, polls=40):
    for k in range(polls):
        scope.eye_result()
        if scope.eye_get_cfg().data_bps == want:
            return k + 1
    return polls + 1


def test_rate_watch_follows_a_bus_that_changes_its_rate(scope_of):
    """fw 0.4.9, bench incident: Auto read 5 Mb/s, then the bus went to 8 Mb/s and the eye folded to the 5 Mb/s grid until
    it was left and started again. Now the watch reads the bus again: 8 -> 5 -> 2 Mb/s mid-run, map and counters start
    again with each change, the rate's preset follows; the same bus changes nothing."""
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000, "noise_mv": 12})
    c = start_and_poll(scope)
    assert c.data_bps == 8_000_000 and c.auto_status == LV
    dev = srv.device
    assert dev.eye.reest == 0
    for bus, sp in ((5_000_000, 700), (2_000_000, 750), (8_000_000, 650)):
        srv.device.eye_set_signal(data_bps=bus)
        k = _poll_until(scope, srv, bus)
        assert k <= 40, bus
        c = scope.eye_get_cfg()
        assert c.data_bps == bus and c.auto_status == LV and c.sp_data_pm == sp and c.rate_hand == 0
        assert dev.eye.rate_why == E.RATE_WHY_REEST
        assert scope.eye_result().captures <= 4       # cleared with the change
    assert dev.eye.reest == 3
    for _ in range(10):                               # the same bus: nothing more changes, the map grows
        r = scope.eye_result()
    assert dev.eye.reest == 3 and r.captures > 8 and r.wfm_tested > 0 and r.verdict == E.V_PASS


def test_rate_watch_hand_set_rate_is_only_flagged(scope_of):
    srv, scope = scope_of(eye_signal={"data_bps": 5_000_000, "noise_mv": 12})
    c = scope.eye_get_cfg()
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RATES, effects=0, data_bps=5_000_000))
    c = start_and_poll(scope)
    assert c.data_bps == 5_000_000 and c.auto_status == LV
    srv.device.eye_set_signal(data_bps=8_000_000)
    for _ in range(30):
        scope.eye_result()
    c = scope.eye_get_cfg()
    assert c.data_bps == 5_000_000 and c.auto_status == LV | E.AUTO_RATE_FAIL
    assert srv.device.eye.rate_why == E.RATE_WHY_HAND and srv.device.eye.reest == 0
    assert scope.eye_result().captures > 20           # nothing was cleared
    srv.device.eye_set_signal(data_bps=5_000_000)
    for _ in range(30):
        scope.eye_result()
    assert scope.eye_get_cfg().auto_status == LV      # the bus is back: said no more


def test_auto_rate_clears_the_wrong_grid(scope_of):
    """Captures folded on the 2 Mb/s grid before the rate is known do not stay: the map and counters restart with the
    capture that changes data_bps."""
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000})
    for ch in (0, 1):
        scope.set_channel(ch, range_index=2, enable=True)
    dev = srv.device
    seen = []
    orig = dev.eye.clear_counts

    def spy():
        seen.append((dev.eye.cfg.data_bps, dev.eye.cfg.auto_status))
        orig()
    dev.eye.clear_counts = spy
    scope.eye_ctrl(E.A_START)
    for _ in range(6):
        scope.eye_result()
    # the start (a new test), one clearing for the levels (data_bps still 2 Mb/s, MEASURING), one for the rate (8 Mb/s,
    # MEASURING off)
    assert seen[0][0] == 2_000_000 and seen[0][1] & E.AUTO_LEVELS == 0
    assert seen[1] == (2_000_000, LV | E.AUTO_MEASURING)         # the levels found: still the default rate, rate next
    assert seen[2] == (8_000_000, LV)                              # the rate found: 8 Mb/s, nothing measured any more
    assert len(seen) == 3


def test_auto_rate_hand_set_is_kept(scope_of):
    """A data_bps set by hand is only checked: kept when it differs (RATE_FAIL, nothing cleared), fine when it is the
    bus's; Defaults hand it back."""
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000})
    c = scope.eye_get_cfg()
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RATES, effects=0, data_bps=4_000_000))
    c = start_and_poll(scope)
    assert c.data_bps == 4_000_000 and c.auto_status == LV | E.AUTO_RATE_FAIL
    assert E.auto_rate_state(c.auto_status) == "failed" and srv.device.eye.rate_why == E.RATE_WHY_HAND
    r = scope.eye_result()
    assert r.captures > 3                                       # nothing was cleared by the failure
    # a rate change by hand takes the failure back; the defaults hand the rate to Auto setup again
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RATES, effects=0, data_bps=8_000_000))
    assert scope.eye_get_cfg().auto_status == LV
    scope.eye_ctrl(E.A_EXIT)
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_DEFAULTS, effects=0))
    c = start_and_poll(scope)
    assert c.data_bps == 8_000_000 and c.auto_status == LV


def test_auto_rate_hand_set_equal_and_cancel(scope_of):
    srv, scope = scope_of(eye_signal={"data_bps": 5_000_000})
    c = scope.eye_get_cfg()
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RATES, effects=0, data_bps=5_000_000))
    c = start_and_poll(scope)
    assert c.data_bps == 5_000_000 and c.auto_status == LV      # hand-set and the bus's: no failure
    # a rate set by hand while it is being read ends the reading (CANCELLED, the levels stay)
    scope.eye_ctrl(E.A_EXIT)
    c = scope.eye_get_cfg()
    srv.device.eye.cfg = dataclasses.replace(c, auto_status=LV | E.AUTO_MEASURING, rate_hand=0)
    out = scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RATES, effects=0, data_bps=8_000_000))
    assert out.auto_status == LV | E.AUTO_CANCELLED and E.auto_rate_state(out.auto_status) == "set_by_hand"


def test_auto_rate_no_standard_rate(scope_of):
    """3 Mb/s: no standard rate fits: data_bps stays, RATE_FAIL (no standard rate)."""
    srv, scope = scope_of(eye_signal={"data_bps": 3_000_000})
    c = start_and_poll(scope, polls=30)
    assert c.data_bps == 2_000_000 and c.auto_status == LV | E.AUTO_RATE_FAIL
    assert srv.device.eye.rate_why == E.RATE_WHY_SNAP


@pytest.mark.anyio
async def test_tools_auto_rate(sim_factory, tmp_path):
    srv = sim_factory(eye_signal={"data_bps": 8_000_000})
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        r = await c.call("scope_canfd_eye_control", action="start")
        assert r["config"]["data_bps"] in (2_000_000, 8_000_000)
        assert r["auto_setup"]["data_rate"]["state"] in ("measuring", "ok")
        assert any("reads the data rate from the bus" in x or "reads the data rate" in x for x in r["caveats"])
        for _ in range(4):
            r = await c.call("scope_canfd_eye_result")
        assert r["config"]["data_bps"] == 8_000_000
        assert r["config"]["data_rate"] == {"bps": 8_000_000, "state": "ok"}
        assert "levels" in r["config"]["auto_status"]["bits"] and "data rate matches the bus" in \
            r["config"]["auto_status"]["text"]
        # by hand: a different rate is kept, the config tool says so
        await c.call("scope_canfd_eye_control", action="exit")
        r = await c.call("scope_canfd_eye_config", data_bps=4_000_000)
        assert any("set by hand: Auto setup keeps it" in x for x in r["caveats"])
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(4):
            r = await c.call("scope_canfd_eye_result")
        assert r["config"]["data_bps"] == 4_000_000 and r["config"]["data_rate"]["state"] == "failed"
        assert any("could not be read from the bus" in x for x in r["caveats"])
        assert "rate_fail" in r["config"]["auto_status"]["bits"]
        # defaults hand it back
        await c.call("scope_canfd_eye_control", action="exit")
        await c.call("scope_canfd_eye_config", defaults=True)
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(4):
            r = await c.call("scope_canfd_eye_result")
        assert r["config"]["data_bps"] == 8_000_000 and r["config"]["data_rate"]["state"] == "ok"


@pytest.mark.anyio
async def test_tools_auto_rate_old_firmware(sim_factory, tmp_path):
    """A firmware before 0.4.6 reports LEVELS without a rate stage: no data_rate, no claim in the text."""
    srv = sim_factory(fw_version="0.4.5")
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(3):
            r = await c.call("scope_canfd_eye_result")
        assert "data_rate" not in r["config"] and "data rate" not in r["config"]["auto_status"]["text"]
        r = await c.call("scope_canfd_eye_config", data_bps=4_000_000)
        assert not any("set by hand" in x for x in r["caveats"])


# --- canfd-render rate presets: the settings that depend on the bit rates -----------------------------------------------

@pytest.mark.anyio
async def test_tools_rate_presets(sim_factory, tmp_path):
    """A rate given alone fills the dependent settings from the preset; the answer lists what moved and what is by hand;
    a hand-set value stays through rate changes; restore_preset and defaults give them back (defaults keep the rates)."""
    srv = sim_factory()
    async with client_for(srv, tmp_path) as c:
        r = await c.call("scope_canfd_eye_config")
        assert r["preset"]["by_hand"] == {} and r["preset"]["values"]["sample_point_data_pm"] == 750
        r = await c.call("scope_canfd_eye_config", data_bps=8_000_000)
        assert r["preset"]["applied"] == {"sample_point_data_pm": [750, 650], "sp_tolerance_ppm": [1000, 3000],
                                          "mask_half_width_pm": [150, 100], "mask_corner_pm": [50, 30]}
        assert r["preset"]["by_hand"] == {} and r["config"]["sample_point_pct"]["data"] == 65.0
        assert r["config"]["mask"]["half_width_ui"] == 0.1 and r["config"]["sp_tolerance_ppm"] == 3000
        # by hand: the sample point and the tolerance; they stay through a rate change and are listed
        r = await c.call("scope_canfd_eye_config", phase="data", sample_point_pct=72.5, sp_tolerance_ppm=4000)
        assert set(r["preset"]["by_hand"]) == {"sample_point_data_pm", "sp_tolerance_ppm"}
        assert r["preset"]["by_hand"]["sample_point_data_pm"] == {"value": 725, "preset": 650}
        assert any("set by hand" in x for x in r["caveats"])
        r = await c.call("scope_canfd_eye_config", data_bps=4_000_000)
        assert r["preset"]["values"]["sample_point_data_pm"] == 725 and r["preset"]["values"]["mask_half_width_pm"] == 130
        assert r["preset"]["applied"] == {"mask_half_width_pm": [100, 130], "mask_corner_pm": [30, 45]}
        # one item back to the preset (the 4 Mb/s sample point is 70 %); the other stays
        r = await c.call("scope_canfd_eye_config", restore_preset=["sample_point_data_pm"])
        assert r["preset"]["applied"] == {"sample_point_data_pm": [725, 700]}
        assert list(r["preset"]["by_hand"]) == ["sp_tolerance_ppm"]
        # the same call with a new rate and a restore: the preset of the NEW rate
        r = await c.call("scope_canfd_eye_config", data_bps=5_000_000, restore_preset=["all"])
        assert r["preset"]["by_hand"] == {} and r["preset"]["values"]["sp_tolerance_ppm"] == 2000
        # a value given with a restore wins; the rates stay through defaults, the hand-set values do not
        r = await c.call("scope_canfd_eye_config", restore_preset=["all"], sample_point_pct=60, phase="data")
        assert list(r["preset"]["by_hand"]) == ["sample_point_data_pm"]
        r = await c.call("scope_canfd_eye_config", defaults=True)
        assert r["config"]["data_bps"] == 5_000_000 and r["config"]["nominal_bps"] == 500_000
        assert r["preset"]["by_hand"] == {} and r["preset"]["applied"] == {"sample_point_data_pm": [600, 700]}
        assert r["config"]["sample_point_pct"] == {"nominal": 80.0, "data": 70.0}


@pytest.mark.anyio
async def test_tools_rate_presets_result_lists_by_hand(sim_factory, tmp_path):
    srv = sim_factory()
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_canfd_eye_config", sp_tolerance_ppm=2500)
        r = await c.call("scope_canfd_eye_result")
        assert r["config"]["preset_by_hand"] == ["sp_tolerance_ppm"]


def test_auto_rate_applies_the_rates_preset(scope_of):
    """Estimate, snap, then the preset path: the sample point, tolerance and mask follow the 8 Mb/s found, the map starts
    again; a value set by hand stays."""
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000, "noise_mv": 12})
    c = start_and_poll(scope)
    assert c.data_bps == 8_000_000
    assert (c.sp_data_pm, c.sp_tol_ppm, c.mask_hw_pm, c.mask_corner_pm) == (650, 3000, 100, 30)
    assert E.preset_hand(c) == []
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000, "noise_mv": 12})
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_SAMPLE_POINT, sp_nominal_pm=800, sp_data_pm=725))
    c = start_and_poll(scope)
    assert c.data_bps == 8_000_000 and c.sp_data_pm == 725 and c.mask_hw_pm == 100
    assert E.preset_hand(c) == ["sp_data_pm"]


def test_start_from_off_is_a_new_test(scope_of):
    """Exit keeps the data readable; the next start from off clears the map and counters, a resume does not."""
    srv, scope = scope_of()
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_PERSIST, flags=E.FLAG_AUTO_OFF))
    dev = srv.device
    scope.eye_ctrl(E.A_START)
    for _ in range(3):
        scope.eye_result()
    big = scope.eye_result().captures
    assert big > 0
    scope.eye_ctrl(E.A_EXIT)
    assert scope.eye_result().captures == big                       # readable after the exit
    dev.eye.wfm_tested = 12345
    scope.eye_ctrl(E.A_START)
    assert dev.eye.wfm_tested < 12345                                # cleared by the new start
    scope.eye_ctrl(E.A_PAUSE)
    dev.eye.wfm_tested = 777
    scope.eye_ctrl(E.A_START)                                        # resume
    assert dev.eye.wfm_tested >= 777


# --- fw 0.4.7: Auto setup centres the mask on the levels and shows the data phase once the rate is confirmed ---------------

def test_auto_mask_and_phase_follow_the_bus(scope_of):
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000, "noise_mv": 12})
    c0 = to_rel(scope)
    assert (c0.mask_vc_mv, c0.mask_hh_mv, c0.phase, c0.flags) == (700, 300, 0, E.FLAG_MASK_REL)
    c = start_and_poll(scope)
    assert c.data_bps == 8_000_000 and c.phase == E.PHASE_DATA and not c.flags & (E.FLAG_MASK_HAND | E.FLAG_PHASE_HAND)
    assert c.mask_vc_mv == c.threshold_mv and c.mask_hh_mv > 100
    for _ in range(4):
        r = scope.eye_result()
    assert r.phase == E.PHASE_DATA and r.wfm_tested > 0 and r.verdict == E.V_PASS and r.mask_hits == 0


def test_iso_fixed_mask_is_not_moved_by_auto_setup(scope_of):
    """fw 0.4.16: ISO Fixed (the default, at boot) keeps 0.5 .. 0.9 V through Auto setup, the level watch and a data-rate change;
    the phase still follows the bus."""
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000, "noise_mv": 12})
    c0 = scope.eye_get_cfg()
    assert (c0.mask_vc_mv, c0.mask_hh_mv, c0.phase, c0.flags) == (700, 200, 0, 0)
    c = start_and_poll(scope)
    assert c.data_bps == 8_000_000 and c.phase == E.PHASE_DATA and c.auto_status & E.AUTO_LEVELS
    assert (c.mask_vc_mv, c.mask_hh_mv) == (E.ISO_VC_MV, E.ISO_HH_MV) and not c.flags & (E.FLAG_MASK_HAND | E.FLAG_MASK_REL)
    srv.device.eye_set_signal(dominant_v=2.97, recessive_v=0.13)       # the bus changes: the level watch measures again
    _poll_levels(scope, 1550)
    c = scope.eye_get_cfg()
    assert abs(c.threshold_mv - 1550) < 100 and (c.mask_vc_mv, c.mask_hh_mv) == (700, 200)


def test_auto_keeps_a_hand_set_mask_and_phase(scope_of):
    srv, scope = scope_of(eye_signal={"data_bps": 8_000_000, "noise_mv": 12})
    to_rel(scope)
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_MASK, mask_shape=E.MASK_HEX, mask_hw_pm=150, mask_corner_pm=50,
                                  mask_vc_mv=300, mask_hh_mv=100, mask_margin_pct=0))
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_PHASE, phase=E.PHASE_NOMINAL))      # the same phase: not a choice
    c = scope.eye_get_cfg()
    assert c.flags & E.FLAG_MASK_HAND and not c.flags & E.FLAG_PHASE_HAND
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST))                # read-only bits in a request: ignored
    c = start_and_poll(scope)
    assert (c.mask_vc_mv, c.mask_hh_mv) == (300, 100) and c.phase == E.PHASE_DATA
    # a phase chosen by hand stays; defaults hand both back and the next start sets them again
    scope.eye_ctrl(E.A_EXIT)
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_RATES | E.M_PHASE, nominal_bps=500_000, data_bps=8_000_000,
                                  phase=E.PHASE_NOMINAL))
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_PHASE, phase=E.PHASE_DATA))
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_PHASE, phase=E.PHASE_NOMINAL))
    assert scope.eye_get_cfg().flags & E.FLAG_PHASE_HAND
    c = start_and_poll(scope)
    assert c.phase == E.PHASE_NOMINAL
    scope.eye_ctrl(E.A_EXIT)
    scope.eye_set_cfg(E.EyeConfig(mask=E.M_DEFAULTS))
    c = scope.eye_get_cfg()
    assert c.flags == 0 and (c.mask_vc_mv, c.mask_hh_mv, c.phase) == (700, 200, 0) and c.data_bps == 8_000_000   # ISO again
    c = start_and_poll(scope)
    assert (c.mask_vc_mv, c.mask_hh_mv) == (700, 200) and c.phase == E.PHASE_DATA
    scope.eye_ctrl(E.A_EXIT)
    to_rel(scope)                                                               # Auto-Track: Auto setup gives the mask back to the levels
    c = start_and_poll(scope)
    assert c.mask_vc_mv == c.threshold_mv


@pytest.mark.anyio
async def test_tools_mask_and_phase_marks(sim_factory, tmp_path):
    srv = sim_factory(eye_signal={"data_bps": 8_000_000})
    async with client_for(srv, tmp_path) as c:
        await c.call("scope_set_channel", channel="CH1", volts_per_div=1.0)
        await c.call("scope_set_channel", channel="CH2", volts_per_div=1.0, enabled=True)
        r = await c.call("scope_canfd_eye_config", mask_mode="auto_track")   # fw 0.4.16: the mask follows only in Auto-Track
        assert r["config"]["mask"]["mode"] == "auto_track" and "MAP_CLEARED" in r["effects"]
        await c.call("scope_canfd_eye_control", action="start")
        for _ in range(5):
            r = await c.call("scope_canfd_eye_result")
        assert r["config"]["phase"] == "data" and r["config"]["phase_set_by"].startswith("auto")
        assert r["config"]["mask_set_by"].startswith("auto") and r["config"]["mask_mode"] == "auto_track"
        assert any("centred the keep-out mask" in x for x in r["caveats"])
        assert any("shows the data phase" in x for x in r["caveats"])
        await c.call("scope_canfd_eye_control", action="exit")
        r = await c.call("scope_canfd_eye_config", mask_centre_mv=1000, phase="nominal")
        assert r["config"]["mask_set_by"] == "hand" and r["config"]["phase_set_by"] == "hand"
        assert any("mask centre / half height were set by hand" in x for x in r["caveats"])
        assert any("phase was set by hand" in x for x in r["caveats"])
        r = await c.call("scope_canfd_eye_config", defaults=True)
        assert r["config"]["mask_set_by"].startswith("the ISO Fixed") and r["config"]["phase_set_by"].startswith("auto")
        assert r["config"]["mask"]["mode"] == "iso_fixed" and r["config"]["mask"]["centre_mv"] == 700   # defaults restore ISO


def _poll_levels(scope, want_thr, tol=150, polls=40):
    for k in range(polls):
        scope.eye_result()
        if abs(scope.eye_get_cfg().threshold_mv - want_thr) < tol:
            return k + 1
    return polls + 1


def test_level_watch_follows_a_bus_whose_levels_change(scope_of):
    """fw 0.4.12, bench 2026-12-20: Auto measured the terminated bus (dominant 2.3 V), then a termination was taken off
    (2.97 V): the eye kept threshold 1.2 V and the range -1100 .. 3500, the rail near its top edge. Now the watch measures
    the levels again (threshold, hysteresis, band, mask, range, trigger level; map and counters start again; note
    're-measured levels'): 2.3 -> 2.97 -> 2.3 V mid-run; the same bus changes nothing; hand-set range / mask stay."""
    srv, scope = scope_of(eye_signal={"dominant_v": 2.3, "noise_mv": 12, "ring_amp": 0.1})
    to_rel(scope)
    c = start_and_poll(scope)
    assert c.auto_status & E.AUTO_LEVELS and abs(c.threshold_mv - 1150) < 100 and c.v_max_mv <= 3500
    dev = srv.device
    assert dev.eye.relv == 0
    trig0 = dev.eye.auto_trig_code
    for dom, rec in ((2.97, 0.13), (2.3, 0.0)):
        dev.eye_set_signal(dominant_v=dom, recessive_v=rec)
        want = 500 * (dom + rec)
        assert _poll_levels(scope, want) <= 40, dom
        c = scope.eye_get_cfg()
        hi = int(dom * 1000)
        assert c.auto_status & E.AUTO_LEVELS and not c.auto_status & E.AUTO_MEASURING
        assert c.v_max_mv >= hi + max(0.35 * hi, 300) and c.mask_vc_mv == c.threshold_mv
        assert dev.eye.rate_why == E.RATE_WHY_RELV
        assert scope.eye_result().captures <= 4        # cleared with the change
    assert dev.eye.relv == 2
    assert dev.eye.auto_trig_code != 0 and dev.eye.auto_trig_new == 0 and trig0 != 0
    for _ in range(10):                                  # the same bus: nothing more changes, the map grows
        r = scope.eye_result()
    assert dev.eye.relv == 2 and r.captures > 8 and r.wfm_tested > 0 and r.verdict == E.V_PASS
    # hand-set range and mask stay
    scope.eye_ctrl(E.A_EXIT)
    c = scope.eye_get_cfg()
    scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_RANGE | E.M_MASK, v_min_mv=-400, v_max_mv=3300, mask_vc_mv=1000,
                                          mask_hh_mv=200))
    dev.eye_set_signal(dominant_v=2.3, recessive_v=0.0)
    c = start_and_poll(scope)
    assert c.auto_status & E.AUTO_LEVELS and (c.v_min_mv, c.v_max_mv) == (-400, 3300)
    n0 = dev.eye.relv
    dev.eye_set_signal(dominant_v=2.97, recessive_v=0.13)
    assert _poll_levels(scope, 1550) <= 40
    c = scope.eye_get_cfg()
    assert dev.eye.relv == n0 + 1 and (c.v_min_mv, c.v_max_mv) == (-400, 3300) and (c.mask_vc_mv, c.mask_hh_mv) == (1000, 200)
