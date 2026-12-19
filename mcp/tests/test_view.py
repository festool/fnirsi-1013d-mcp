"""GET_VIEW / SET_VIEW and SET_TIMEBASE's roll time bases (protocol 1.33, caps UI_CONTROL, docs/protocol.md row 76):
the view as the touch UI sets it. Codec, the simulator's rules (errors, order, effects, side effects), the host client,
caps gating and the MCP tools."""

import json
import struct

import anyio
import pytest

from fnirsi1013d import protocol as P
from fnirsi1013d.scope import DeviceError, Scope, ScopeError

M, E = P.ViewMask, P.ViewEffects


def raw_set(scope: Scope, v: P.View) -> P.View:
    return P.View.unpack(scope._req(P.Cmd.SET_VIEW, v.pack()))


def refused(scope: Scope, payload: bytes) -> tuple[int, int]:
    with pytest.raises(DeviceError) as e:
        scope._req(P.Cmd.SET_VIEW, payload)
    return e.value.status, e.value.detail


def zero_view(**kw) -> P.View:
    """A request body with every field 0 except the given ones (what a host builds from scratch)."""
    base = dict(persistence=0, spec_window=0, spec_log2n=0, spec_log2n_used=0, spec_average=0, spec_scale=0,
                spec_span=0, spec_centre_mhz=0)
    base.update(kw)
    return P.View(**base)


# --- codec --------------------------------------------------------------------------------------------------


def test_view_constants():
    assert P.PROTO_MINOR >= 33 and P.VIEW_MINOR == 33
    assert (P.Cmd.GET_VIEW, P.Cmd.SET_VIEW) == (0x0108, 0x0109)
    assert P.Caps.UI_CONTROL == 1 << 28
    assert P.CMD_CAP[P.Cmd.GET_VIEW] == P.CMD_CAP[P.Cmd.SET_VIEW] == P.Caps.UI_CONTROL
    assert P.REQUEST_SIZES[P.Cmd.GET_VIEW] == 0 and P.REQUEST_SIZES[P.Cmd.SET_VIEW] == 64
    # GET_VIEW is F_MODAL (allowed while logging), SET_VIEW plain; neither F_SCOPE / F_CONTROL / F_BUSY / F_BASIC
    assert P.Cmd.GET_VIEW in P.LOG_ALLOWED and P.Cmd.SET_VIEW not in P.LOG_ALLOWED
    for c in (P.Cmd.GET_VIEW, P.Cmd.SET_VIEW):
        assert c not in P.BODE_LEAVE_CMDS and c not in P.CONTROL_CMDS and c not in P.BUSY_ALLOWED
        assert c not in P.BASIC_CMDS
    assert P.VIEW_M_ALL == 0x0001FFFF == sum(int(m) for m in M)
    assert [m.name for m in M] == ["MODE", "ROLL", "XY", "PHOSPHOR", "PERSIST", "PALETTE", "PHOS_CLEAR", "SPEC_RESET",
                                   "SPEC_CHANNEL", "SPEC_HISTORY", "SPEC_WINDOW", "SPEC_FFT", "SPEC_AVERAGE",
                                   "SPEC_SCALE", "SPEC_REF", "SPEC_SPAN", "SPEC_CENTRE"]
    assert [int(e).bit_length() - 1 for e in E] == list(range(10))
    assert P.view_effect_names(E.ROLL_FORCED_OFF | E.PHOSPHOR_SUSPENDED) == ["ROLL_FORCED_OFF", "PHOSPHOR_SUSPENDED"]


def test_view_layout_and_roundtrip():
    assert P.View.size() == 64 and P.View._struct.format == "<IIBBBBBBBBBBBBBBBBhBBQQQB11x"
    v = P.View(mask=0x1FFFF, effects=0x201, display_mode=1, roll=0, timeperdiv=20, xy=1, phosphor=1, persistence=3,
               palette=1, phosphor_state=2, spectrum_view=2, spec_channel=2, spec_history=1, spec_window=2,
               spec_log2n=12, spec_log2n_used=11, spec_average=4, spec_scale=2, spec_ref_db=-100, spec_span=22,
               spec_state=7, spec_centre_mhz=10_000_000_001, spec_start_mhz=5, spec_stop_mhz=20_000_000_000,
               ch_enabled=3)
    b = v.pack()
    assert len(b) == 64 and P.View.unpack(b) == v
    assert struct.unpack_from("<II", b) == (0x1FFFF, 0x201)
    assert list(b[8:24]) == [1, 0, 20, 1, 1, 3, 1, 2, 2, 2, 1, 2, 12, 11, 4, 2]
    assert struct.unpack_from("<hBB", b, 24) == (-100, 22, 7)
    assert struct.unpack_from("<QQQB", b, 28) == (10_000_000_001, 5, 20_000_000_000, 3)
    assert b[53:] == bytes(11)
    d = v.describe()
    assert d["display_mode"] == "spectrum" and d["phosphor"] == {"switch": True, "drawn": False, "available": True,
                                                                "persistence": "infinite", "palette": "heat"}
    sp = d["spectrum"]
    assert sp["variant"] == "density" and sp["analyse"] == "both" and sp["window"] == "flattop"
    assert (sp["fft_length"], sp["fft_length_used"], sp["average"], sp["scale_db_per_div"]) == (4096, 2048, "max_hold", 20)
    assert sp["span_hz"] == 20_000_000 and sp["centre_hz"] == 10_000_000.001 and d["channels_on"] == ["CH1", "CH2"]


