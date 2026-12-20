"""Branch integration: P2 (protocol 1.34, caps bit 29 UI_DISPLAY) and REBOOT (1.36, caps bit 31) merged on top of P1
(1.33, caps bit 28), and the CAN FD eye of canfd-p4 (caps bit 30, no minor of its own; 1.35 is reserved and unused).
Checks that the simulator, the firmware's sources (its mock answers GET_INFO from them; test_session.c
`test_integration_caps` runs the C side) and the shared vectors agree, and that REBOOT and the P2 commands coexist
(no hardware)."""

from __future__ import annotations

import re
import struct
import time
from pathlib import Path

import pytest

from fnirsi1013d import protocol as P
from fnirsi1013d import reboot as RB
from fnirsi1013d import vectors as V
from fnirsi1013d.scope import DeviceError, Scope, ScopeError

FW = Path(__file__).resolve().parents[2] / "firmware" / "scope"
CAP_BITS = {28: P.Caps.UI_CONTROL, 29: P.Caps.UI_DISPLAY, 31: P.Caps.REBOOT}
P2_CMDS = (P.Cmd.GET_DISPLAY, P.Cmd.SET_DISPLAY, P.Cmd.GET_CARDS, P.Cmd.SET_CARDS)


def fw_text(name: str) -> str:
    p = FW / name
    if not p.is_file():
        pytest.skip(f"no firmware sources next to this package ({p})")
    return p.read_text(encoding="utf-8", errors="replace")


def test_numbering_constants():
    assert P.REBOOT_MINOR == 36 and P.PROTO_MINOR == P.INSTALL_CHECK_MINOR == 42 and P.RECWIDTH_MINOR == 41 and P.MASK_MODE_MINOR == 40 and P.ACK_FILTER_MINOR == 39 and P.QUALITY_MINOR == 38 and P.SAVE_PICTURE_MINOR == 37 and P.DISPLAY_MINOR == 34 and P.VIEW_MINOR == 33
    for bit, cap in CAP_BITS.items():
        assert cap == 1 << bit
    assert P.Caps.CANFD_EYE == 1 << 30 and P.EYE_FIRST_MINOR == 36  # canfd-p4: detected by the bit only
    assert P.CMD_CAP[P.Cmd.REBOOT] == P.Caps.REBOOT
    for cmd in P2_CMDS:
        assert P.CMD_CAP[cmd] == P.Caps.UI_DISPLAY


def test_firmware_sources_agree():
    """The firmware mock's GET_INFO comes from these defines and pc_variant_init's caps word."""
    h = fw_text("pc_protocol.h")
    assert int(re.search(r"#define PC_PROTO_MINOR\s+(\d+)", h).group(1)) == P.PROTO_MINOR
    for name, bit in (("UI_CONTROL", 28), ("UI_DISPLAY", 29), ("CANFD_EYE", 30), ("REBOOT", 31)):
        assert int(re.search(rf"#define PC_CAP_{name}\s+\(1u << (\d+)\)", h).group(1)) == bit
    c = fw_text("pc_cmds.c")
    init = c[c.index("void pc_variant_init"):]
    init = init[:init.index("#if PC_DEBUG")]
    for name in ("UI_CONTROL", "UI_DISPLAY", "CANFD_EYE", "REBOOT"):
        assert f"PC_CAP_{name} |" in init
    for name, val in (("REBOOT", P.Cmd.REBOOT), ("GET_DISPLAY", P.Cmd.GET_DISPLAY), ("SET_CARDS", P.Cmd.SET_CARDS)):
        m = re.search(rf"#define PC_CMD_{name}\s+(0x[0-9A-Fa-f]+)", h)
        assert m and int(m.group(1), 16) == val
    # every expectation of the firmware's host tests on the minor (GET_INFO, #VER, the diagnostics report)
    ts, td = fw_text("host_tests/test_session.c"), fw_text("host_tests/test_diag.c")
    assert set(re.findall(r"proto=1\.(\d+)", ts)) == {str(P.PROTO_MINOR)}
    assert set(re.findall(r"protocol 1\.(\d+), git", td)) == {str(P.PROTO_MINOR)}
    minors = {int(n) for n in re.findall(r"T_EQ\(r\.p\[1\], (\d+)\)", ts) if 30 <= int(n) <= 42}  # GET_INFO byte 1
    assert minors == {P.PROTO_MINOR}


