"""GET/SET_DISPLAY and GET/SET_CARDS (protocol 1.34, caps UI_DISPLAY, docs/plans/ui-control-p2.md): grid, trace style,
brightness, the UI's Average, the 50 % trigger helpers, cursors, the record position, REF / MATH and the Spectrum /
Frequency response cards as the touch UI sets them. Codec, the simulator's rules (errors, order, effects,
settings_seq), the host client, caps gating, the MCP tools and the shared host vectors."""

import json
import struct

import anyio
import pytest

from fnirsi1013d import protocol as P
from fnirsi1013d.scope import DeviceError, Scope, ScopeError

M, E = P.DisplayMask, P.DisplayEffects

#: the boot body the firmware's host-test mock answers (firmware/scope/host_tests/test_session.c test_display)
BOOT_DISPLAY = bytes.fromhex("ffff070000000000010019140000000001000001b7002302a700480100000000000000000001c103dc05b80b0000"
                             + "00" * 18)
BOOT_CARDS = bytes.fromhex("1f04050a01020300010200000100000203040100020300000000000000000000")


def raw_set(scope: Scope, d: P.Display) -> P.Display:
    return P.Display.unpack(scope._req(P.Cmd.SET_DISPLAY, d.pack()))


def refused(scope: Scope, payload: bytes, cmd: P.Cmd = P.Cmd.SET_DISPLAY) -> tuple[int, int]:
    with pytest.raises(DeviceError) as e:
        scope._req(cmd, payload)
    return e.value.status, e.value.detail


def body(scope: Scope, mask: int = 0, **kw) -> P.Display:
    """The current body as a request: mask, effects 0, the given fields."""
    d = scope.get_display()
    d.mask, d.effects = int(mask), 0
    for k, v in kw.items():
        setattr(d, k, v)
    return d


def seq(scope: Scope) -> int:
    return scope.status().settings_seq


# --- codec ----------------------------------------------------------------------------------------------------


def test_display_constants():
    assert P.PROTO_MINOR >= 34 and P.DISPLAY_MINOR == 34
    assert (P.Cmd.GET_DISPLAY, P.Cmd.SET_DISPLAY, P.Cmd.GET_CARDS, P.Cmd.SET_CARDS) == (0x010A, 0x010B, 0x010C, 0x010D)
    assert P.Caps.UI_DISPLAY == 1 << 29
    for c in (P.Cmd.GET_DISPLAY, P.Cmd.SET_DISPLAY, P.Cmd.GET_CARDS, P.Cmd.SET_CARDS):
        assert P.CMD_CAP[c] == P.Caps.UI_DISPLAY
        assert c not in P.BODE_LEAVE_CMDS and c not in P.CONTROL_CMDS and c not in P.BUSY_ALLOWED
        assert c not in P.BASIC_CMDS
    assert P.REQUEST_SIZES[P.Cmd.GET_DISPLAY] == 0 and P.REQUEST_SIZES[P.Cmd.SET_DISPLAY] == 64
    assert P.REQUEST_SIZES[P.Cmd.GET_CARDS] == 0 and P.REQUEST_SIZES[P.Cmd.SET_CARDS] == 32
    assert P.Cmd.GET_DISPLAY in P.LOG_ALLOWED and P.Cmd.GET_CARDS in P.LOG_ALLOWED
    assert P.Cmd.SET_DISPLAY not in P.LOG_ALLOWED and P.Cmd.SET_CARDS not in P.LOG_ALLOWED
    assert P.DISPLAY_M_ALL == 0x0007FFFF == sum(int(m) for m in M)
    assert [int(m).bit_length() - 1 for m in M] == list(range(19))
    assert [int(e).bit_length() - 1 for e in E] == list(range(4))
    assert P.display_effect_names(E.LEVEL_CHANGED | E.HPOS_CLAMPED) == ["LEVEL_CHANGED", "HPOS_CLAMPED"]