def test_span_ladder():
    assert [P.spec_span_hz(i) for i in range(7)] == [1, 2, 5, 10, 20, 50, 100]
    assert P.spec_span_hz(22) == 20_000_000 and P.spec_span_hz(23) == P.SPEC_FMAX_HZ == 25_000_000
    assert P.spec_span_index(1) == 0 and P.spec_span_index(10e3) == 12 and P.spec_span_index(15e3) == 13
    assert P.spec_span_index(21e6) == 23 and P.spec_span_index(4e6) == 20  # 5 MHz is nearer than 2 MHz (log)
    with pytest.raises(ValueError):
        P.spec_span_index(0)


# --- simulator: defaults, read-back, gating -------------------------------------------------------------------


def test_get_view_defaults(scope, sim):
    assert scope.has_view and scope.info.caps & P.Caps.UI_CONTROL
    v = scope.get_view()
    assert (v.mask, v.effects) == (P.VIEW_M_ALL, 0)
    assert (v.display_mode, v.roll, v.xy, v.phosphor, v.persistence, v.palette) == (0, 0, 0, 0, 1, 0)
    assert v.phosphor_state == P.VIEW_PHOS_AVAILABLE and v.timeperdiv == scope.get_timebase().timeperdiv_index
    assert (v.spectrum_view, v.spec_channel, v.spec_history, v.spec_window, v.spec_log2n) == (0, 0, 0, 1, 11)
    assert (v.spec_average, v.spec_scale, v.spec_ref_db, v.spec_span, v.spec_centre_mhz) == (1, 1, 0, 23, 12_500_000_000)
    assert (v.spec_start_mhz, v.spec_stop_mhz, v.ch_enabled) == (0, 25_000_000_000, 3)
    assert v.spec_state == P.VIEW_SPEC_AVAILABLE | P.VIEW_SPEC_RATE_FREE  # shared mode runs
    # mask 0: nothing changes, the body as GET_VIEW
    seq = scope.status().settings_seq
    r = raw_set(scope, zero_view())
    assert r.effects == 0 and r.display_mode == 0 and r.persistence == 1 and scope.status().settings_seq == seq
    assert scope.t.request(P.Cmd.GET_VIEW, b"\x01\x02").payload == scope.get_view().pack()  # request bytes ignored


def test_view_needs_protocol_1_33(sim_factory):
    srv = sim_factory(proto_minor=32)
    s = Scope.connect(srv.url)
    try:
        assert not s.has_view and not s.info.caps & P.Caps.UI_CONTROL
        with pytest.raises(ScopeError, match="protocol 1.33"):
            s.get_view()
        with pytest.raises(ScopeError, match="protocol 1.33"):
            s.set_view(xy=1)
        with pytest.raises(ScopeError, match="protocol 1.33"):
            s.set_timebase(ui_index=8)
        for cmd in (P.Cmd.GET_VIEW, P.Cmd.SET_VIEW):  # 1.32 firmware does not know them
            with pytest.raises(DeviceError) as e:
                s.t.request(cmd, bytes(64))
            assert e.value.status == P.Status.E_UNKNOWN_CMD
        for idx in (0, 8, 9, 10):  # 1.32: E_UNSUPPORTED detail 4 for 0..10
            with pytest.raises(DeviceError) as e:
                s.t.request(P.Cmd.SET_TIMEBASE, P.SetTimebaseReq(0, idx).pack())
            assert (e.value.status, e.value.detail) == (P.Status.E_UNSUPPORTED, 4)
        assert not srv.device.settings.long_mode
    finally:
        s.close()


def test_view_cap_cleared_is_unsupported(sim_factory):
    srv = sim_factory(caps_clear=int(P.Caps.UI_CONTROL))
    s = Scope.connect(srv.url)
    try:
        assert not s.has_view and s.info.proto_minor >= 33
        with pytest.raises(DeviceError) as e:
            s.t.request(P.Cmd.SET_VIEW, zero_view().pack())
        assert (e.value.status, e.value.detail) == (P.Status.E_UNSUPPORTED, 0)
    finally:
        s.close()


def test_view_fpga_mismatch(sim_factory):
    srv = sim_factory(fpga_version=0x1532)
    s = Scope.connect(srv.url)
    try:
        for cmd in (P.Cmd.GET_VIEW, P.Cmd.SET_VIEW):
            with pytest.raises(DeviceError) as e:
                s.t.request(cmd, zero_view().pack())
            assert (e.value.status, e.value.detail) == (P.Status.E_UNSUPPORTED, P.UNSUP_FPGA_MISMATCH)
    finally:
        s.close()


# --- SET_VIEW errors (row 76 section 3.2) ---------------------------------------------------------------------