def test_simulator_advertises_28_29_31(scope):
    i = scope.info
    assert (i.proto_major, i.proto_minor) == (1, P.PROTO_MINOR)  # 1.38: EYE_GET_QUALITY / EYE_SET_QUALITY
    for bit in CAP_BITS:
        assert i.caps >> bit & 1, bit
    assert i.caps >> 30 & 1  # canfd-p4: CANFD_EYE
    assert scope.has_view and scope.has_display and scope.has_reboot and scope.has_eye


def test_simulator_ver_says_1_36(sim):
    assert f"proto=1.{P.PROTO_MINOR}," in sim.device.handle_ascii("#VER")


@pytest.mark.parametrize("minor,display,reboot", [(33, False, False), (34, True, False), (35, True, False),
                                                  (36, True, True)])
def test_gating_by_minor_and_cap(sim_factory, minor, display, reboot):
    """A 1.34 / 1.35 build has the P2 commands but no REBOOT; the client checks the minor and the cap bit."""
    srv = sim_factory(proto_minor=minor)
    s = Scope.connect(srv.url)
    try:
        assert (s.has_display, s.has_reboot) == (display, reboot)
        assert bool(s.info.caps & P.Caps.REBOOT) == reboot and bool(s.info.caps & P.Caps.UI_DISPLAY) == display
        if not reboot:
            with pytest.raises(DeviceError) as e:
                s.t.request(P.Cmd.REBOOT, P.RebootReq().pack(), retries=0)
            assert e.value.status == P.Status.E_UNKNOWN_CMD
    finally:
        s.close()


@pytest.mark.parametrize("cleared", [P.Caps.REBOOT, P.Caps.UI_DISPLAY])
def test_one_cap_cleared_leaves_the_other(sim_factory, cleared):
    srv = sim_factory(caps_clear=int(cleared))
    s = Scope.connect(srv.url)
    try:
        assert s.info.proto_minor == P.PROTO_MINOR
        assert s.has_reboot == (cleared != P.Caps.REBOOT) and s.has_display == (cleared != P.Caps.UI_DISPLAY)
        if cleared == P.Caps.REBOOT:
            assert s.get_display().mask == P.DISPLAY_M_ALL
        else:
            with pytest.raises(ScopeError, match="protocol 1.34"):
                s.get_display()
    finally:
        s.close()


def test_reboot_and_p2_coexist(sim_factory):
    srv = sim_factory(reboot_return_s=0.2)
    sec = bytearray(srv.device.sd.read(P.BOOT_MODE_SECTOR, 1))
    sec[P.BOOT_MODE_OFFSET] = 4  # the boot menu with the open firmware preselected
    srv.device.sd.put(P.BOOT_MODE_SECTOR, bytes(sec))
    s = Scope.connect(srv.url)
    try:
        s.set_display(grid=0)
        cards = s.get_cards()
        # a refused REBOOT leaves the P2 state and the session alone
        f = s.t.request(P.Cmd.REBOOT, P.RebootReq(magic=P.ENTER_FEL_MAGIC).pack(), check=False, retries=0)
        assert f.status == P.Status.E_BAD_ARG and struct.unpack_from("<H", f.payload)[0] == P.REBOOT_D_MAGIC
        assert srv.device.reboots == 0 and s.get_display().grid == 0 and s.get_cards().pack() == cards.pack()
        # every P2 command (the SETs with mask 0: a read through SET) answers and never resets
        d0, c0 = bytearray(s.get_display().pack()), bytearray(s.get_cards().pack())
        d0[0:4], c0[0] = bytes(4), 0
        for cmd, body in ((P.Cmd.GET_DISPLAY, b""), (P.Cmd.SET_DISPLAY, bytes(d0)), (P.Cmd.GET_CARDS, b""),
                          (P.Cmd.SET_CARDS, bytes(c0))):
            assert s.t.request(cmd, body, check=False).status == P.Status.OK, cmd
        assert srv.device.reboots == 0
        t0 = time.monotonic()
        r = s.reboot(save=True, delay_ms=0)
        assert r.boot_mode_known == 4
    finally:
        s.close()
    assert srv.device.reboots == 1
    RB.wait_for_scope(srv.url, t0, 5.0)
    s = Scope.connect(srv.url)
    try:
        assert s.has_display and s.has_reboot and s.info.proto_minor == P.PROTO_MINOR
        assert s.get_display().grid == 0  # the simulator keeps one live set of settings across the restart
        assert s.get_cards().mask == P.CARDS_M_ALL
    finally:
        s.close()