def test_display_layout_and_roundtrip():
    assert P.Display.size() == 64 and P.Cards.size() == 32
    d = P.Display(mask=0x7FFFF, effects=0xF, grid=0, trace_style=2, grid_brightness=99, screen_brightness=1,
                  ui_average=1, average_state=2, average_log2n=5, always50=1, trig_position=2, tcursor=1, vcursor=1,
                  cursor_lock=0, t1=3, t2=726, v1=49, v2=449, h_position=-12345, ref_clear=3, ref_copy=0x81,
                  ref_on=0xA5, math_mode=4, math_a=3, math_b=2, state=0xFF, ch_enabled=2, pretrigger=2000,
                  samplecount=3000, trigger_source=1, trigger_mode=2)
    b = d.pack()
    assert len(b) == 64 and P.Display.unpack(b) == d
    assert struct.unpack_from("<II", b) == (0x7FFFF, 0xF)
    assert list(b[8:20]) == [0, 2, 99, 1, 1, 2, 5, 1, 2, 1, 1, 0]
    assert struct.unpack_from("<HHHHi", b, 20) == (3, 726, 49, 449, -12345)
    assert list(b[32:40]) == [3, 0x81, 0xA5, 4, 3, 2, 0xFF, 2]
    assert struct.unpack_from("<HHBB", b, 40) == (2000, 3000, 1, 2) and b[46:] == bytes(18)
    desc = d.describe()
    assert desc["trace_style"] == "bars" and desc["ui_average"]["applied"] == "hardware"
    assert desc["trigger"]["position_preset"] == "75%" and desc["trigger"]["mode"] == "single"
    assert desc["ref_on"] == ["REF1", "REF3", "REF6", "REF8"] and desc["math"] == {"mode": "a/b", "a": "ref2", "b": "ref1"}
    c = P.Cards(mask=0x1F, spec_ch1=(4, 3, 2, 1), spec_ch2=(0, 0, 0, 1), spec_view=(5, 4, 3, 2, 1),
                bode=tuple(range(10, 0, -1)), source1=4, source2=1, expanded=1)
    cb = c.pack()
    assert len(cb) == 32 and P.Cards.unpack(cb) == c and list(cb[:4]) == [0x1F, 4, 5, 10] and cb[30:] == b"\0\0"
    cd = c.describe()
    assert cd["spectrum"]["ch1"] == ["Noise", "THD", "Level", "Peak"] and cd["spectrum"]["ch2"] == ["Noise"]
    assert cd["frequency_response"][0] == "Thru" and cd["scope_sources"] == {"ch1": "REF4", "ch2": "REF5"}


def test_card_ranks_helpers():
    assert P.card_ranks(["thd", "Peak"], P.SPEC_CH_CARD_NAMES) == [2, 0, 1, 0]
    with pytest.raises(ValueError, match="unknown card"):
        P.card_ranks(["Vpp"], P.SPEC_CH_CARD_NAMES)
    with pytest.raises(ValueError, match="twice"):
        P.card_ranks(["Q", "q"], P.BODE_CARD_NAMES)
    assert P.normalise_ranks([3, 3, 0, 1]) == [2, 3, 0, 1]
    assert P.card_names([0, 2, 1, 0, 0], P.SPEC_VIEW_CARD_NAMES) == ["Center", "Span"]


# --- the simulator: boot bodies, gating ---------------------------------------------------------------------------


def test_boot_bodies_match_the_firmware_mock(scope, sim):
    assert scope.has_display and scope.info.caps & P.Caps.UI_DISPLAY
    assert scope.get_display().pack() == BOOT_DISPLAY
    assert scope.get_cards().pack() == BOOT_CARDS
    assert scope.t.request(P.Cmd.GET_DISPLAY, b"\x01\x02").payload == BOOT_DISPLAY  # request bytes ignored
    # mask 0: a read through SET, nothing changes
    s0 = seq(scope)
    req = bytearray(BOOT_DISPLAY)
    req[0:4] = bytes(4)
    assert scope._req(P.Cmd.SET_DISPLAY, bytes(req)) == BOOT_DISPLAY and seq(scope) == s0