ARG_ROWS = [
    # (fields, mask, detail)
    (dict(), 1 << 17, 0),
    (dict(effects=1), 0, 4),
    (dict(display_mode=4), M.MODE, 8),
    (dict(roll=2), M.ROLL, 9),
    (dict(roll=1, display_mode=1), M.ROLL | M.MODE, 9),
    (dict(roll=1, timeperdiv=9), M.ROLL, 10),
    (dict(xy=2), M.XY, 11),
    (dict(phosphor=2), M.PHOSPHOR, 12),
    (dict(persistence=4), M.PERSIST, 13),
    (dict(palette=2), M.PALETTE, 14),
    (dict(spec_channel=3), M.SPEC_CHANNEL, 17),
    (dict(spec_history=2), M.SPEC_HISTORY, 18),
    (dict(spec_window=3), M.SPEC_WINDOW, 19),
    (dict(spec_log2n=9), M.SPEC_FFT, 20),
    (dict(spec_log2n=13), M.SPEC_FFT, 20),
    (dict(spec_average=5), M.SPEC_AVERAGE, 22),
    (dict(spec_scale=3), M.SPEC_SCALE, 23),
    (dict(spec_ref_db=-101), M.SPEC_REF, 24),
    (dict(spec_ref_db=61), M.SPEC_REF, 24),
    (dict(spec_span=24), M.SPEC_SPAN | M.MODE, 26),
]


@pytest.mark.parametrize("fields,mask,detail", ARG_ROWS)
def test_set_view_bad_arg_rows(scope, sim, fields, mask, detail):
    before = scope.get_view().pack()
    assert refused(scope, zero_view(mask=int(mask), **fields).pack()) == (P.Status.E_BAD_ARG, detail)
    assert scope.get_view().pack() == before  # refused: nothing changed
    assert P.view_error_text(P.Status.E_BAD_ARG, detail)


def test_set_view_unmasked_fields_ignored(scope, sim):
    v = raw_set(scope, zero_view(mask=int(M.XY), xy=1, display_mode=9, roll=7, phosphor=9, spec_span=99))
    assert v.xy == 1 and v.display_mode == 0 and not v.roll
    v = raw_set(scope, zero_view(mask=int(M.ROLL), roll=0, timeperdiv=99))  # timeperdiv ignored with roll 0
    assert not v.roll


def test_set_view_bad_len(scope, sim):
    good = zero_view(mask=int(M.XY), xy=1).pack()
    for payload in (good[:63], good + b"\0", b""):
        assert refused(scope, payload) == (P.Status.E_BAD_LEN, 0)
    assert scope.get_view().xy == 0


def test_set_view_argument_errors_in_field_order(scope, sim):
    """Several bad fields: the lowest offset is reported; argument errors before state errors."""
    bad = dict(display_mode=7, xy=5, spec_window=9, spec_ref_db=99)
    assert refused(scope, zero_view(mask=int(M.MODE | M.XY | M.SPEC_WINDOW | M.SPEC_REF), **bad).pack()) == \
        (P.Status.E_BAD_ARG, 8)
    assert refused(scope, zero_view(mask=int(M.XY | M.SPEC_WINDOW | M.SPEC_REF), **bad).pack()) == (P.Status.E_BAD_ARG, 11)
    assert refused(scope, zero_view(mask=int(M.SPEC_WINDOW | M.SPEC_REF), **bad).pack()) == (P.Status.E_BAD_ARG, 19)
    assert refused(scope, zero_view(mask=(1 << 20) | int(M.XY), effects=1, xy=5).pack()) == (P.Status.E_BAD_ARG, 0)
    # state errors come after: a Bode view open (E_STATE 1) and a bad X-Y value gives E_BAD_ARG 11
    sim.device.ui_set_display(P.DisplayMode.BODE)
    assert refused(scope, zero_view(mask=int(M.XY), xy=5).pack()) == (P.Status.E_BAD_ARG, 11)
    assert refused(scope, zero_view(mask=int(M.XY), xy=1).pack()) == (P.Status.E_STATE, P.VIEW_ST_BODE)
    # a span without the spectrum (E_STATE 2) with a bad span index: E_BAD_ARG 26
    sim.device.bode.close()
    assert refused(scope, zero_view(mask=int(M.SPEC_SPAN), spec_span=30).pack()) == (P.Status.E_BAD_ARG, 26)


def test_set_view_state_host_capture_pending(scope, sim):
    d = sim.device
    d.acq_state = P.AcqState.ARMED
    try:
        for v in (zero_view(mask=int(M.ROLL), roll=1, timeperdiv=8), zero_view(mask=int(M.ROLL), roll=0),
                  zero_view(mask=int(M.SPEC_SPAN | M.MODE), display_mode=1, spec_span=10)):
            assert refused(scope, v.pack()) == (P.Status.E_STATE, P.VIEW_ST_HOST)
        # a Spectrum mode without roll does not move the time base: fine
        assert raw_set(scope, zero_view(mask=int(M.MODE), display_mode=1)).display_mode == 1
        raw_set(scope, zero_view(mask=int(M.MODE), display_mode=0))
        d.acq_state = P.AcqState.IDLE
        raw_set(scope, zero_view(mask=int(M.ROLL), roll=1, timeperdiv=5))
        d.acq_state = P.AcqState.TRIGGERED
        assert refused(scope, zero_view(mask=int(M.MODE), display_mode=2).pack()) == (P.Status.E_STATE, 0)
        assert scope.get_view().roll == 1
        with pytest.raises(DeviceError) as e:  # SET_TIMEBASE's roll index too
            scope.set_timebase(ui_index=3)
        assert (e.value.status, e.value.detail) == (P.Status.E_STATE, 0)
    finally:
        d.acq_state = P.AcqState.IDLE