def test_vectors_1_34_and_1_36_together():
    vec = {v["name"]: v for v in V.build_host_vectors()}
    names_34 = {v["name"] for v in V.build_host_vectors_1_34()}
    names_36 = {v["name"] for v in V.build_host_vectors_1_36()}
    assert names_34 and names_36 and not names_34 & names_36 and (names_34 | names_36) <= set(vec)
    reqs = {}
    for name in names_34 | names_36:
        f = P.decode_frame(bytes.fromhex(vec[name]["hex"]))
        if name.startswith("host_req"):
            assert f.seq not in reqs, (name, reqs.get(f.seq))
            reqs[f.seq] = name
    r = P.decode_frame(bytes.fromhex(vec["host_req_reboot_save"]["hex"]))
    assert r.cmd == P.Cmd.REBOOT and r.payload == P.RebootReq(delay_ms=250).pack()
    path = V.DEFAULT_PATH
    if path is not None and path.is_file():
        assert V.check_file(path) == []
        text = path.read_text(encoding="utf-8")
        for name in names_34 | names_36:
            assert f'"{name}"' in text


def test_install_check_constants_agree_with_the_firmware():
    """fw 0.4.19: every threshold of the install check is one number in eye_core.h and in canfd_eye.py (the two engines are bit-exact)."""
    from fnirsi1013d import canfd_eye as E
    h = fw_text("eye_core.h")

    def define(name: str) -> int:
        m = re.search(rf"#define {name}\s+\(?(-?\d+)\)?", h)
        assert m, name
        return int(m.group(1))

    for c, py in (("EYE_NS_SWING_DIFF_MV", E.NS_SWING_DIFF_MV), ("EYE_NS_SWING_SE_MV", E.NS_SWING_SE_MV), ("EYE_NS_CLOSE", E.NS_CLOSE),
                  ("EYE_QG_NOSIG", E.QG_NOSIG), ("EYE_LN_DOM_MV", E.LN_DOM_MV), ("EYE_LN_REC_HI_MV", E.LN_REC_HI_MV),
                  ("EYE_LN_REC_LO_MV", E.LN_REC_LO_MV), ("EYE_LN_NEG_MV", E.LN_NEG_MV), ("EYE_LN_MIN_N", E.LN_MIN_N),
                  ("EYE_LN_BIN_MV", E.LN_BIN_MV), ("EYE_LN_GUARD_MIN", E.LN_GUARD_MIN), ("EYE_LN_ISO_REC_LO", E.LN_ISO_REC[0]),
                  ("EYE_LN_ISO_REC_HI", E.LN_ISO_REC[1]), ("EYE_LN_ISO_HDOM_LO", E.LN_ISO_HDOM[0]), ("EYE_LN_ISO_HDOM_HI", E.LN_ISO_HDOM[1]),
                  ("EYE_LN_ISO_LDOM_LO", E.LN_ISO_LDOM[0]), ("EYE_LN_ISO_LDOM_HI", E.LN_ISO_LDOM[1]), ("EYE_LN_TOL_MV", E.LN_TOL_MV),
                  ("EYE_EV_N", 16), ("EYE_EV_STEP_MV", E.EV_STEP_MV), ("EYE_EV_REF_N", E.EV_REF_N), ("EYE_EV_CAP_N", E.EV_CAP_N),
                  ("EYE_HINT_MAX", E.HINT_MAX), ("EYE_HINT_TERM_HI_MV", E.HINT_TERM_HI_MV), ("EYE_HINT_LOAD_LO_MV", E.HINT_LOAD_LO_MV),
                  ("EYE_HINT_LOAD_MIN_MV", E.HINT_LOAD_MIN_MV), ("EYE_HINT_CM_SPREAD_MV", E.HINT_CM_SPREAD_MV),
                  ("EYE_HINT_CM_SHIFT_MV", E.HINT_CM_SHIFT_MV), ("EYE_HINT_REFL_MIN_PM", E.HINT_REFL_MIN_PM),
                  ("EYE_HINT_REFL_MIN_DM", E.HINT_REFL_MIN_DM), ("EYE_QUALITY_LEN", E.QUALITY_LEN), ("EYE_QUALITY_LEN_141", E.QUALITY_LEN_141)):
        assert define(c) == py, c
    for i, name in enumerate(("NONE", "NOSIG", "RATE", "SWAP", "LEVEL", "TERM_HI", "LOAD_LO", "CM", "REFL", "EVENTS")):
        assert define(f"EYE_HINT_{name}") == i == getattr(E, f"HINT_{name}")