def test_display_needs_protocol_1_34(sim_factory):
    srv = sim_factory(proto_minor=33)
    s = Scope.connect(srv.url)
    try:
        assert not s.has_display and not s.info.caps & P.Caps.UI_DISPLAY and s.has_view
        for call in (s.get_display, s.get_cards, lambda: s.set_display(grid=0), lambda: s.set_cards(bode=[1] * 10)):
            with pytest.raises(ScopeError, match="protocol 1.34"):
                call()
        for cmd, n in ((P.Cmd.GET_DISPLAY, 0), (P.Cmd.SET_DISPLAY, 64), (P.Cmd.GET_CARDS, 0), (P.Cmd.SET_CARDS, 32)):
            with pytest.raises(DeviceError) as e:
                s.t.request(cmd, bytes(n))
            assert e.value.status == P.Status.E_UNKNOWN_CMD
    finally:
        s.close()


def test_display_cap_cleared_is_unsupported(sim_factory):
    srv = sim_factory(caps_clear=int(P.Caps.UI_DISPLAY))
    s = Scope.connect(srv.url)
    try:
        assert not s.has_display and s.info.proto_minor >= 34
        for cmd, n in ((P.Cmd.GET_DISPLAY, 0), (P.Cmd.SET_CARDS, 32)):
            with pytest.raises(DeviceError) as e:
                s.t.request(cmd, bytes(n))
            assert (e.value.status, e.value.detail) == (P.Status.E_UNSUPPORTED, 0)
    finally:
        s.close()


# --- SET_DISPLAY errors -------------------------------------------------------------------------------------------


ARG_ROWS = [
    (dict(), 1 << 19, 0),
    (dict(effects=1), 0, 4),
    (dict(grid=2), M.GRID, 8),
    (dict(trace_style=3), M.TRACE, 9),
    (dict(grid_brightness=101), M.GRID_BRIGHT, 10),
    (dict(screen_brightness=101), M.SCREEN_BRIGHT, 11),
    (dict(ui_average=2), M.AVERAGE, 12),
    (dict(always50=2), M.ALWAYS50, 15),
    (dict(trig_position=3), M.TRIG_POSITION, 16),
    (dict(tcursor=2), M.TCURSOR, 17),
    (dict(vcursor=2), M.VCURSOR, 18),
    (dict(cursor_lock=2), M.CURSOR_LOCK, 19),
    (dict(t1=2), M.TCURSOR_POS, 20),
    (dict(t1=300, t2=300), M.TCURSOR_POS, 20),
    (dict(t2=727), M.TCURSOR_POS, 20),
    (dict(v1=48), M.VCURSOR_POS, 24),
    (dict(v1=200, v2=450), M.VCURSOR_POS, 24),
    (dict(v1=300, v2=200), M.VCURSOR_POS, 24),
    (dict(ref_clear=4), M.REF_CLEAR, 32),
    (dict(math_mode=5), M.MATH_MODE, 35),
    (dict(math_a=4), M.MATH_SOURCES, 36),
    (dict(math_b=4), M.MATH_SOURCES, 37),
    # field order: the first bad field is reported
    (dict(grid=2, math_mode=9), M.GRID | M.MATH_MODE, 8),
]


@pytest.mark.parametrize("fields,mask,detail", ARG_ROWS)
def test_set_display_bad_arg_rows(scope, sim, fields, mask, detail):
    before = scope.get_display().pack()
    assert refused(scope, body(scope, mask, **fields).pack()) == (P.Status.E_BAD_ARG, detail)
    assert scope.get_display().pack() == before
    assert P.display_error_text(P.Status.E_BAD_ARG, detail)


def test_set_display_unmasked_fields_ignored(scope, sim):
    d = raw_set(scope, body(scope, M.GRID, grid=0, trace_style=9, math_mode=99, t1=0, ref_clear=0xFF))
    assert d.grid == 0 and d.trace_style == 0 and d.math_mode == 0 and d.t1 == 183
    assert d.ref_clear == 0 and d.ref_copy == 0  # actions read as 0