def test_set_view_state_bode_open(scope, sim):
    d = sim.device
    for bit in (M.ROLL, M.XY, M.PHOSPHOR, M.PERSIST, M.PALETTE, M.PHOS_CLEAR, M.SPEC_SPAN, M.SPEC_CENTRE):
        d.ui_set_display(P.DisplayMode.BODE)
        assert scope.status().display_mode == P.DisplayMode.BODE
        assert refused(scope, zero_view(mask=int(bit), roll=1, persistence=1, spec_span=10).pack()) == \
            (P.Status.E_STATE, P.VIEW_ST_BODE)
        assert scope.get_view().display_mode == P.DisplayMode.BODE
    # the spectrum's Analyse rows may be set with the Bode view open (kept for the spectrum)
    v = raw_set(scope, zero_view(mask=int(M.SPEC_WINDOW | M.SPEC_SCALE), spec_window=2, spec_scale=2))
    assert v.display_mode == P.DisplayMode.BODE and (v.spec_window, v.spec_scale) == (2, 2)
    # MODE in the same request closes the view first
    v = raw_set(scope, zero_view(mask=int(M.MODE | M.XY), display_mode=0, xy=1))
    assert v.display_mode == 0 and v.xy == 1 and v.effects & E.BODE_CLOSED and not d.bode.shown


def test_set_view_state_spectrum_not_shown(scope, sim):
    for bit in (M.SPEC_SPAN, M.SPEC_CENTRE):
        assert refused(scope, zero_view(mask=int(bit), spec_span=10).pack()) == (P.Status.E_STATE, P.VIEW_ST_SPEC)
        assert refused(scope, zero_view(mask=int(bit | M.MODE), display_mode=0).pack()) == (P.Status.E_STATE, 2)
    v = raw_set(scope, zero_view(mask=int(M.MODE | M.SPEC_SPAN), display_mode=3, spec_span=20))
    assert v.display_mode == 3 and v.spec_span == 20
    # shown: no MODE needed; MODE 0 in the same request leaves it: refused
    assert raw_set(scope, zero_view(mask=int(M.SPEC_SPAN), spec_span=21)).spec_span == 21
    assert refused(scope, zero_view(mask=int(M.MODE | M.SPEC_CENTRE), display_mode=0).pack()) == (P.Status.E_STATE, 2)


def test_set_view_state_channel_off(scope, sim):
    d = sim.device
    d.ui_set_channel(1, enable=0)
    assert refused(scope, zero_view(mask=int(M.SPEC_CHANNEL), spec_channel=2).pack()) == (P.Status.E_STATE, 3)
    assert refused(scope, zero_view(mask=int(M.SPEC_CHANNEL), spec_channel=1).pack()) == (P.Status.E_STATE, 3)
    assert refused(scope, zero_view(mask=int(M.SPEC_HISTORY), spec_history=1).pack()) == (P.Status.E_STATE, 3)
    assert raw_set(scope, zero_view(mask=int(M.SPEC_CHANNEL), spec_channel=0)).spec_channel == 0
    # both off: 0 and 1 are accepted (the touch rule), 2 and the history channel are not
    d.ui_set_channel(0, enable=0)
    assert raw_set(scope, zero_view(mask=int(M.SPEC_CHANNEL), spec_channel=1)).ch_enabled == 0
    assert refused(scope, zero_view(mask=int(M.SPEC_CHANNEL), spec_channel=2).pack()) == (P.Status.E_STATE, 3)
    assert refused(scope, zero_view(mask=int(M.SPEC_HISTORY), spec_history=0).pack()) == (P.Status.E_STATE, 3)


def test_set_view_while_logging(scope, sim):
    scope.log_start(1, P.LOG_FMT_RAW8, 399)
    try:
        assert sim.device.logging
        assert scope.get_view().display_mode == 0  # GET_VIEW is allowed while logging
        assert refused(scope, zero_view(mask=int(M.XY), xy=1).pack()) == (P.Status.E_STATE, P.LOG_E_STATE_LOGGING)
    finally:
        scope.log_stop()
    assert raw_set(scope, zero_view(mask=int(M.XY), xy=1)).xy == 1


def test_set_view_busy_details(scope, sim):
    d = sim.device
    d.ui_busy, d.ui_hold = True, P.BusyDetail.SAVE
    try:
        assert refused(scope, zero_view(mask=int(M.XY), xy=1).pack()) == (P.Status.E_BUSY, P.BusyDetail.SAVE)
    finally:
        d.ui_busy, d.ui_hold = False, 0


# --- SET_VIEW effects and side effects (sections 3.1, 5, 7) ----------------------------------------------------


