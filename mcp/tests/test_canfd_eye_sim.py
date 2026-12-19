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
                        (E.EyeConfig(mask=E.M_MASK, mask_shape=2, mask_hw_pm=150, mask_margin_pct=100,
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
    for what, first, detail in ((2, 0, 0), (0, 200, 2)):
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
    assert (t.source, t.edge, t.mode, t.pretrigger_samples, t.total_samples) == (0, 0, 0, E.PRESET_PRE,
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
        scope.eye_set_cfg(dataclasses.replace(c, mask=E.M_PERSIST, flags=4))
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