def test_set_display_bad_len(scope, sim):
    assert refused(scope, bytes(63)) == (P.Status.E_BAD_LEN, 0)
    assert refused(scope, bytes(65)) == (P.Status.E_BAD_LEN, 0)
    assert refused(scope, bytes(31), P.Cmd.SET_CARDS) == (P.Status.E_BAD_LEN, 0)


def test_set_display_state_rows(scope, sim):
    d = sim.device
    # X-Y greys Trace style and the record position
    d.xy = 1
    assert refused(scope, body(scope, M.TRACE, trace_style=1).pack()) == (P.Status.E_STATE, P.DISP_ST_TRACE)
    assert refused(scope, body(scope, M.HPOS).pack()) == (P.Status.E_STATE, P.DISP_ST_HPOS)
    d.xy = 0
    # Sample Peak greys Trace style and Average
    d.settings.peak = 1
    assert refused(scope, body(scope, M.TRACE).pack()) == (P.Status.E_STATE, P.DISP_ST_TRACE)
    assert refused(scope, body(scope, M.AVERAGE, ui_average=1).pack()) == (P.Status.E_STATE, P.DISP_ST_AVG)
    assert scope.get_display().state & P.DISP_S_PEAK
    d.settings.peak = 0
    # roll greys Average and the record position; 50 % in roll needs a mode other than Auto
    d.ui_set_roll(True, 4)
    assert refused(scope, body(scope, M.AVERAGE, ui_average=1).pack()) == (P.Status.E_STATE, P.DISP_ST_AVG)
    assert refused(scope, body(scope, M.HPOS).pack()) == (P.Status.E_STATE, P.DISP_ST_HPOS)
    assert refused(scope, body(scope, M.TRIG50).pack()) == (P.Status.E_STATE, P.DISP_ST_TRIG50)
    d.ui_set_trigger(mode=1)  # normal
    assert raw_set(scope, body(scope, M.TRIG50)).state & P.DISP_S_ROLL
    d.ui_set_trigger(mode=0)
    d.ui_set_roll(False)
    # 50 %: STOP, a Spectrum view, EXT
    d._set_run_state(P.RunState.STOP)
    assert refused(scope, body(scope, M.TRIG50).pack()) == (P.Status.E_STATE, P.DISP_ST_TRIG50)
    d._set_run_state(P.RunState.RUN)
    d.ui_set_spectrum(True)
    assert refused(scope, body(scope, M.TRIG50).pack()) == (P.Status.E_STATE, P.DISP_ST_TRIG50)
    d.ui_set_spectrum(False)
    d.ui_set_trigger(source=2)
    assert refused(scope, body(scope, M.TRIG50).pack()) == (P.Status.E_STATE, P.DISP_ST_TRIG50)
    d.ui_set_trigger(source=0)
    # 75 % needs more than 1000 samples
    scope.set_trigger(total_samples=1000, pretrigger_samples=500)
    assert refused(scope, body(scope, M.TRIG_POSITION, trig_position=2).pack()) == (P.Status.E_STATE, P.DISP_ST_RECORD)
    assert raw_set(scope, body(scope, M.TRIG_POSITION, trig_position=0)).pretrigger == 250
    # REF copy from an off channel
    d.ui_set_channel(1, enable=0)
    assert refused(scope, body(scope, M.REF_COPY, ref_copy=0x10).pack()) == (P.Status.E_STATE, P.DISP_ST_CH_OFF)
    assert raw_set(scope, body(scope, M.REF_COPY, ref_copy=0x01)).ref_on == 0x01
    for detail in range(8):
        assert P.display_error_text(P.Status.E_STATE, detail)