def test_spectrum_mode_from_roll(scope, sim):
    seq = scope.status().settings_seq
    v = scope.set_view(roll=1, timeperdiv=8)
    assert v.roll and v.timeperdiv == 8 and v.effects & E.TIMEBASE_CHANGED
    tb = scope.get_timebase(cached=False)
    assert (tb.timeperdiv_index, tb.samplerate_index, tb.divider) == (8, 20, P.SAMPLE_RATE_DIVIDERS[-1])
    assert scope.status().settings_seq != seq
    assert not v.spec_state & P.VIEW_SPEC_AVAILABLE and not v.phosphor_state & P.VIEW_PHOS_AVAILABLE
    v = scope.set_view(display_mode=2)
    assert v.display_mode == 2 and v.spectrum_view == 1 and not v.roll and v.timeperdiv == P.VIEW_ROLL_OFF_TB
    assert v.effects & E.ROLL_FORCED_OFF and v.effects & E.TIMEBASE_CHANGED
    tb = scope.get_timebase(cached=False)
    assert (tb.timeperdiv_index, tb.divider) == (20, P.SAMPLE_RATE_DIVIDERS[P.TIME_PER_DIV_SAMPLE_RATE[20]])
    assert scope.status().display_mode == 2
    # same mode again: no change
    assert scope.set_view(display_mode=2).effects & (E.ROLL_FORCED_OFF | E.TIMEBASE_CHANGED) == 0


def test_roll_ends_the_spectrum_and_suppresses_phosphor(scope, sim):
    v = scope.set_view(display_mode=1, phosphor=1)
    assert v.display_mode == 1 and v.phosphor == 1 and not v.phosphor_state & P.VIEW_PHOS_DRAWN
    assert v.effects & E.PHOSPHOR_SUSPENDED
    v = scope.set_view(roll=1, timeperdiv=0)
    assert v.display_mode == 0 and v.roll and v.effects & E.SPECTRUM_ENDED and v.effects & E.PHOSPHOR_SUSPENDED
    with pytest.raises(DeviceError) as e:  # READ_SPECTRUM keeps its rule: needs display_mode 1..3
        scope.read_spectrum("CH1")
    assert e.value.status == P.Status.E_STATE
    with pytest.raises(DeviceError) as e:  # AUTO_SET in roll: E_STATE 1
        scope.auto_set()
    assert (e.value.status, e.value.detail) == (P.Status.E_STATE, P.AUTOSET_E_ROLL)
    # roll off: the phosphor is drawn again (the switch was kept); its map starts cleared
    v = scope.set_view(roll=0)
    assert v.display_mode == P.DisplayMode.PHOSPHOR and v.phosphor_state & P.VIEW_PHOS_DRAWN
    assert v.effects & E.PHOSPHOR_CLEARED and v.effects & E.TIMEBASE_CHANGED and not v.effects & E.PHOSPHOR_SUSPENDED
    assert scope.status().display_mode == P.DisplayMode.PHOSPHOR and v.timeperdiv == 20
    # roll 0 when not rolling: no change
    assert scope.set_view(roll=0).effects & E.TIMEBASE_CHANGED == 0
    # the spectrum takes the phosphor off, Scope brings it back
    v = scope.set_view(display_mode=3)
    assert v.display_mode == 3 and v.effects & E.PHOSPHOR_CLEARED and v.effects & E.PHOSPHOR_SUSPENDED
    v = scope.set_view(display_mode=0)
    assert v.display_mode == P.DisplayMode.PHOSPHOR and v.effects & E.PHOSPHOR_CLEARED


def test_roll_time_base_only_when_already_rolling(scope, sim):
    scope.set_view(roll=1, timeperdiv=2)
    v = scope.set_view(roll=1, timeperdiv=6)
    assert v.timeperdiv == 6 and v.effects & E.TIMEBASE_CHANGED
    assert scope.set_view(roll=1, timeperdiv=6).effects & E.TIMEBASE_CHANGED == 0


def test_phosphor_settings_and_clear(scope, sim):
    v = scope.set_view(phosphor=1)
    assert v.display_mode == P.DisplayMode.PHOSPHOR and v.effects & E.PHOSPHOR_CLEARED
    v = scope.set_view(persistence=3, palette=1)
    assert (v.persistence, v.palette) == (3, 1) and v.effects & E.PHOSPHOR_CLEARED
    v = scope.set_view(persistence=3, palette=0)
    assert v.palette == 0 and not v.effects & E.PHOSPHOR_CLEARED  # the palette does not clear
    assert scope.set_view(clear_phosphor=True).effects & E.PHOSPHOR_CLEARED
    v = scope.set_view(phosphor=0)
    assert v.display_mode == 0 and v.effects & E.PHOSPHOR_CLEARED
    # persisted settings may be set with the switch off; display mode 4 is not writable
    v = scope.set_view(xy=1, persistence=0)
    assert v.xy and v.persistence == 0 and v.display_mode == 0


def test_spectrum_settings_in_any_mode_and_reset(scope, sim):
    v = scope.set_view(spec_channel=2, spec_window=0, spec_log2n=10, spec_average=4, spec_scale=0, spec_ref_db=-37)
    assert v.display_mode == 0
    assert (v.spec_channel, v.spec_window, v.spec_log2n, v.spec_average, v.spec_scale, v.spec_ref_db) == \
        (2, 0, 10, 4, 0, -37)
    sim.device.ui_set_spectrum(True)
    assert scope.get_view().spec_window == 0  # kept for the spectrum
    scope.set_view(display_mode=3, spec_span=15)
    v = scope.set_view(spec_reset=True)
    assert (v.spec_log2n, v.spec_window, v.spec_scale, v.spec_ref_db, v.spec_average) == (11, 1, 1, 0, 1)
    assert v.spectrum_view == 0 and v.display_mode == 1  # Reset gives the Spectrum variant
    assert v.spec_span == 20 and v.spec_start_mhz == 0  # the current rate's whole axis (10 MSa/s: 0 .. 5 MHz)
    # reset first, then the fields of the same request
    v = scope.set_view(spec_reset=True, spec_window=2)
    assert v.spec_window == 2 and v.spec_log2n == 11


def test_spectrum_fft_limited_by_the_record(scope, sim):
    v = scope.set_view(spec_log2n=12)
    assert v.spec_log2n == 12 and v.spec_log2n_used == 11 and v.effects & E.FFT_LIMITED  # a 3000-sample record
    scope.set_trigger(total_samples=8000)
    scope.capture(["CH1"])
    v = scope.set_view(spec_log2n=12)
    assert v.spec_log2n_used == 12 and not v.effects & E.FFT_LIMITED


def test_history_channel(scope, sim):
    v = scope.set_view(spec_history=1)
    assert v.spec_history == 1 and v.spec_channel == 1  # not both: the Analyse channel follows
    v = scope.set_view(spec_channel=2, spec_history=0)
    assert (v.spec_channel, v.spec_history) == (2, 0)
    assert scope.set_view(spec_history=1).spec_history == 1


def test_span_and_centre(scope, sim):
    scope.set_view(display_mode=1)
    v = scope.get_view()
    assert v.spec_span == 20 and v.spec_centre_mhz == 2_500_000_000  # 10 MSa/s: the whole axis 0 .. 5 MHz
    v = scope.set_view(spec_centre_mhz=100_000_000)  # centred low, then zoom in
    assert v.effects & E.CENTRE_CLAMPED and v.spec_centre_mhz == 2_500_000_000  # the whole axis: nothing to pan
    v = scope.set_view(spec_span=16, spec_centre_mhz=0)
    assert v.spec_span < 20 and v.effects & E.CENTRE_CLAMPED
    assert v.spec_start_mhz == 0 and v.spec_stop_mhz == P.spec_span_hz(v.spec_span) * 1000
    assert v.spec_span == 16 and v.spec_centre_mhz == 100_000_000  # 200 kHz from 0
    # 2 kHz about 100 kHz needs a rate with fewer than 16 bins in the span: the zoom stops at 5 kHz, and the ladder
    # gives that cell its rate (one rate write, slower than 10 MSa/s)
    v = scope.set_view(spec_span=10)
    assert v.spec_span == 11 and v.effects & E.SPAN_LIMITED and v.effects & E.TIMEBASE_CHANGED
    tb = scope.get_timebase(cached=False)
    assert tb.sample_rate_hz == 500_000 and tb.sample_rate_hz / 2 >= v.spec_stop_mhz / 1000
    # a pan keeps the rate; about a low centre the zoom gets to 2 kHz
    v = scope.set_view(spec_centre_mhz=0)
    assert v.effects & E.CENTRE_CLAMPED and v.spec_start_mhz == 0 and not v.effects & E.TIMEBASE_CHANGED
    v = scope.set_view(spec_span=10)
    assert v.spec_span == 10 and not v.effects & E.SPAN_LIMITED and v.effects & E.TIMEBASE_CHANGED
    assert v.spec_centre_mhz == 2_500_000  # 2 kHz about 2.5 kHz (the pan's clamp): 1.5 .. 3.5 kHz needs 10 kSa/s
    assert scope.get_timebase(cached=False).sample_rate_hz == 10_000
    # zoomed out to the full axis: the rate rises again
    v = scope.set_view(spec_span=23)
    assert v.spec_span == 23 and (v.spec_start_mhz, v.spec_stop_mhz) == (0, 25_000_000_000)
    v = scope.set_view(spec_span=0)  # 1 Hz is past the zoom-in end (16 bins / 2.048 s)
    assert v.effects & E.SPAN_LIMITED and v.spec_span > 0
    # stopped: the span stays on the record's rate (no rate change), and pans clamp to its axis
    scope.set_acq_state(P.RunState.STOP)
    rate = scope.get_timebase(cached=False).sample_rate_hz
    v = scope.set_view(spec_span=23)
    assert not v.spec_state & P.VIEW_SPEC_RATE_FREE and not v.effects & E.TIMEBASE_CHANGED
    assert scope.get_timebase(cached=False).sample_rate_hz == rate


def test_spectrum_auto_ended(scope, sim):
    scope.set_view(display_mode=1)
    sim.device.ui_spectrum_auto(True)
    v = scope.get_view()
    assert v.spec_state & P.VIEW_SPEC_AUTO
    v = scope.set_view(xy=0)  # not a spectrum row: Auto keeps running
    assert v.spec_state & P.VIEW_SPEC_AUTO and not v.effects & E.AUTO_ENDED
    v = scope.set_view(spec_scale=2)
    assert v.effects & E.AUTO_ENDED and not v.spec_state & P.VIEW_SPEC_AUTO