def test_set_display_state_host_and_bode(scope, sim):
    d = sim.device
    d.acq_state = P.AcqState.ARMED
    try:
        for m in (M.TRIG50, M.TRIG_POSITION):
            assert refused(scope, body(scope, m).pack()) == (P.Status.E_STATE, P.DISP_ST_HOST)
        assert raw_set(scope, body(scope, M.GRID, grid=0)).grid == 0  # the screen's fields are fine
        assert d.acq_state == P.AcqState.ARMED
    finally:
        d.acq_state = P.AcqState.IDLE
    d.ui_set_display(P.DisplayMode.BODE)
    for m in (M.TRIG50, M.TRIG_POSITION, M.HPOS):
        assert refused(scope, body(scope, m).pack()) == (P.Status.E_STATE, P.DISP_ST_BODE)
    r = raw_set(scope, body(scope, M.GRID, grid=1))  # not F_SCOPE: the view stays open
    assert r.grid == 1 and r.state & P.DISP_S_BODE and d.bode.shown
    # host before Bode: the order of the checks
    d.acq_state = P.AcqState.TRIGGERED
    try:
        assert refused(scope, body(scope, M.TRIG50).pack()) == (P.Status.E_STATE, P.DISP_ST_HOST)
    finally:
        d.acq_state = P.AcqState.IDLE


# --- SET_DISPLAY: what changes ------------------------------------------------------------------------------------


def test_display_fields_do_not_step_settings_seq(scope, sim):
    s0 = seq(scope)
    r = raw_set(scope, body(scope, M.GRID | M.TRACE | M.GRID_BRIGHT | M.SCREEN_BRIGHT | M.TCURSOR | M.VCURSOR |
                            M.CURSOR_LOCK | M.TCURSOR_POS | M.VCURSOR_POS | M.HPOS | M.REF_ENABLE | M.MATH_MODE |
                            M.MATH_SOURCES, grid=0, trace_style=1, grid_brightness=60, screen_brightness=70,
                            tcursor=1, vcursor=1, cursor_lock=0, t1=100, t2=600, v1=100, v2=400, h_position=100,
                            ref_on=0x11, math_mode=2, math_a=1, math_b=2))
    assert (r.grid, r.trace_style, r.grid_brightness, r.screen_brightness) == (0, 1, 60, 70)
    assert (r.tcursor, r.vcursor, r.cursor_lock, r.t1, r.t2, r.v1, r.v2) == (1, 1, 0, 100, 600, 100, 400)
    assert (r.ref_on, r.math_mode, r.math_a, r.math_b) == (0x11, 2, 1, 2)
    assert r.effects == 0 and seq(scope) == s0
    assert scope.get_display().pack()[8:] == r.pack()[8:]