def test_touch_hooks_show_in_get_view(scope, sim):
    d = sim.device
    d.ui_set_display(P.DisplayMode.WATERFALL)
    v = scope.get_view()
    assert (v.display_mode, v.spectrum_view) == (2, 1) and scope.status().display_mode == 2
    d.ui_set_roll(True, 4)
    v = scope.get_view()
    assert v.roll and v.timeperdiv == 4 and v.display_mode == 0 and v.spectrum_view == 1  # the variant is kept
    d.ui_set_phosphor(True, persistence=2)
    assert scope.get_view().display_mode == 0  # rolling: not drawn
    d.ui_set_roll(False)
    v = scope.get_view()
    assert v.display_mode == P.DisplayMode.PHOSPHOR and v.persistence == 2 and v.timeperdiv == 20


def test_bode_mode_closes_and_restores(scope, sim):
    d = sim.device
    scope.set_view(display_mode=1)
    d.ui_set_display(P.DisplayMode.BODE)
    v = scope.set_view(display_mode=0)
    assert v.effects & E.BODE_CLOSED and v.display_mode == 0 and not d.bode.shown


# --- SET_TIMEBASE roll indices (section 6) ---------------------------------------------------------------------


def test_set_timebase_roll_indices(scope, sim):
    sim.device.ui_set_spectrum(True)
    seq = scope.status().settings_seq
    tb = scope.set_timebase(ui_index=5)
    assert (tb.timeperdiv_index, tb.samplerate_index, tb.divider) == (5, 23, P.SAMPLE_RATE_DIVIDERS[-1])
    v = scope.get_view()
    assert v.roll and v.timeperdiv == 5 and v.display_mode == 0  # the spectrum ended
    assert scope.status().settings_seq != seq
    for idx in (9, 10):
        with pytest.raises(DeviceError) as e:
            scope.set_timebase(ui_index=idx)
        assert (e.value.status, e.value.detail) == (P.Status.E_UNSUPPORTED, 4)
    assert scope.get_view().timeperdiv == 5
    tb = scope.set_timebase(ui_index=24)  # a short time base leaves roll
    assert tb.timeperdiv_index == 24 and not scope.get_view().roll
    with pytest.raises(DeviceError) as e:
        scope.set_timebase(ui_index=35)
    assert (e.value.status, e.value.detail) == (P.Status.E_BAD_ARG, 4)


def test_set_timebase_roll_closes_bode(scope, sim):
    sim.device.ui_set_display(P.DisplayMode.BODE)
    scope.set_timebase(ui_index=8)  # F_SCOPE: the Frequency response view closes first
    assert not sim.device.bode.shown and scope.get_view().roll


# --- MCP tools -----------------------------------------------------------------------------------------------


def test_view_tools(sim_factory, tmp_path):
    from test_server import client_for
    srv = sim_factory(signal="sine:freq=10kHz,amp=0.25")

    async def main():
        async with client_for(srv, tmp_path) as c:
            tools = {t.name: t for t in (await c.session.list_tools()).tools}
            for name in ("scope_view", "scope_spectrum_settings"):
                assert "Safety tier 1" in tools[name].description and not tools[name].annotations.readOnlyHint
            props = tools["scope_view"].inputSchema["properties"]
            assert set(props) == {"mode", "roll", "roll_time_per_div", "xy", "phosphor", "persistence", "palette",
                                  "clear_phosphor"}
            props = tools["scope_spectrum_settings"].inputSchema["properties"]
            assert set(props) == {"mode", "analyse", "history_channel", "window", "fft_length", "average",
                                  "scale_db_per_div", "ref_level_db", "span", "centre", "reset"}
            assert "roll_time_per_div" in tools["scope_set_timebase"].inputSchema["properties"]

            r = await c.call("scope_view")
            assert r["view"]["display_mode"] == "scope" and r["effects"] == [] and r["applied"] == {}
            r = await c.call("scope_view", roll=True)
            assert r["applied"] == {"roll": True, "roll_time_per_div": "100ms"} and "TIMEBASE_CHANGED" in r["effects"]
            assert any("roll mode" in cv for cv in r["caveats"])
            r = await c.call("scope_view", roll_time_per_div="2s")
            assert r["view"]["roll_time_per_div"] == "2s" and r["view"]["ui_timeperdiv_index"] == 4
            r = await c.call("scope_view", roll=True)  # already rolling: the time base is kept
            assert r["view"]["roll_time_per_div"] == "2s"
            r = await c.call("scope_view", mode="spectrum")
            assert r["view"]["display_mode"] == "spectrum" and "ROLL_FORCED_OFF" in r["effects"]
            assert any("roll was switched off" in cv for cv in r["caveats"])
            assert "needs roll off" in await c.fails("scope_view", mode="density", roll=True)
            assert "roll=false" in await c.fails("scope_view", roll=False, roll_time_per_div="1s")
            r = await c.call("scope_view", phosphor=True, persistence="infinite", palette="heat")
            assert r["applied"] == {"persistence": "infinite", "palette": "heat", "phosphor": True}
            assert "PHOSPHOR_SUSPENDED" in r["effects"]
            r = await c.call("scope_view", mode="scope", xy=True)
            assert r["view"]["display_mode"] == "phosphor" and r["view"]["xy"] and "PHOSPHOR_CLEARED" in r["effects"]
            st = await c.call("scope_status", detail=True)
            assert st["display_mode"] == "phosphor" and st["view"]["xy"] and st["view"]["phosphor_switch"]

            # scope_spectrum_settings
            await c.call("scope_set_timebase", sample_rate="10MS/s")
            assert "Spectrum view shown" in await c.fails("scope_spectrum_settings", span="10kHz")
            r = await c.call("scope_spectrum_settings", mode="spectrum", analyse="ch1", window="flattop",
                             fft_length=1024, average="max_hold", scale_db_per_div=5, ref_level_db=-20)
            sp = r["spectrum"]
            assert r["display_mode"] == "spectrum" and sp["window"] == "flattop" and sp["fft_length"] == 1024
            assert sp["average"] == "max_hold" and sp["scale_db_per_div"] == 5 and sp["ref_level_db"] == -20
            assert r["applied"]["average"] == "max_hold" and r["applied"]["mode"] == "spectrum"
            r = await c.call("scope_spectrum_settings", average=16, centre=0, span="15kHz")
            assert r["spectrum"]["average"] == 16 and r["spectrum"]["span_hz"] == 20_000
            assert r["spectrum"]["start_hz"] == 0 and r["set_view_requests"] >= 2  # zoom, pan, zoom
            assert "SPAN_LIMITED" not in r["effects"] and "CENTRE_CLAMPED" in r["effects"]
            assert any("snapped" in cv for cv in r["caveats"]) and "TIMEBASE_CHANGED" in r["effects"]
            assert any("sample rate now" in cv for cv in r["caveats"])
            r = await c.call("scope_spectrum_settings", span="full", reset=True)
            assert r["spectrum"]["span_hz"] == "full" and r["spectrum"]["window"] == "hann"
            assert "average" in await c.fails("scope_spectrum_settings", average=8)
            await c.call("scope_set_channel", channel="CH2", enabled=False)
            assert "channel named is off" in await c.fails("scope_spectrum_settings", analyse="both")
            r = await c.call("scope_spectrum_settings")
            assert r["applied"] == {} and r["channels_on"] == ["CH1"]

            # scope_set_timebase roll and the Bode view rule
            r = await c.call("scope_set_timebase", roll_time_per_div="500ms")
            assert r["applied"]["ui_timeperdiv_index"] == 6 and r["applied"]["roll_time_per_div"] == "500ms"
            assert any("Spectrum view" in cv for cv in r["caveats"])
            assert "exactly one" in await c.fails("scope_set_timebase", roll_time_per_div="1s", divider=19)
            srv.device.ui_set_display(P.DisplayMode.BODE)
            assert "set the display mode in the same call" in await c.fails("scope_view", xy=False)
            r = await c.call("scope_view", mode="scope", xy=False)
            assert "BODE_CLOSED" in r["effects"]

        audit = [json.loads(line) for line in (tmp_path / "audit.jsonl").read_text().splitlines()]
        tools_logged = [a["tool"] for a in audit]
        assert "scope_view" in tools_logged and "scope_spectrum_settings" in tools_logged
        assert all(a["tier"] >= 1 for a in audit)
        # reads are audited as tier 0, i.e. not written
        assert not any(a["tool"] == "scope_view" and a["args"] == {} for a in audit)
        first = next(a for a in audit if a["tool"] == "scope_view" and a["status"] == "ok")
        assert first["args"] == {"roll": True} and first["applied"]["roll"] is True
        assert any(a["tool"] == "scope_view" and a["status"].startswith("error") for a in audit)

    anyio.run(main)


def test_view_tools_need_protocol_1_33(sim_factory, tmp_path):
    from test_server import client_for
    srv = sim_factory(proto_minor=32)

    async def main():
        async with client_for(srv, tmp_path) as c:
            for tool, kw in (("scope_view", {}), ("scope_spectrum_settings", {"window": "hann"}),
                             ("scope_set_timebase", {"roll_time_per_div": "1s"})):
                assert "needs protocol 1.33" in await c.fails(tool, **kw)
            st = await c.call("scope_status", detail=True)
            assert "view" not in st
    anyio.run(main)


def test_host_vectors_match_the_simulator(sim):
    from fnirsi1013d import vectors as V
    vec = {v["name"]: v for v in V.build_host_vectors_1_33()}
    boot = P.decode_frame(bytes.fromhex(vec["host_resp_view_1_33"]["hex"]))
    assert boot.payload == sim.device.view().pack()
    req = P.decode_frame(bytes.fromhex(vec["host_req_set_view_mode_spectrum"]["hex"]))
    assert req.cmd == P.Cmd.SET_VIEW and len(req.payload) == 64 and P.View.unpack(req.payload).mask == M.MODE
    err = P.decode_frame(bytes.fromhex(vec["host_resp_set_view_e_state_bode"]["hex"]))
    assert err.status == P.Status.E_STATE and P.parse_error_payload(err.payload)[0] == P.VIEW_ST_BODE