def test_hpos_clamped_to_the_record(scope, sim):
    lo, hi = sim.device._hpos_limits()
    assert lo < hi
    r = raw_set(scope, body(scope, M.HPOS, h_position=hi + 1000))
    assert r.h_position == hi and r.effects == E.HPOS_CLAMPED
    r = raw_set(scope, body(scope, M.HPOS, h_position=lo - 1000))
    assert r.h_position == lo and r.effects == E.HPOS_CLAMPED
    r = raw_set(scope, body(scope, M.HPOS, h_position=(lo + hi) // 2))
    assert r.h_position == (lo + hi) // 2 and r.effects == 0


def test_trig50_and_presets_step_settings_seq(scope, sim):
    d = sim.device
    d.ui_set_trigger(level=90)
    s0 = seq(scope)
    r = raw_set(scope, body(scope, M.TRIG50))
    assert r.effects == E.LEVEL_CHANGED and d.settings.trigger.level == 128 and d.trig50s == 1
    assert seq(scope) != s0
    s0 = seq(scope)
    r = raw_set(scope, body(scope, M.TRIG50))  # already there: no effect, no step
    assert r.effects == 0 and seq(scope) == s0 and d.trig50s == 2
    r = raw_set(scope, body(scope, M.TRIG_POSITION, trig_position=0))
    assert r.effects == E.PRETRIGGER_CHANGED and (r.trig_position, r.pretrigger) == (0, 750) and seq(scope) != s0
    r = raw_set(scope, body(scope, M.TRIG_POSITION, trig_position=2))
    assert (r.trig_position, r.pretrigger) == (2, 2000)
    assert scope.get_trigger().pretrigger_samples == 2000  # GET_TRIGGER agrees
    scope.set_trigger(pretrigger_samples=1234)
    assert scope.get_display().trig_position == P.DISP_TRIG_POS_NONE


def test_always50_in_settings_seq(scope, sim):
    d = sim.device
    s0 = seq(scope)
    assert raw_set(scope, body(scope, M.ALWAYS50, always50=1)).always50 == 1
    s1 = seq(scope)
    assert s1 != s0
    d.ui_set_trigger(level=40)  # the level is not in the fingerprint while Always 50 % is on
    assert seq(scope) == s1
    raw_set(scope, body(scope, M.ALWAYS50, always50=0))
    assert seq(scope) != s1


def test_ui_average(scope, sim):
    d = sim.device
    s0 = seq(scope)
    r = raw_set(scope, body(scope, M.AVERAGE, ui_average=1))
    assert r.ui_average == 1 and d.ui_average and seq(scope) == s0
    st, l2 = d.ui_average_state()
    assert (r.average_state, r.average_log2n) == (st, l2 if st else 0)
    assert scope.status().ui_average == st
    d.ui_set_trigger(mode=2)  # single: the UI does not average
    r = raw_set(scope, body(scope, M.AVERAGE, ui_average=1))
    assert r.average_state == 0 and r.effects == E.AVERAGE_NOT_APPLIED
    r = raw_set(scope, body(scope, M.AVERAGE, ui_average=0))
    assert r.ui_average == 0 and r.effects == 0 and not d.ui_average


def test_ref_clear_copy_enable_order(scope, sim):
    d = sim.device
    r = raw_set(scope, body(scope, M.REF_COPY, ref_copy=0x22))
    assert r.ref_on == 0x22 and d.ref_copies == 0x22
    # clear REF1..4 then copy REF1 (bit order): REF1 and REF6 on
    r = raw_set(scope, body(scope, M.REF_CLEAR | M.REF_COPY, ref_clear=1, ref_copy=0x01))
    assert r.ref_on == 0x21 and d.ref_copies == 0x21
    # enable last: it wins over the copy's flag
    r = raw_set(scope, body(scope, M.REF_COPY | M.REF_ENABLE, ref_copy=0x80, ref_on=0x01))
    assert r.ref_on == 0x01 and d.ref_copies == 0xA1
    r = raw_set(scope, body(scope, M.REF_CLEAR, ref_clear=3))
    assert r.ref_on == 0 and d.ref_copies == 0


def test_ui_hook_changes_show(scope, sim):
    sim.device.ui_set_display_fields(grid=0, tcursor=1, math_mode=3)
    r = scope.get_display()
    assert (r.grid, r.tcursor, r.math_mode) == (0, 1, 3)


# --- the client ---------------------------------------------------------------------------------------------------


def test_client_set_display_pairs(scope, sim):
    r = scope.set_display(t2=600)  # t1 from the scope
    assert (r.t1, r.t2) == (183, 600)
    r = scope.set_display(v1=60, math_b=3)
    assert (r.v1, r.v2, r.math_a, r.math_b) == (60, 328, 0, 3)
    r = scope.set_display(trig50=True)
    assert r.trig_position == 1
    with pytest.raises(ValueError, match="unknown field"):
        scope.set_display(bogus=1)
    with pytest.raises(DeviceError) as e:
        scope.set_display(t1=500, t2=400)
    assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, 20)


# --- GET/SET_CARDS ------------------------------------------------------------------------------------------------


CARD_ROWS = [(0, 0x20, 0), (1, 5, 1), (2, 4, 2), (3, 12, 3), (7, 5, 7), (16, 6, 16), (26, 11, 26), (27, 5, 27),
             (28, 5, 28)]


@pytest.mark.parametrize("off,val,detail", CARD_ROWS)
def test_set_cards_errors(scope, sim, off, val, detail):
    b = bytearray(BOOT_CARDS)
    b[0] = 0x1F
    b[off] = val
    assert refused(scope, bytes(b), P.Cmd.SET_CARDS) == (P.Status.E_BAD_ARG, detail)
    assert scope.get_cards().pack() == BOOT_CARDS


def test_set_cards_rank_checked_whatever_the_mask(scope, sim):
    b = bytearray(BOOT_CARDS)
    b[0] = 0
    b[20] = 11  # the Bode list is not masked: still checked
    assert refused(scope, bytes(b), P.Cmd.SET_CARDS) == (P.Status.E_BAD_ARG, 20)


def test_set_cards_masked_lists_renumbered(scope, sim):
    s0 = seq(scope)
    c = P.Cards.unpack(BOOT_CARDS)
    c.mask = P.CARDS_M_SPEC_CH2 | P.CARDS_M_BODE | P.CARDS_M_SOURCES
    c.spec_ch1 = [0, 0, 0, 0]  # not masked: kept
    c.spec_ch2 = [3, 3, 0, 1]
    c.bode = [0, 0, 0, 0, 2, 0, 0, 0, 0, 7]
    c.source1, c.source2 = 2, 4
    r = P.Cards.unpack(scope._req(P.Cmd.SET_CARDS, c.pack()))
    assert r.spec_ch1 == (1, 2, 3, 0) and r.spec_ch2 == (2, 3, 0, 1)
    assert r.bode == (0, 0, 0, 0, 1, 0, 0, 0, 0, 2) and (r.source1, r.source2) == (2, 4)
    assert seq(scope) == s0
    # the expanded flag is SET_MEASURES'
    scope.set_measures(expanded=True)
    assert scope.get_cards().expanded == 1


def test_client_set_cards(scope, sim):
    r = scope.set_cards(spec_view=P.card_ranks(["Span", "RBW"], P.SPEC_VIEW_CARD_NAMES))
    assert P.card_names(r.spec_view, P.SPEC_VIEW_CARD_NAMES) == ["Span", "RBW"]
    assert r.bode == (4, 1, 0, 2, 3, 0, 0, 0, 0, 0)
    r = scope.set_cards(sources=(1, 0))
    assert (r.source1, r.source2) == (1, 0)


# --- the MCP tools ------------------------------------------------------------------------------------------------


def test_display_tools(sim, tmp_path):
    from test_server import client_for
    srv = sim

    async def main():
        async with client_for(srv, tmp_path) as c:
            r = await c.call("scope_display")
            assert r["applied"] == {} and r["display"]["grid"] is True and r["display"]["trace_style"] == "linear"
            r = await c.call("scope_display", grid=False, trace_style="dots", grid_brightness=40, screen_brightness=0)
            assert r["applied"] == {"grid": False, "trace_style": "dots", "grid_brightness": 40,
                                    "screen_brightness": 0}
            assert any("backlight" in cv for cv in r["caveats"])
            srv.device.ui_set_trigger(level=70)
            r = await c.call("scope_display", trigger_50=True, trigger_position="25%")
            assert "LEVEL_CHANGED" in r["effects"] and "PRETRIGGER_CHANGED" in r["effects"]
            assert r["applied"]["trigger_position"] == "25%" and r["trigger"]["level_code"] == 128
            srv.device._set_run_state(P.RunState.STOP)
            assert "needs RUN" in await c.fails("scope_display", trigger_50=True)
            srv.device._set_run_state(P.RunState.RUN)
            srv.device.ui_set_trigger(mode=2)
            r = await c.call("scope_display", ui_average=True)
            assert "AVERAGE_NOT_APPLIED" in r["effects"] and r["display"]["ui_average"]["on"]

            r = await c.call("scope_cursors", time_cursors=True, t1=100)
            assert r["cursors"]["time_on"] and r["cursors"]["t1_px"] == 100 and r["cursors"]["t2_px"] == 547
            assert r["applied"] == {"time_cursors": True, "t1": 100}
            r = await c.call("scope_cursors", record_position=10**6)
            assert "HPOS_CLAMPED" in r["effects"] and r["record_position"] < 10**6
            assert "3 <= t1 < t2" in await c.fails("scope_cursors", t1=600, t2=500)

            r = await c.call("scope_ref_math", copy_to_ref=[1, 5], math="a-b", math_a="ch1", math_b="ref1")
            assert r["ref_on"] == ["REF1", "REF5"] and r["math"] == {"mode": "a-b", "a": "ch1", "b": "ref1"}
            r = await c.call("scope_ref_math", clear_refs="ch1")
            assert r["ref_on"] == ["REF5"]
            assert "1..8" in await c.fails("scope_ref_math", show_refs=[9])
            await c.call("scope_set_channel", channel="CH2", enabled=False)
            assert "channel that is off" in await c.fails("scope_ref_math", copy_to_ref=[6])

            r = await c.call("scope_cards")
            assert r["spectrum"]["ch1"] == ["Peak", "Level", "THD"] and r["frequency_response"] == ["-3dB", "Peak",
                                                                                                   "Q", "Level"]
            r = await c.call("scope_cards", frequency_response=["Thru", "BW"], ch1_source="REF2", spectrum_ch2=[])
            assert r["frequency_response"] == ["Thru", "BW"] and r["scope_sources"]["ch1"] == "REF2"
            assert r["spectrum"]["ch2"] == [] and r["applied"]["ch1_source"] == "REF2"
            assert "unknown card" in await c.fails("scope_cards", spectrum_view=["Vpp"])

        audit = [json.loads(line) for line in (tmp_path / "audit.jsonl").read_text().splitlines()]
        tools = {a["tool"] for a in audit}
        assert {"scope_display", "scope_cursors", "scope_ref_math", "scope_cards"} <= tools
        assert all(a["tier"] >= 1 for a in audit)
        assert not any(a["tool"] in ("scope_display", "scope_cards") and a["args"] == {} for a in audit)
        assert any(a["tool"] == "scope_display" and a["status"].startswith("error") for a in audit)

    anyio.run(main)


def test_display_tools_need_protocol_1_34(sim_factory, tmp_path):
    from test_server import client_for
    srv = sim_factory(proto_minor=33)

    async def main():
        async with client_for(srv, tmp_path) as c:
            for tool, kw in (("scope_display", {}), ("scope_cursors", {"t1": 10}), ("scope_ref_math", {}),
                             ("scope_cards", {})):
                assert "needs protocol 1.34" in await c.fails(tool, **kw)
    anyio.run(main)


# --- the shared host vectors --------------------------------------------------------------------------------------


def test_host_vectors_match_the_simulator(sim):
    from fnirsi1013d import vectors as V
    vec = {v["name"]: v for v in V.build_host_vectors_1_34()}
    boot = P.decode_frame(bytes.fromhex(vec["host_resp_display_1_34"]["hex"]))
    assert boot.payload == sim.device.display().pack() == BOOT_DISPLAY
    cards = P.decode_frame(bytes.fromhex(vec["host_resp_cards_1_34"]["hex"]))
    assert cards.payload == BOOT_CARDS
    req = P.decode_frame(bytes.fromhex(vec["host_req_set_display_grid"]["hex"]))
    assert req.cmd == P.Cmd.SET_DISPLAY and len(req.payload) == 64
    d = P.Display.unpack(req.payload)
    assert d.mask == M.GRID and d.grid == 0 and d.effects == 0
    err = P.decode_frame(bytes.fromhex(vec["host_resp_set_display_e_state_trig50"]["hex"]))
    assert err.status == P.Status.E_STATE and P.parse_error_payload(err.payload)[0] == P.DISP_ST_TRIG50
    for name in ("host_req_get_display", "host_req_get_cards"):
        f = P.decode_frame(bytes.fromhex(vec[name]["hex"]))
        assert f.payload == b""
