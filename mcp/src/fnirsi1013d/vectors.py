"""Protocol test vectors shared with the firmware: docs/protocol-vectors.json.

The file is owned jointly. The firmware agent generates the base set with
``firmware/scope/host_tests/gen_vectors.py``; this module adds host-side vectors (names prefixed ``host_``,
``"source": "host"``) with ``--merge``, which keeps every existing vector and adds only new names (the union).

Schema (defined by the firmware generator, see the file's ``notes``):

- ``hex``: the byte stream fed to a parser in one go, followed by >= 100 ms of silence;
- ``frames``: structurally valid frames (proto_major 1, both CRCs good) a direction-agnostic parser finds, with
  ``cmd seq status flags len payload``;
- ``device_events``: what the scope's request parser reports, in order: ``frame`` (with the fields above),
  ``bad_crc`` / ``bad_len`` / ``bad_version`` (with ``cmd seq``), ``ascii`` (with ``line`` without the
  ``#``), ``ascii_overflow``. Dropped input (bad header CRC, junk, RESPONSE-flagged frames, partial frames)
  produces no event.

``host_events`` / ``device_events`` below reproduce both views with :class:`fnirsi1013d.protocol.FrameParser`
so the tests can check the Python side against the same file as the C parser.
"""

from __future__ import annotations

import dataclasses
import argparse
import json
import struct
from pathlib import Path
from typing import Any

from . import protocol as P
from .paths import checkout_path

#: docs/protocol-vectors.json of the checkout this package runs from, None for an installed wheel (pass --file)
DEFAULT_PATH: Path | None = checkout_path("docs", "protocol-vectors.json")


def _decoded(f: P.Frame) -> dict[str, Any]:
    return {"cmd": f.cmd, "seq": f.seq, "status": f.status, "flags": f.flags, "len": len(f.payload),
            "payload": f.payload.hex()}


def host_frames(data: bytes) -> list[dict[str, Any]]:
    """Direction-agnostic view: every structurally valid proto-1 frame."""
    p = P.FrameParser(max_payload=P.MAX_RESPONSE_PAYLOAD, ascii_lines=True, max_ascii=P.MAX_REQUEST_FRAME)
    out = [_decoded(e) for e in p.feed(data) if isinstance(e, P.Frame) and e.proto_major == P.PROTO_MAJOR]
    p.reset()  # >= 100 ms of silence after the stream
    return out


def device_events(data: bytes) -> list[dict[str, Any]]:
    """The device's request parser (as in the simulator): 492-byte payload limit, 63-character ASCII lines."""
    p = P.FrameParser(max_payload=P.MAX_REQUEST_PAYLOAD, ascii_lines=True, max_ascii=63)
    out: list[dict[str, Any]] = []
    for e in p.feed(data):
        if isinstance(e, P.Frame):
            if e.is_response:
                continue
            if e.proto_major != P.PROTO_MAJOR:
                out.append({"event": "bad_version", "cmd": e.cmd, "seq": e.seq})
                continue
            out.append({**_decoded(e), "event": "frame"})
        elif isinstance(e, P.BadPayloadCrc):
            if e.frame.is_response:
                continue
            if e.frame.proto_major != P.PROTO_MAJOR:
                out.append({"event": "bad_version", "cmd": e.frame.cmd, "seq": e.frame.seq})
                continue
            out.append({"event": "bad_crc", "cmd": e.frame.cmd, "seq": e.frame.seq})
        elif isinstance(e, P.Oversize):
            if e.frame.is_response:
                continue
            if e.frame.proto_major != P.PROTO_MAJOR:
                out.append({"event": "bad_version", "cmd": e.frame.cmd, "seq": e.frame.seq})
                continue
            out.append({"event": "bad_len", "cmd": e.frame.cmd, "seq": e.frame.seq})
        elif isinstance(e, P.AsciiLine):
            out.append({"event": "ascii", "line": e.text[1:]})
        elif isinstance(e, P.AsciiOverflow):
            out.append({"event": "ascii_overflow"})
    p.reset()
    return out


def _f(cmd: int, seq: int, payload: bytes = b"", status: int = 0, flags: int = 0) -> P.Frame:
    return P.Frame(cmd, seq, payload, status, flags)


def _vec(name: str, data: bytes, description: str) -> dict[str, Any]:
    return {"name": name, "description": description, "hex": data.hex(), "frames": host_frames(data),
            "device_events": device_events(data), "source": "host"}


def build_host_vectors() -> list[dict[str, Any]]:
    """Vectors the host side adds: response payloads the host must decode and a few stream cases."""
    R = P.FLAG_RESPONSE
    v = []
    info = P.InfoResp(fpga_version=0x1532, fpga_variant=2, ring_words=8192, caps=0x1803, gen_clock_hz=50_000_000,
                      max_total_samples=16382, fw_version=b"0.1.0", fw_build=0x1234ABCD, serial=b"A1B2C3D4",
                      proto_minor=0)
    v.append(_vec("host_resp_get_info_al3", _f(P.Cmd.GET_INFO, 1, info.pack()[:76], flags=R).encode(),
                  "GET_INFO response, 76 bytes, AL3 0x1532, caps PROG_TRIGGER_POS|GENERATOR_DDS|READ_LAG_UNVERIFIED|"
                  "INTERLEAVE_UNVERIFIED"))
    st = P.StatusResp(1, 3, 0x0B, 0, 42, 6609, 6209, 3, 123456, 15, 18, 0)
    v.append(_vec("host_resp_get_status_done", _f(P.Cmd.GET_STATUS, 5, st.pack()[:28], flags=R).encode(),
                  "GET_STATUS response (protocol 1.0, 28 bytes): REMOTE, DONE, flags triggered|done|dtr, capture 42"))
    info11 = P.InfoResp(fpga_version=0x1532, fpga_variant=2, ring_words=8192, caps=0x1C03, gen_clock_hz=50_000_000,
                        max_total_samples=16382, fw_version=b"0.1.1", fw_build=0x5A8432BE, serial=b"1013D-0001",
                        proto_minor=1)
    v.append(_vec("host_resp_get_info_al3_proto_1_1", _f(P.Cmd.GET_INFO, 2, info11.pack()[:76], flags=R).encode(),
                  "GET_INFO response of firmware 0.1.1: proto 1.1, caps 0x1C03 (ENTER_FEL added)"))
    st11 = P.StatusResp(1, 3, 0x0B, 0, 43, 6609, 6209, 3, 123456, 15, 18, 0, 0, 7, 31)
    v.append(_vec("host_resp_get_status_proto_1_1", _f(P.Cmd.GET_STATUS, 6, st11.pack()[:32], flags=R).encode(),
                  "GET_STATUS response, protocol 1.1 (32 bytes): pass_ms 7, pass_max_ms 31"))
    v.append(_vec("host_ascii_reset", b"#RESET\n", "#RESET recovery line (firmware 0.1.1)"))
    v.append(_vec("host_resp_e_bad_crc", _f(P.Cmd.PING, 23, P.error_payload(0, "payload crc"), P.Status.E_BAD_CRC,
                                            R).encode(), "E_BAD_CRC answer with detail 0 and text"))
    v.append(_vec("host_resp_e_version", _f(P.Cmd.GET_INFO, 24, b"", P.Status.E_VERSION, R).encode(),
                  "E_VERSION answer without payload"))
    hdr = P.ReadRawHeader(42, 6209, 8192, 4, 0x0F, 0, 3, 0).pack()
    v.append(_vec("host_resp_read_raw_4x4", _f(P.Cmd.READ_RAW, 14, hdr + bytes(range(100, 116)), flags=R).encode(),
                  "READ_RAW response: 4 words x 4 cores, layout 0 (blocks CH1A, CH1B, CH2A, CH2B)"))
    v.append(_vec("host_req_read_raw_trigger_minus_400", _f(P.Cmd.READ_RAW, 15,
                  P.ReadRawReq(0x03, 2, 1, 0, -400, 1000).pack()).encode(),
                  "READ_RAW CH1 both cores, interleaved, 400 words before trigger_addr (i32 -400), 1000 words"))
    v.append(_vec("host_req_set_remote_release_keep", _f(P.Cmd.SET_REMOTE, 7, P.SetRemoteReq(0, 1, 0).pack()).encode(),
                  "release with KEEP_SETTINGS"))
    v.append(_vec("host_req_set_trigger_all_but_holdoff", _f(P.Cmd.SET_TRIGGER, 11,
                  P.SetTriggerReq(0x00BF, 1, 1, 160, 1, 800, 16000, 0, 0).pack()).encode(),
                  "mask 0xBF: CH2 falling level 160 normal, pretrigger 800, total 16000, auto_timeout 0"))
    v.append(_vec("host_req_wait_10000", _f(P.Cmd.WAIT, 13, struct.pack("<I", 10000)).encode(),
                  "WAIT with the maximum timeout 10000 ms"))
    three = _f(P.Cmd.PING, 40, b"a").encode() + b"\xa5\x13\x01\x00" + _f(P.Cmd.PING, 41).encode() + b"\xa5"
    v.append(_vec("host_frames_with_false_magic_and_tail", three,
                  "frame, a false 4-byte header start, frame, lone 0xA5 then silence (partial dropped)"))
    v.append(_vec("host_ascii_63_chars", b"#" + b"Y" * 63 + b"\n",
                  "longest accepted line: 63 characters after '#' (one more is ascii_overflow)"))
    v.append(_vec("host_req_read_screen_tail", _f(P.Cmd.READ_SCREEN, 42, P.ReadScreenReq(440, 40).pack()).encode(),
                  "READ_SCREEN rows 440..479 (the last of the 12 requests of a full screen)"))
    v.append(_vec("host_resp_read_screen_e_overflow", _f(P.Cmd.READ_SCREEN, 43,
                  P.error_payload(2, "at most 41 rows per request"), P.Status.E_OVERFLOW, R).encode(),
                  "READ_SCREEN E_OVERFLOW detail 2: more rows than fit one response (42 x 1600 + 8 > 66560)"))
    v += build_host_vectors_1_3()
    v += build_host_vectors_1_25()
    v += build_host_vectors_1_26()
    v += build_host_vectors_1_27()
    v += build_host_vectors_153e()
    v += build_host_vectors_153f()
    v += build_host_vectors_1_30()
    v += build_host_vectors_1_31()
    v += build_host_vectors_1_32()
    v += build_host_vectors_1_33()
    v += build_host_vectors_1_34()
    v += build_host_vectors_1_36()
    v += build_host_vectors_1_37()
    v += build_host_vectors_1_38()
    v += build_host_vectors_1_39()
    v += build_host_vectors_1_40()
    v += build_host_vectors_1_41()
    v += build_host_vectors_1_42()
    return v


def build_host_vectors_1_30() -> list[dict[str, Any]]:
    """Protocol 1.30 (fw-hostkeep, row 72): the host's requests for its kept single capture."""
    v = []
    v.append(_vec("host_req_read_raw_kept", _f(P.Cmd.READ_RAW, 70, P.ReadRawReq(0x0F, 1, 0, P.ReadRawReq.KEPT, 0,
                                                                                   1024).pack()).encode(),
                  "1.30 READ_RAW of the host's kept single: all four cores, addr_mode 1 (its capture start), layout 0, "
                  "flags 0x02 KEPT, 1024 words"))
    v.append(_vec("host_req_get_capture_info_kept", _f(P.Cmd.GET_CAPTURE_INFO, 71,
                                                       bytes([P.CAPINFO_REQ_KEPT, 0, 0, 0])).encode(),
                  "1.30 GET_CAPTURE_INFO of the host's kept single: request byte 0 = 1 (KEPT), 1..3 zero"))
    return v


def build_host_vectors_1_34() -> list[dict[str, Any]]:
    """Protocol 1.34 (row 77): GET/SET_DISPLAY and GET/SET_CARDS (caps UI_DISPLAY). The firmware's host tests read these
    (firmware/scope/host_tests/test_session.c test_display_vectors) and compare the boot bodies byte for byte."""
    R = P.FLAG_RESPONSE
    want = P.Display.unpack(bytes(P.Display.size()))
    want.mask, want.grid = int(P.DisplayMask.GRID), 0
    boot = P.Display(mask=P.DISPLAY_M_ALL, state=P.DISP_S_RUN | P.DISP_S_TRACE_OK | P.DISP_S_AVG_OK, ch_enabled=3)
    err = P.error_payload(P.DISP_ST_TRIG50, "50 % not available (STOP, Spectrum, EXT, roll Auto)")
    cards = P.Cards(mask=P.CARDS_M_ALL)
    return [_vec("host_req_get_display", _f(P.Cmd.GET_DISPLAY, 79).encode(),
                 "1.34 GET_DISPLAY 0x010A: no payload; grid, trace style, brightness, UI Average, 50 % trigger, "
                 "cursors, record position, REF / MATH"),
            _vec("host_req_set_display_grid", _f(P.Cmd.SET_DISPLAY, 80, want.pack()).encode(),
                 "1.34 SET_DISPLAY 0x010B: 64 bytes, mask 0x00000001 (GRID), effects 0, grid 0 (off); every other "
                 "field 0 and ignored"),
            _vec("host_resp_display_1_34", _f(P.Cmd.GET_DISPLAY, 79, boot.pack(), flags=R).encode(),
                 "1.34 the DISPLAY body after boot: mask 0x0007FFFF, effects 0, grid on, linear, grid 25 %, screen "
                 "20 %, UI Average off, Always 50 % off, position preset 50 %, cursors off and locked at t 183 / 547, "
                 "v 167 / 328, record position 0, no REF, MATH off with A CH1 B CH2, state RUN | TRACE_OK | AVG_OK, "
                 "both channels on, pretrigger 1500 of 3000, source CH1, mode auto"),
            _vec("host_resp_set_display_e_state_trig50", _f(P.Cmd.SET_DISPLAY, 81, err, status=P.Status.E_STATE,
                                                            flags=R).encode(),
                 "1.34 SET_DISPLAY refused: E_STATE detail 4, the 50 % level asked while stopped (also a Spectrum "
                 "view, source EXT, or roll with Auto)"),
            _vec("host_req_get_cards", _f(P.Cmd.GET_CARDS, 82).encode(),
                 "1.34 GET_CARDS 0x010C: no payload; the Spectrum / Frequency response cards, the Scope's sources"),
            _vec("host_resp_cards_1_34", _f(P.Cmd.GET_CARDS, 82, cards.pack(), flags=R).encode(),
                 "1.34 the CARDS body after boot: mask 0x1F, lengths 4 / 5 / 10, spectrum CH1 Peak Level THD, CH2 Peak "
                 "Level, view RBW Time Capture, Frequency response -3dB Peak Q Level, sources CH1 / CH2, not "
                 "expanded")]


def build_host_vectors_1_33() -> list[dict[str, Any]]:
    """Protocol 1.33 (row 76): GET_VIEW / SET_VIEW (caps UI_CONTROL), the 64-byte VIEW body."""
    R = P.FLAG_RESPONSE
    want = P.View(mask=int(P.ViewMask.MODE), display_mode=1, persistence=0, spec_window=0, spec_log2n=0,
                  spec_log2n_used=0, spec_average=0, spec_scale=0, spec_span=0, spec_centre_mhz=0)
    boot = P.View(mask=P.VIEW_M_ALL, timeperdiv=24, phosphor_state=P.VIEW_PHOS_AVAILABLE,
                  spec_state=P.VIEW_SPEC_AVAILABLE | P.VIEW_SPEC_RATE_FREE, spec_stop_mhz=25_000_000_000, ch_enabled=3)
    err = P.error_payload(P.VIEW_ST_BODE, "Frequency response open: set display_mode first")
    return [_vec("host_req_get_view", _f(P.Cmd.GET_VIEW, 76).encode(),
                 "1.33 GET_VIEW 0x0108: no payload; the view as the touch UI sets it"),
            _vec("host_req_set_view_mode_spectrum", _f(P.Cmd.SET_VIEW, 77, want.pack()).encode(),
                 "1.33 SET_VIEW 0x0109: 64 bytes, mask 0x00000001 (MODE), effects 0, display_mode 1 (Spectrum); every "
                 "other field 0 and ignored"),
            _vec("host_resp_view_1_33", _f(P.Cmd.GET_VIEW, 76, boot.pack(), flags=R).encode(),
                 "1.33 the VIEW body after boot: mask 0x0001FFFF, effects 0, Scope, roll off at time/div index 24, "
                 "phosphor off (available), persistence 1 s, mono, Spectrum variant, CH1, Hann, 2048 (used 2048), "
                 "averaging 4, 10 dB/div, 0 dBV, span 23 (the whole axis) centred at 12.5 MHz (0 .. 25 MHz), "
                 "spec_state available | rate free, both channels on"),
            _vec("host_resp_set_view_e_state_bode", _f(P.Cmd.SET_VIEW, 78, err, status=P.Status.E_STATE,
                                                       flags=R).encode(),
                 "1.33 SET_VIEW refused: E_STATE detail 1, the Frequency response view is open and the request has "
                 "no MODE")]


def build_host_vectors_1_36() -> list[dict[str, Any]]:
    """Protocol 1.36 (row 78; 1.35 is reserved for canfd-p4): REBOOT 0x0F03 (caps REBOOT)."""
    R = P.FLAG_RESPONSE
    err = P.error_payload(P.REBOOT_D_MAGIC, "magic")
    return [_vec("host_req_reboot_save", _f(P.Cmd.REBOOT, 83, P.RebootReq(delay_ms=250).pack()).encode(),
                 "1.36 REBOOT 0x0F03: magic 0x544F4F42 ('BOOT'), flags 1 (SAVE), reserved 0, delay_ms 250"),
            _vec("host_resp_reboot_menu", _f(P.Cmd.REBOOT, 83, P.RebootResp(4, 3, 250).pack(), flags=R).encode(),
                 "1.36 REBOOT answered before the reset: boot-mode byte 4 (the boot menu, the open firmware "
                 "preselected), flags 3 (settings will be saved, sector 710 read), delay 250, reserved 0"),
            _vec("host_resp_reboot_e_bad_arg_magic", _f(P.Cmd.REBOOT, 84, err, status=P.Status.E_BAD_ARG,
                                                        flags=R).encode(),
                 "1.36 REBOOT refused: E_BAD_ARG detail 0, the magic is not 'BOOT' (ENTER_FEL's is refused too)")]


def build_host_vectors_1_37() -> list[dict[str, Any]]:
    """Protocol 1.37 (row 80): SAVE_PICTURE 0x0505 (cap SD_SECTORS), MENU > Save picture from the host."""
    R = P.FLAG_RESPONSE
    ok = P.SavePictureResp(P.PICTURE_FILE_BYTES, 0, 14, b"pictures/7.bmp").pack()
    full = P.error_payload(P.PIC_E_FULL, P.PIC_TEXTS[P.PIC_E_FULL])
    return [_vec("host_req_save_picture", _f(P.Cmd.SAVE_PICTURE, 85).encode(),
                 "1.37 SAVE_PICTURE 0x0505: no payload; the screen as pictures/N.bmp on the card's FAT partition"),
            _vec("host_resp_save_picture", _f(P.Cmd.SAVE_PICTURE, 85, ok, flags=R).encode(),
                 "1.37 SAVE_PICTURE answer, 56 bytes: u32 768070 (the BMP), u16 notice 0, u16 name length 14, "
                 "char[48] 'pictures/7.bmp' NUL-padded"),
            _vec("host_resp_save_picture_e_io_full", _f(P.Cmd.SAVE_PICTURE, 86, full, status=P.Status.E_IO,
                                                        flags=R).encode(),
                 "1.37 SAVE_PICTURE refused: E_IO detail 10, the scope's picture list holds 1000 pictures")]


def build_host_vectors_1_38() -> list[dict[str, Any]]:
    """Protocol 1.38 (row 81): EYE_GET_QUALITY 0x0605 / EYE_SET_QUALITY 0x0606 (cap CANFD_EYE), the CAN FD eye's signal quality."""
    from . import canfd_eye as EYE
    R = P.FLAG_RESPONSE
    q = EYE.EyeQuality(grade=EYE.Q_GOOD, decider=EYE.QM_MARGIN, valid=0x1F, mgrade=[1, 1, 1, 1], margin_pct=35,
                       width_pm=857, height_mv=2030, height_pm=890, tie_pp_ps=16400, tie_pp_pm=131, scale_pm=1350,
                       dom_mv=2350, rec_mv=60, wfm_tested=292, good=[20, 800, 700, 200], warn=[0, 600, 500, 350], filter=0)
    bad = P.error_payload(4, "criterion: good beyond warn, inside the metric's range")
    return [_vec("host_req_eye_get_quality", _f(P.Cmd.EYE_GET_QUALITY, 87).encode(),
                 "1.38 EYE_GET_QUALITY 0x0605: no payload"),
            _vec("host_resp_eye_get_quality", _f(P.Cmd.EYE_GET_QUALITY, 87, q.pack()[:EYE.QUALITY_LEN_OLD], flags=R).encode(),
                 "1.38 EYE_GET_QUALITY answer, 128 bytes (eye_quality_pack; 160 from 1.41): grade 1 GOOD, decider 0 (mask margin), valid 0x1F, "
                 "margin +35 %, width 857, height 2030 mV / 890, TIE 16400 ps / 131, 292 waveforms, the criteria in force"),
            _vec("host_req_eye_set_quality", _f(P.Cmd.EYE_SET_QUALITY, 88,
                                                EYE.pack_quality_set(EYE.QS_OVERLAY | EYE.QS_CRITERION, 1, EYE.QM_WIDTH,
                                                                     900, 700)).encode(),
                 "1.38 EYE_SET_QUALITY 0x0606, 16 bytes: mask 3 (overlay + criterion), overlay 1, metric 1 (eye width), "
                 "good 900, warn 700 (per mille of the UI), 8 reserved"),
            _vec("host_resp_eye_set_quality_e_bad_arg", _f(P.Cmd.EYE_SET_QUALITY, 89, bad, status=P.Status.E_BAD_ARG,
                                                           flags=R).encode(),
                 "1.38 EYE_SET_QUALITY refused: E_BAD_ARG detail 4, good is not beyond warn (nothing applied)")]


def build_host_vectors_1_39() -> list[dict[str, Any]]:
    """Protocol 1.39 (fw 0.4.14): the ACK edge filter and the quality's validity gate in the EYE_GET_QUALITY body (bytes 116..127) and
    EYE_SET_QUALITY's filter bit."""
    from . import canfd_eye as EYE
    R = P.FLAG_RESPONSE
    q = EYE.EyeQuality(gate=EYE.QG_FEW, valid=0x0B, margin_pct=20, width_pm=845, tie_pp_ps=24000, tie_pp_pm=48, scale_pm=1200,
                       wfm_tested=4, good=[20, 800, 700, 200], warn=[0, 600, 500, 350], filter=1, ack_edges=12, ack_hits=3)
    g = EYE.EyeQuality(grade=EYE.Q_GOOD, decider=EYE.QM_MARGIN, valid=0x1F, mgrade=[1, 1, 1, 1], margin_pct=35, width_pm=857,
                       height_mv=2030, height_pm=890, tie_pp_ps=16400, tie_pp_pm=131, scale_pm=1350, dom_mv=2350, rec_mv=60,
                       wfm_tested=292, good=[20, 800, 700, 200], warn=[0, 600, 500, 350], filter=1, ack_edges=2, ack_hits=0)
    bad = P.error_payload(3, "filter 0 or 1")
    return [_vec("host_resp_eye_get_quality_gate_collecting", _f(P.Cmd.EYE_GET_QUALITY, 90, q.pack()[:EYE.QUALITY_LEN_OLD], flags=R).encode(),
                 "1.39 EYE_GET_QUALITY answer: bytes 116..127 gate 1 (COLLECTING: 4 of 10 waveforms, grade and deciding metric "
                 "NONE / 0xFF), filter 1, ack_edges 12, ack_hits 3"),
            _vec("host_resp_eye_get_quality_filter_on", _f(P.Cmd.EYE_GET_QUALITY, 91, g.pack()[:EYE.QUALITY_LEN_OLD], flags=R).encode(),
                 "1.39 EYE_GET_QUALITY answer: gate 0, grade 1 GOOD, filter 1, ack_edges 2, ack_hits 0 (left out, never graded)"),
            _vec("host_req_eye_set_quality_filter_off", _f(P.Cmd.EYE_SET_QUALITY, 92,
                                                           EYE.pack_quality_set(EYE.QS_FILTER, 0, 0, 0, 0, 0)).encode(),
                 "1.39 EYE_SET_QUALITY 0x0606, 16 bytes: mask 8 (ACK edge filter), byte 3 = 0 (off): clears the map and counters"),
            _vec("host_resp_eye_set_quality_e_bad_arg_filter", _f(P.Cmd.EYE_SET_QUALITY, 93, bad, status=P.Status.E_BAD_ARG,
                                                                   flags=R).encode(),
                 "1.39 EYE_SET_QUALITY refused: E_BAD_ARG detail 3, filter must be 0 or 1 (nothing applied)")]


def build_host_vectors_1_40() -> list[dict[str, Any]]:
    """Protocol 1.40 (fw 0.4.16): the eye's mask mode (CFG flags bit 5), the reference margins and the distance-valid byte in the
    EYE_GET_QUALITY body."""
    from . import canfd_eye as EYE
    R = P.FLAG_RESPONSE
    req = EYE.EyeConfig.defaults()
    req.mask, req.flags = EYE.M_PERSIST, EYE.FLAG_MASK_REL
    iso = EYE.EyeConfig.defaults()
    rel = EYE.EyeConfig.defaults()
    rel.flags = EYE.FLAG_MASK_REL
    rel.mask_defaults(True)
    q = EYE.EyeQuality(grade=EYE.Q_GOOD, decider=EYE.QM_MARGIN, valid=0xFF, mgrade=[1, 1, 1, 1], margin_pct=35, width_pm=857,
                       height_mv=2030, height_pm=890, tie_pp_ps=16400, tie_pp_pm=131, scale_pm=1350, dom_mv=2350, rec_mv=60,
                       wfm_tested=292, good=[20, 800, 700, 200], warn=[0, 600, 500, 350], filter=1, ack_edges=2, ack_hits=0,
                       ref=0, hmargin_pm=112, vmargin_mv=468, rate01_pct=41)
    q.refl[0] = EYE.EyeRefl(ok=1, rt_ok=1, step=1, rt_label=1, n=640, rt_ps=40000, rt_ui_pm=80, step_pm=150, width_ps=100000,
                            dist_dm=100, dist_ok=1)
    q.refl[1] = EYE.EyeRefl(ok=1, rt_ok=1, step=0, rt_label=1, n=630, rt_ps=42000, rt_ui_pm=84, dist_ok=1)
    r = dataclasses.replace(q, ref=1, margin_pct=-4, mgrade=[3, 1, 1, 1], grade=3, hmargin_pm=-18, vmargin_mv=-27, rate01_pct=-3,
                            refl=[EYE.EyeRefl(ok=1, rt_ok=1, rt_label=1, n=900, rt_ps=20000, rt_ui_pm=100, dist_ok=0),
                                  EYE.EyeRefl(ok=1, rt_ok=1, rt_label=1, n=890, rt_ps=21000, rt_ui_pm=105, dist_ok=0)])
    return [_vec("host_req_eye_set_cfg_mask_mode_rel", _f(P.Cmd.EYE_SET_CFG, 94, req.pack()).encode(),
                 "1.40 EYE_SET_CFG 0x0601: mask (PERSIST), flags 0x20 (bit 5 = Auto-Track reference mask; 0 = ISO Fixed): the "
                 "engine puts the mask centre / half height at the mode's values and clears the map and the counters"),
            _vec("host_resp_eye_get_cfg_iso_fixed", _f(P.Cmd.EYE_GET_CFG, 95, iso.pack(), flags=R).encode(),
                 "1.40 EYE_GET_CFG answer at boot: flags 0 (ISO Fixed), mask centre 700 mV, half height 200 mV (0.5 .. 0.9 V)"),
            _vec("host_resp_eye_get_cfg_auto_track", _f(P.Cmd.EYE_GET_CFG, 96, rel.pack(), flags=R).encode(),
                 "1.40 EYE_GET_CFG answer in Auto-Track: flags 0x20, mask centre 700 mV, half height 300 mV (until Auto setup moves it)"),
            _vec("host_resp_eye_get_quality_iso_ref_margins", _f(P.Cmd.EYE_GET_QUALITY, 97, q.pack()[:EYE.QUALITY_LEN_OLD], flags=R).encode(),
                 "1.40 EYE_GET_QUALITY answer, ISO Fixed: byte 12 ref 0, byte 13 rate01 +41, bytes 14..15 vertical margin 468 mV, bytes "
                 "118..119 horizontal margin 112 per mille UI, valid 0xFF, refl byte 22 dist_ok 1 (Rec>Dom 10 m)"),
            _vec("host_resp_eye_get_quality_ref_na", _f(P.Cmd.EYE_GET_QUALITY, 98, r.pack()[:EYE.QUALITY_LEN_OLD], flags=R).encode(),
                 "1.40 EYE_GET_QUALITY answer, Auto-Track at 5 Mb/s: byte 12 ref 1 (REF: the grade is a reference), margin -4 %, "
                 "horizontal -18 per mille, vertical -27 mV, refl byte 22 dist_ok 0 (distance n/a, 2M only)")]


def build_host_vectors_1_41() -> list[dict[str, Any]]:
    """Protocol 1.41 (fw 0.4.17): the EYE_GET_QUALITY body grows from 128 to 160 bytes: bytes 128..159 are the ISO 11898-2 recessive bit width
    tBit(Bus), information only."""
    from . import canfd_eye as EYE
    R = P.FLAG_RESPONSE
    base = dict(grade=EYE.Q_GOOD, decider=EYE.QM_MARGIN, valid=0xFF, mgrade=[1, 1, 1, 1], margin_pct=35, width_pm=857, height_mv=2030,
                height_pm=890, tie_pp_ps=16400, tie_pp_pm=131, scale_pm=1350, dom_mv=2350, rec_mv=60, wfm_tested=292,
                good=[20, 800, 700, 200], warn=[0, 600, 500, 350], filter=1, ack_edges=2, ack_hits=0, hmargin_pm=112,
                vmargin_mv=468, rate01_pct=41)
    ok = EYE.EyeQuality(**base, rw_state=EYE.RW_ST_OK, rw_table=EYE.RW_T_13, rw_cmp=EYE.RW_C_MEAN | EYE.RW_C_RANGE, rw_n=986,
                        rw_min_ps=487277, rw_mean_ps=488649, rw_max_ps=490471, rw_ui_ps=500000, rw_lo_ns=435, rw_hi_ns=530)
    nolim = EYE.EyeQuality(**base, rw_state=EYE.RW_ST_OK, rw_n=4084, rw_min_ps=109055, rw_mean_ps=111204, rw_max_ps=113347,
                           rw_ui_ps=125000)
    few = EYE.EyeQuality(**base, rw_state=EYE.RW_ST_COLLECT, rw_reason=EYE.RW_R_FEW, rw_table=EYE.RW_T_13, rw_n=7, rw_min_ps=487277,
                         rw_mean_ps=488649, rw_max_ps=490471, rw_ui_ps=500000, rw_lo_ns=435, rw_hi_ns=530)
    na = EYE.EyeQuality(**base, rw_state=EYE.RW_ST_NA, rw_reason=EYE.RW_R_SINGLE, rw_ui_ps=500000)
    return [_vec("host_resp_eye_get_quality_recwidth_iso_2m", _f(P.Cmd.EYE_GET_QUALITY, 99, ok.pack()[:EYE.QUALITY_LEN_141], flags=R).encode(),
                 "1.41 EYE_GET_QUALITY answer, 160 bytes: bytes 128..159 recessive bit width ok, Table 13 (435 .. 530 ns), mean and "
                 "min .. max inside, 986 pulses, min 487277 / mean 488649 / max 490471 ps, UI 500000 ps (information only)"),
            _vec("host_resp_eye_get_quality_recwidth_no_limit_8m", _f(P.Cmd.EYE_GET_QUALITY, 100, nolim.pack()[:EYE.QUALITY_LEN_141], flags=R).encode(),
                 "1.41 EYE_GET_QUALITY answer: recessive bit width ok at 8 Mbit/s, no ISO table (byte 130 = 0, range 0), 4084 pulses, "
                 "mean 111204 ps, UI 125000 ps"),
            _vec("host_resp_eye_get_quality_recwidth_collecting_2m", _f(P.Cmd.EYE_GET_QUALITY, 101, few.pack()[:EYE.QUALITY_LEN_141], flags=R).encode(),
                 "1.41 EYE_GET_QUALITY answer: recessive bit width collecting (reason 1: 7 of 20 pulses), Table 13 (435 .. 530 ns)"),
            _vec("host_resp_eye_get_quality_recwidth_na_single_ended", _f(P.Cmd.EYE_GET_QUALITY, 102, na.pack()[:EYE.QUALITY_LEN_141], flags=R).encode(),
                 "1.41 EYE_GET_QUALITY answer: recessive bit width n/a (state 2, reason 2: single-ended probe)")]


def build_host_vectors_1_42() -> list[dict[str, Any]]:
    """Protocol 1.42 (fw 0.4.19): the EYE_GET_QUALITY body grows from 160 to 664 bytes (line levels and common mode, install-check hints, event log,
    single recessive bits that did not reach recessive); gate 7 = no signal; EYE_SET_QUALITY overlay 2 = page 2; EYE_READ_MAP what 2 = the worst capture."""
    from . import canfd_eye as EYE
    R = P.FLAG_RESPONSE
    # margin 36, not 35: a payload byte 0x23 ('#') in a response would start a line in the device's request parser (a response is dropped, its payload
    # is hunted), and 664 bytes after it overflow the 63-character line
    base = dict(grade=EYE.Q_GOOD, decider=EYE.QM_MARGIN, valid=0xFF, mgrade=[1, 1, 1, 1], margin_pct=36, width_pm=857, height_mv=2030,
                height_pm=890, tie_pp_ps=16400, tie_pp_pm=131, scale_pm=1350, dom_mv=2350, rec_mv=60, wfm_tested=292,
                good=[20, 800, 700, 200], warn=[0, 600, 500, 350], filter=1, ack_edges=2, ack_hits=0, hmargin_pm=112,
                vmargin_mv=468, rate01_pct=41, rw_state=EYE.RW_ST_OK, rw_table=EYE.RW_T_13, rw_cmp=3, rw_n=985, rw_min_ps=487277,
                rw_mean_ps=488649, rw_max_ps=490471, rw_ui_ps=500000, rw_lo_ns=435, rw_hi_ns=530)
    # healthy 152 cm bus: recessive H 2.78 / L 2.70 V, dominant H 3.96 / L 1.61 V, common mode spread 80 / 100 mV; no events
    healthy_ln = dict(ln_state=EYE.LN_ST_OK, ln_reason=EYE.LN_R_NONE, ln_valid=3, ln_n=[41872, 17306], ln_swap=0,
                      ln=[[2785, 2760, 2830, 2740, 2830, 2705, 2680, 2750, 2660, 2750, 2745, 2720, 2790, 2700, 2780],
                          [3962, 3920, 4010, 3930, 3990, 1612, 1580, 1650, 1590, 1640, 2787, 2760, 2830, 2740, 2830]])
    ok = EYE.EyeQuality(**base, **healthy_ln, rw_nr=0, ev_now_ms=61800)
    # one termination removed: dominant H 4.28 / L 1.29 V (2.99 V differential), noisy recessive common mode; 3 events, a worst capture kept
    one = EYE.EyeQuality(**base, rw_nr=0, ev_total=3, ev_first_ms=12300, ev_last_ms=95100, ev_now_ms=96000, wr_valid=1, wr_samples=16382,
                         wr_hits=4, wr_capture=118, wr_ps=5000, wr_t_ms=95100, hints=[EYE.HINT_TERM_HI, EYE.HINT_CM, EYE.HINT_EVENTS],
                         events=[EYE.EyeEvent(95100, 118, 4, -3, 2985, 40, 2770, EYE.EV_HITS, 15),
                                 EYE.EyeEvent(40200, 61, 1, 12, 2990, 50, 2765, EYE.EV_HITS | EYE.EV_LEVEL, 15),
                                 EYE.EyeEvent(12300, 24, 2, 4, 2980, 45, 2775, EYE.EV_LEVEL, 15)],
                         **{**{k: v for k, v in healthy_ln.items() if k != "ln"},
                            "ln": [[2790, 2740, 2860, 2650, 2950, 2700, 2650, 2760, 2600, 2760, 2745, 2700, 2810, 2650, 2950],
                                   [4284, 4230, 4340, 4250, 4320, 1294, 1250, 1340, 1260, 1330, 2789, 2750, 2830, 2740, 2840]]})
    nosig = EYE.EyeQuality(**{**base, "grade": EYE.Q_NONE, "decider": 0xFF, "mgrade": [0, 0, 0, 0], "gate": EYE.QG_NOSIG}, ln_state=EYE.LN_ST_COLLECT,
                           ln_reason=EYE.LN_R_FEW, ln_valid=0, ln_n=[0, 0], hints=[EYE.HINT_NOSIG], ev_total=1, ev_first_ms=51000, ev_last_ms=51000,
                           ev_now_ms=52000, events=[EYE.EyeEvent(51000, 1000, 0, 0, 0, 0, 0, EYE.EV_NOSIG, 0)])
    sq = EYE.pack_quality_set(EYE.QS_OVERLAY, 2, 0, 0, 0, 0)
    worst = EYE.struct.pack("<HHHHII", 16382, 0, 4, 6, 5000, 118) + bytes([10, 11, 12, 13, 14, 15, 200, 201, 202, 203, 204, 205])
    return [_vec("host_resp_eye_get_quality_install_check_healthy", _f(P.Cmd.EYE_GET_QUALITY, 103, ok.pack(), flags=R).encode(),
                 "1.42 EYE_GET_QUALITY answer, 664 bytes: bytes 160..235 the line levels (recessive H 2785 / L 2705 / CM 2745 mV, dominant H 3962 / "
                 "L 1612 / CM 2787 mV, mean min max p5 p95 each), 236 no hints, 244 no events (information only)"),
            _vec("host_resp_eye_get_quality_install_check_one_termination", _f(P.Cmd.EYE_GET_QUALITY, 104, one.pack(), flags=R).encode(),
                 "1.42 EYE_GET_QUALITY answer: dominant H 4284 / L 1294 mV (2990 mV differential), hints termination_high + common_mode + events, "
                 "3 events (the newest first at byte 280, 24 bytes each), a worst capture kept (4 hits, capture 118, 16382 samples)"),
            _vec("host_resp_eye_get_quality_no_signal", _f(P.Cmd.EYE_GET_QUALITY, 105, nosig.pack(), flags=R).encode(),
                 "1.42 EYE_GET_QUALITY answer: validity gate 7 (no signal: N/A, no grade), hint no_signal, one no_signal event"),
            _vec("host_req_eye_set_quality_overlay_page2", _f(P.Cmd.EYE_SET_QUALITY, 106, sq).encode(),
                 "1.42 EYE_SET_QUALITY: overlay 2 = page 2 (Install check); 0 off, 1 page 1; 3 is E_BAD_ARG detail 1"),
            _vec("host_req_eye_read_map_worst", _f(P.Cmd.EYE_READ_MAP, 107, EYE.MAP_REQ.pack(2, 0, 4, 6, 0)).encode(),
                 "1.42 EYE_READ_MAP what 2: the worst capture's raw record, 6 samples from sample 4"),
            _vec("host_resp_eye_read_map_worst", _f(P.Cmd.EYE_READ_MAP, 107, worst, flags=R).encode(),
                 "1.42 EYE_READ_MAP what 2 answer: header {samples 16382, 0, first 4, count 6, sample period 5000 ps, capture 118}, 6 CH1 codes, 6 CH2 codes")]


def build_host_vectors_1_32() -> list[dict[str, Any]]:
    """Protocol 1.32 (fw 0.4.1, row 75): GET_MEASURES / SET_MEASURES, the Scope's measurement cards."""
    R = P.FLAG_RESPONSE
    want = P.Measures(mask=P.MEAS_M_CH1 | P.MEAS_M_FLAGS, flags=P.MEAS_F_EXPANDED,
                      ch1=P.Measures.ranks(["Freq", "+Duty", "Vpp", "Vrms"]))
    have = P.Measures(flags=P.MEAS_F_EXPANDED, ch1=want.ch1, ch2=P.Measures.ranks(["Freq", "Vpp", "Vavg"]))
    return [_vec("host_req_get_measures", _f(P.Cmd.GET_MEASURES, 73).encode(),
                 "1.32 GET_MEASURES 0x0106: no payload; the Scope view's measurement cards"),
            _vec("host_req_set_measures", _f(P.Cmd.SET_MEASURES, 74, want.pack()).encode(),
                 "1.32 SET_MEASURES 0x0107: mask 0x05 (the CH1 list and the flags), expanded, CH1 = Freq, +Duty, Vpp, "
                 "Vrms in that order (ranks by item: Vrms 4, Vpp 3, Freq 1, +Duty 2)"),
            _vec("host_resp_measures", _f(P.Cmd.SET_MEASURES, 74, have.pack(), flags=R).encode(),
                 "1.32 the 28-byte body both commands answer: flags 0x04 (expanded), 12 items, mask 0, the CH1 ranks "
                 "as set and CH2 at its defaults (Freq, Vpp, Vavg)")]


def build_host_vectors_1_31() -> list[dict[str, Any]]:
    """Protocol 1.31 (fw 0.3.5, row 74): AUTO_SET."""
    return [_vec("host_req_auto_set", _f(P.Cmd.AUTO_SET, 72).encode(),
                 "1.31 AUTO_SET 0x021B: no payload; AUTO SET as the Scope view's button, answered with the status body")]


def build_host_vectors_153f() -> list[dict[str, Any]]:
    """FPGA 0x153F (fw-153f, protocol 1.28 unchanged): 0x153E with both cores of a chip captured at one instant (0x63
    one stage per chip). GET_INFO on the built-for word, GET_INFO of a scope still on 0x153E (the mismatch) and the
    refusal text every non-basic command gets there."""
    R = P.FLAG_RESPONSE
    C = P.Caps
    caps = int(C.PROG_TRIGGER_POS | C.GENERATOR | C.HOLDOFF | C.EXT_TRIGGER | C.SCREENSHOT | C.ENTER_FEL |
               C.READ_LAG_UNVERIFIED | C.SHARED_MODE | C.SD_SECTORS | C.DECIM | C.FIR | C.SEQ | C.ENC_CHECK |
               C.CAPTURE_STAGES | C.TRIG_TYPES | C.PEAK_DETECT | C.COUNTER | C.LOGGER)  # 0xFFEC4F, as 1.27
    v = []
    info = P.InfoResp(fpga_version=0x153F, fpga_variant=2, ring_words=8192, caps=caps, gen_clock_hz=200_000_000,
                      max_total_samples=16382, fw_version=b"0.3.0", fw_build=0x0C8C0128, serial=b"1013D-0001",
                      proto_minor=28, fw_fpga_version=0x153F)
    v.append(_vec("host_resp_get_info_153f", _f(P.Cmd.GET_INFO, 13, info.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.28 (80 bytes): FPGA 0x153F = the built-for word at 76, flags 78 = 0; "
                  "caps 0xFFEC4F as on 0x153D / 0x153E"))
    bad = P.InfoResp(**{**info.__dict__, "fpga_version": 0x153E, "fpga_flags": P.FPGA_F_MISMATCH})
    v.append(_vec("host_resp_get_info_153f_on_153e", _f(P.Cmd.GET_INFO, 14, bad.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.28: the FPGA still reports 0x153E (the bitstream before), the "
                  "firmware is built for 0x153F (76), flags 78 bit 0 FPGA_MISMATCH"))
    v.append(_vec("host_resp_e_unsupported_fpga_mismatch_153f", _f(P.Cmd.ARM, 15, P.error_payload(
        P.UNSUP_FPGA_MISMATCH, "FPGA bitstream mismatch: this firmware needs 0x153F"), P.Status.E_UNSUPPORTED,
        R).encode(), "E_UNSUPPORTED detail 1 with the 0x153F mismatch text (the scope runs another word, e.g. 0x153E)"))
    return v


def build_host_vectors_153e() -> list[dict[str, Any]]:
    """FPGA 0x153E (fw-153e, protocol 1.28 unchanged): 0x153D's registers with the ADC encodes from PLL outputs
    through the pin registers. GET_INFO on the built-for word, GET_INFO of a scope still on 0x153D (the mismatch) and
    the refusal text every non-basic command gets there."""
    R = P.FLAG_RESPONSE
    C = P.Caps
    caps = int(C.PROG_TRIGGER_POS | C.GENERATOR | C.HOLDOFF | C.EXT_TRIGGER | C.SCREENSHOT | C.ENTER_FEL |
               C.READ_LAG_UNVERIFIED | C.SHARED_MODE | C.SD_SECTORS | C.DECIM | C.FIR | C.SEQ | C.ENC_CHECK |
               C.CAPTURE_STAGES | C.TRIG_TYPES | C.PEAK_DETECT | C.COUNTER | C.LOGGER)  # 0xFFEC4F, as 1.27
    v = []
    info = P.InfoResp(fpga_version=0x153E, fpga_variant=2, ring_words=8192, caps=caps, gen_clock_hz=200_000_000,
                      max_total_samples=16382, fw_version=b"0.3.0", fw_build=0x0C8C0128, serial=b"1013D-0001",
                      proto_minor=28, fw_fpga_version=0x153E)
    v.append(_vec("host_resp_get_info_153e", _f(P.Cmd.GET_INFO, 10, info.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.28 (80 bytes): FPGA 0x153E = the built-for word at 76, flags 78 = 0; "
                  "caps 0xFFEC4F as on 0x153D"))
    bad = P.InfoResp(**{**info.__dict__, "fpga_version": 0x153D, "fpga_flags": P.FPGA_F_MISMATCH})
    v.append(_vec("host_resp_get_info_153e_on_153d", _f(P.Cmd.GET_INFO, 11, bad.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.28: the FPGA still reports 0x153D (fw 0.2.105's bitstream), the "
                  "firmware is built for 0x153E (76), flags 78 bit 0 FPGA_MISMATCH"))
    v.append(_vec("host_resp_e_unsupported_fpga_mismatch_153e", _f(P.Cmd.ARM, 12, P.error_payload(
        P.UNSUP_FPGA_MISMATCH, "FPGA bitstream mismatch: this firmware needs 0x153E"), P.Status.E_UNSUPPORTED,
        R).encode(), "E_UNSUPPORTED detail 1 with the 0x153E mismatch text (the scope runs another word, e.g. 0x153D)"))
    return v


def build_host_vectors_1_27() -> list[dict[str, Any]]:
    """Protocol 1.27 (FPGA 0x153D, docs/plans/fpga-0x153c.md sections 6-7, item D6) frames as the host builds and
    parses them, byte-exact with fw-d4's logger and fw-d5's generator vectors (the pattern features cut by fw-nopat):
    GET_INFO with caps 23 and gen_clock 200 MHz, LOG_START / LOG_READ / the chunk with a gap / LOG, SET_GEN P16 / H16
    and GEN 40 bytes, GET_STATUS LOGGING, a READ_BODE row on P."""
    R = P.FLAG_RESPONSE
    C = P.Caps
    caps = int(C.PROG_TRIGGER_POS | C.GENERATOR | C.HOLDOFF | C.EXT_TRIGGER | C.SCREENSHOT | C.ENTER_FEL |
               C.READ_LAG_UNVERIFIED | C.SHARED_MODE | C.SD_SECTORS | C.DECIM | C.FIR | C.SEQ | C.ENC_CHECK |
               C.CAPTURE_STAGES | C.TRIG_TYPES | C.PEAK_DETECT | C.COUNTER | C.LOGGER)  # 0xFFEC4F
    v = []
    info = P.InfoResp(fpga_version=0x153D, fpga_variant=2, ring_words=8192, caps=caps, gen_clock_hz=200_000_000,
                      max_total_samples=16382, fw_version=b"0.2.105", fw_build=0x0C8C0127, serial=b"1013D-0001",
                      proto_minor=27, fw_fpga_version=0x153D)
    v.append(_vec("host_resp_get_info_1_27", _f(P.Cmd.GET_INFO, 9, info.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.27 (80 bytes): FPGA 0x153D, gen_clock_hz 200 MHz (the square's "
                  "clock), caps add LOGGER (23) = 0xFFEC4F"))
    v.append(_vec("host_req_log_start_filtered8", _f(P.Cmd.LOG_START, 70, P.LogStartReq(
        1, P.LOG_FMT_HIGH8, 399, 60_000).pack()).encode(),
        "LOG_START 0x0214 (16 bytes): CH1, format 1 (the filtered word's high byte), divider 399 (N 400: 500 kS/s, the "
        "1 ch 8-bit tier), 60 s"))
    v.append(_vec("host_req_log_read_32k", _f(P.Cmd.LOG_READ, 71, P.LogReadReq(32768).pack()).encode(),
                  "LOG_READ 0x0215 (8 bytes): at most 32768 bytes (whole words)"))
    lr = P.LogResp(P.LOG_RUNNING, 1, P.LOG_FMT_HIGH8, 0, 399, 60_000, 400, 500_000, 495_616, 0, 8 << 20, 1000)
    v.append(_vec("host_resp_log_running", _f(P.Cmd.LOG_STOP, 72, lr.pack(), flags=R).encode(),
                  "LOG (48 bytes): running, CH1, format 1, divider 399, 60000 ms, 400 clocks per sample, 500000 bytes "
                  "produced, 495616 sent, 0 gaps, the 8 MiB ring, 1000 ms"))
    data = bytes(range(0x40, 0x48))
    ch = P.LogChunkHeader(12, 20_000, len(data), P.LOG_CHUNK_RUNNING | P.LOG_CHUNK_GAP | P.LOG_CHUNK_OVERFLOW,
                          P.LOG_FMT_WIDE16)
    v.append(_vec("host_resp_log_read_overflow", _f(P.Cmd.LOG_READ, 73, ch.pack() + data, flags=R).encode(),
                  "LOG_READ response: chunk 12, word 20000, 8 bytes (CH1 + CH2 format 2: two words of u16 CH1, u16 "
                  "CH2), flags 0x0B = running | gap | the gap includes words the full DDR ring dropped"))
    p16 = P.gen_p16(999_500)
    h16 = P.gen_h16(p16, 2500)
    v.append(_vec("host_req_set_gen_p16_h16_25", _f(P.Cmd.SET_GEN, 74, P.SetGenReq(
        P.SetGenReq.M_ENABLE | P.SetGenReq.M_FREQ | P.SetGenReq.M_DUTY, 1, 1, 1, p16, h16).pack()).encode(),
        "SET_GEN (20 bytes): enable, freq_mode 1 = P16 at 4..11 (999.5 Hz: 200100.05 clocks of 5 ns), duty_mode 1 = "
        "H16 at 12..19 (25 %)"))
    g = P.Gen(1, P.GEN_ST_RUNNING | P.GEN_ST_PENDING | P.GEN_ST_STEP, P.gen_freq_mhz(p16), P.gen_duty_bp(h16, p16),
              P.GEN_ST3_ACTIVE, p16, h16)
    v.append(_vec("host_resp_gen_running_pending", _f(P.Cmd.GET_GEN, 75, g.pack(), flags=R).encode(),
                  "GEN (40 bytes): enabled, 0x39 byte 0 = 0xA1 (running, pending, step 1), 2..11 0, 999500 mHz, "
                  "2500 bp, 22 0x39 byte 3 = 1 (mode active), 23 0, P16, H16"))
    st = P.StatusResp(control=2, acq_state=P.AcqState.LOGGING, flags=0x08, capture_id=50, uptime_ms=200000,
                      battery_level=18, pass_ms=1, pass_max_ms=3, settings_seq=21, capture_settings_seq=21,
                      run_state=0, capture_origin=0, features=0x0FFF)
    v.append(_vec("host_resp_get_status_logging", _f(P.Cmd.GET_STATUS, 79, st.pack(), flags=R).encode(),
                  "GET_STATUS (52 bytes) while logging: acq_state 5 LOGGING, the loop at 1 ms (pass_ms), features 0x0FFF "
                  "(bit 11 LOGGER; 12 / 13 reserved)"))
    row = P.BodeRow(200, 100_000_000, -301, -4500, -900, -1201, 2, 3, 0)
    hdr_b = P.BodeHeader(sweep_id=3, state=2, planned=1, measured=1, current=-1)
    v.append(_vec("host_resp_read_bode_period", _f(P.Cmd.READ_BODE, 80, hdr_b.pack() + row.pack(), flags=R).encode(),
                  "READ_BODE (1.27): the header and one row, u32 at 0 = P = 200 clocks of 5 ns (1 MHz exactly), f "
                  "100000000 cHz, -3.01 dB, -45.00 deg"))
    return v


def build_host_vectors_1_26() -> list[dict[str, Any]]:
    """Protocol 1.26 (FPGA 0x153C, docs/plans/fpga-0x153c.md; provisional numbering) frames: SET_TRIGGER2 for every
    type, GET_TRIGGER 52 bytes, GET_COUNTER read / configure and its 24-byte answer, SET_DECIM peak, GET_DECIM with
    the peak bits, READ_RAW layout 3 request and answer, GET_CAPTURE_INFO 96 bytes with byte 79 bit 1, GET_INFO with
    caps 20-22 and HOLDOFF for 0x153C, the mismatch refusal text of this generation."""
    R = P.FLAG_RESPONSE
    C = P.Caps
    caps = int(C.PROG_TRIGGER_POS | C.GENERATOR | C.HOLDOFF | C.EXT_TRIGGER | C.SCREENSHOT | C.ENTER_FEL |
               C.READ_LAG_UNVERIFIED | C.SHARED_MODE | C.SD_SECTORS | C.DECIM | C.FIR | C.SEQ | C.ENC_CHECK |
               C.CAPTURE_STAGES | C.TRIG_TYPES | C.PEAK_DETECT | C.COUNTER)  # 0x7FEC4F
    v = []
    info = P.InfoResp(fpga_version=0x153C, fpga_variant=2, ring_words=8192, caps=caps, gen_clock_hz=50_000_000,
                      max_total_samples=16382, fw_version=b"0.2.104", fw_build=0x0C8C0126, serial=b"1013D-0001",
                      proto_minor=26, fw_fpga_version=0x153C)
    v.append(_vec("host_resp_get_info_1_26", _f(P.Cmd.GET_INFO, 7, info.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.26 (80 bytes): FPGA 0x153C, caps add HOLDOFF (2), TRIG_TYPES (20), "
                  "PEAK_DETECT (21), COUNTER (22) = 0x7FEC4F"))
    v.append(_vec("host_resp_e_unsupported_fpga_mismatch_1_26", _f(P.Cmd.ARM, 8, P.error_payload(
        P.UNSUP_FPGA_MISMATCH, "FPGA bitstream mismatch: this firmware needs 0x153C"), P.Status.E_UNSUPPORTED,
        R).encode(), "E_UNSUPPORTED detail 1 with the 1.26 mismatch text (the scope runs another word than 0x153C)"))
    # the firmware's vectors req_set_trigger2* / resp_get_trigger_1_26 (gen_vectors.py) have the same bytes as these
    # structs: tests/test_trig26.py checks Trigger2.pack() against them
    pw = P.Trigger2(P.TRIG_PULSE_WIDTH, 0, P.TRIG2_F_LONGER, 0, 1500, 0, 140, 0, 0, 0)
    v.append(_vec("host_req_set_trigger2_pulse_longer", _f(P.Cmd.SET_TRIGGER2, 50, pw.pack()).encode(),
                  "SET_TRIGGER2 0x0219 (24 bytes): type 1 pulse width, polarity 0 positive pulse, flags LONGER, "
                  "source CH1, N 1500 samples (15 us at 1 MSa/s legacy words), H 0, level 140, level2 0, hold-off 0"))
    nth = P.Trigger2(P.TRIG_NTH_EDGE, 1, 0, 1, 3, 20000, 128, 0, 0, 0)
    v.append(_vec("host_req_set_trigger2_nth_edge", _f(P.Cmd.SET_TRIGGER2, 51, nth.pack()).encode(),
                  "SET_TRIGGER2: type 2 Nth edge, polarity 1 falling edges counted, source CH2, N 3, idle H 20000 "
                  "samples, level 128"))
    to = P.Trigger2(P.TRIG_TIMEOUT, 1, 0, 2, 200000, 0, 0, 0, 0, 0)
    v.append(_vec("host_req_set_trigger2_timeout_ext", _f(P.Cmd.SET_TRIGGER2, 52, to.pack()).encode(),
                  "SET_TRIGGER2: type 3 timeout, polarity 1 held low, source EXT, N 200000 x 5 ns = 1 ms, level 0"))
    ho = P.Trigger2(P.TRIG_EDGE, 0, 0, 0, 0, 0, 128, 0, 500_000, 0)
    v.append(_vec("host_req_set_trigger2_edge_holdoff", _f(P.Cmd.SET_TRIGGER2, 53, ho.pack()).encode(),
                  "SET_TRIGGER2: type 0 edge rising (N, H 0), CH1, level 128, hold-off 500 000 x 5 ns = 2.5 ms (the "
                  "firmware writes 0x66 with it: the next ARM clears a running hold-off)"))
    trig = P.Trigger(source=0, edge=0, level=140, mode=1, pretrigger_samples=1000, total_samples=4000,
                     holdoff=500000, auto_timeout=4000, pretrigger_words=500, total_words=2000,
                     trigger2=P.Trigger2(**{**pw.__dict__, "holdoff": 500000}))
    v.append(_vec("host_resp_get_trigger_1_26_pulse", _f(P.Cmd.GET_TRIGGER, 54, trig.pack(), flags=R).encode(),
                  "GET_TRIGGER response, protocol 1.26 (52 bytes): the 28-byte TRIGGER (12 hold-off 500000 units) then "
                  "the SET_TRIGGER2 block at 28..51 (pulse width longer than 1500, level 140, hold-off 500000)"))
    st = P.StatusResp(control=2, acq_state=1, flags=0x08, capture_id=44, ms_since_arm=3, uptime_ms=123456,
                      battery_level=18, pass_ms=20, pass_max_ms=35, settings_seq=17, capture_settings_seq=16,
                      run_state=2, capture_origin=0, features=0x7FF, fpga_37=P.STATUS37_HOLDOFF_RUNNING,
                      fpga_34=P.STATUS34_COUNTING | P.TRIG_NTH_EDGE, edges_left=2)
    v.append(_vec("host_resp_get_status_1_26_armed", _f(P.Cmd.GET_STATUS, 55, st.pack(), flags=R).encode(),
                  "GET_STATUS response, protocol 1.26 (52 bytes): ARMED (run_state SINGLE), features 0x7FF, 48 0x37 = "
                  "0x10 hold-off running, 49 0x34 = 0x22 counting + type 2 Nth edge, 50 edges still to count 2"))
    v.append(_vec("host_req_get_counter_read", _f(P.Cmd.GET_COUNTER, 60, P.CounterReq().pack()).encode(),
                  "GET_COUNTER 0x0213 request (8 bytes): what 0 = read the snapshot (the other fields ignored)"))
    v.append(_vec("host_req_get_counter_config", _f(P.Cmd.GET_COUNTER, 61, P.CounterReq(
        P.CounterReq.CONFIG, 3, 2, 140, 6).pack()).encode(),
        "GET_COUNTER request: what 1 = configure then read: gate 3 (1 s), source 2 (CH2), level 140, hysteresis 6"))
    cnt = P.CounterResp(P.COUNTER_F_NEW | P.COUNTER_F_VALID, 17, 2, 0, 1000, 20_000_000, 4_000_000, 112, 147, 128, 6,
                        P.counter_freq_mhz(1000, 20_000_000))
    v.append(_vec("host_resp_get_counter", _f(P.Cmd.GET_COUNTER, 60, cnt.pack(), flags=R).encode(),
                  "GET_COUNTER response (24 bytes): flags NEW|VALID, seq 17, gate 2 (100 ms), source 0 (the trigger "
                  "source, CH1), E 1000, T 20 000 000 clocks, W 4 000 000 (10.000000 kHz, duty 20 %), min 112, max "
                  "147, level 128, hysteresis 6, freq_mHz 10 000 000"))
    v.append(_vec("host_req_set_decim_peak", _f(P.Cmd.SET_DECIM, 62, P.SetDecimReq(P.DECIM_PEAK, 0).pack()).encode(),
                  "SET_DECIM filter 4 = peak detect (flags 0)"))
    dec = P.decim_config(P.DECIM_PEAK, 0, 199, 4000, P.DECIM_HAS_FIR | P.DECIM_HAS_CAPSTAGES)
    ds = P.DecimState(P.DECIM_PEAK, 0, dec.status, dec.shift_byte, dec.n, dec.gain, 199, 1_000_000, 0xFF, 0, 0, 0,
                      P.DECIM_MAX_TOTAL, 0, 0, int(P.Features(0x7FF)), 0, 0)
    v.append(_vec("host_resp_get_decim_peak", _f(P.Cmd.GET_DECIM, 62, ds.pack(), flags=R).encode(),
                  "GET_DECIM / SET_DECIM response (36 bytes) with peak detect at divider 199: filter 4, next mode 0x81 "
                  "(16-bit, K 1), shift byte 0xC0 (bit 7 peak active, bit 6 peak written, S 0), N 200, gain 1, "
                  "1 MSa/s, features 0x7FF (bits 8-10 TRIG_TYPES / PEAK / COUNTER)"))
    v.append(_vec("host_req_read_raw_peak", _f(P.Cmd.READ_RAW, 63, P.ReadRawReq(0x03, 1, 3, 0, 0, 4).pack()).encode(),
                  "READ_RAW CH1 both cores, addr_mode 1 (capture-relative), layout 3 = peak pairs, 4 words"))
    hdr = P.ReadRawHeader(77, 6209, 8192, 4, 0x03, 3, 3, 0).pack()
    v.append(_vec("host_resp_read_raw_peak", _f(P.Cmd.READ_RAW, 63, hdr + bytes((100, 101, 90, 102, 140, 141, 170,
                                                                                  139)), flags=R).encode(),
                  "READ_RAW response, layout 3: per channel 4 minima (100 101 90 102) then 4 maxima (140 141 170 139)"))
    ci = P.CaptureInfo(
        P.CaptureInfoHeader(capture_id=77, settings_seq=20, origin=0, flags=0x01, trigger_addr=6609,
                            capture_start_word=6209, divider=199, timeperdiv_index=0xFF, trig_source=0, trig_edge=0,
                            trig_level=140, trig_mode=1, pretrigger_samples=1000, total_samples=4000),
        [P.CaptureChannelInfo(1, 1, 0, 0, 1, 1000, 3325 * 25, 32768),
         P.CaptureChannelInfo(1, 3, 0, 0, 1, 1010, 33250, 33024)],
        decim_mode=dec.status, decim_shift=dec.shift_byte, ext_shift=0, decim_n=dec.n, has_decim=True,
        run=P.SeqRunInfo(wide=P.CAPINFO_WIDE | P.CAPINFO_PEAK),
        trig2=P.CaptureTrig2(P.TRIG_PULSE_WIDTH, P.TRIG2_F_LONGER, 1500, 0, 500000))
    v.append(_vec("host_resp_get_capture_info_1_26_peak", _f(P.Cmd.GET_CAPTURE_INFO, 64, ci.pack(), flags=R).encode(),
                  "GET_CAPTURE_INFO response (112 bytes) of a peak-detect host capture at divider 199 with a pulse-width "
                  "trigger: byte 68 mode 0x81, 69 shift byte 0xC0, 72 N 200, 76 run mode 0 (a single capture), 79 = 0x03 "
                  "(bit 0 16-bit records, bit 1 peak), 96 type 1, 97 flags LONGER, 100 N 1500, 104 H 0, 108 hold-off "
                  "500000"))
    return v


def build_host_vectors_1_25() -> list[dict[str, Any]]:
    """Protocol 1.25 (fw 0.2.102, one built-for bitstream) frames: GET_INFO 80 bytes with and without the mismatch,
    the refusal every non-basic command gets on a mismatch."""
    R = P.FLAG_RESPONSE
    C = P.Caps  # the firmware's fixed word (pc_variant_init; READ_LAG_UNVERIFIED still set, INTERLEAVE_UNVERIFIED clear)
    caps = int(C.PROG_TRIGGER_POS | C.GENERATOR | C.EXT_TRIGGER | C.SCREENSHOT | C.ENTER_FEL | C.READ_LAG_UNVERIFIED |
               C.SHARED_MODE | C.SD_SECTORS | C.DECIM | C.FIR | C.SEQ | C.ENC_CHECK | C.CAPTURE_STAGES)  # 0xFEC4B
    v = []
    info = P.InfoResp(fpga_version=0x153B, fpga_variant=2, ring_words=8192, caps=caps, gen_clock_hz=50_000_000,
                      max_total_samples=16382, fw_version=b"0.2.102", fw_build=0x0A014F16, serial=b"1013D-0001",
                      proto_minor=25, fw_fpga_version=0x153B)
    v.append(_vec("host_resp_get_info_1_25", _f(P.Cmd.GET_INFO, 4, info.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.25 (80 bytes): FPGA 0x153B = the built-for word at 76, flags 78 = 0"))
    bad = P.InfoResp(**{**info.__dict__, "fpga_version": 0x1532, "fpga_flags": P.FPGA_F_MISMATCH})
    v.append(_vec("host_resp_get_info_1_25_mismatch", _f(P.Cmd.GET_INFO, 5, bad.pack(), flags=R).encode(),
                  "GET_INFO response, protocol 1.25: the FPGA reports 0x1532, the firmware is built for 0x153B "
                  "(76), flags 78 bit 0 FPGA_MISMATCH; caps and geometry are the firmware's fixed ones"))
    v.append(_vec("host_resp_e_unsupported_fpga_mismatch", _f(P.Cmd.ARM, 6, P.error_payload(
        P.UNSUP_FPGA_MISMATCH, "FPGA bitstream mismatch: this firmware needs 0x153B"), P.Status.E_UNSUPPORTED,
        R).encode(),
        "E_UNSUPPORTED detail 1 with the mismatch text: every command outside the basic set on such a scope"))
    return v


def build_host_vectors_1_3() -> list[dict[str, Any]]:
    """Protocol 1.3 (collaborative mode) frames."""
    R = P.FLAG_RESPONSE
    v = []
    info = P.InfoResp(fpga_version=0x1532, fpga_variant=2, ring_words=8192, caps=0x3C03, gen_clock_hz=50_000_000,
                      max_total_samples=16382, fw_version=b"0.2.0", fw_build=0x0013C0DE, serial=b"1013D-0001",
                      proto_minor=3)
    v.append(_vec("host_resp_get_info_al3_proto_1_3", _f(P.Cmd.GET_INFO, 3, info.pack()[:76], flags=R).encode(),
                  "GET_INFO response, protocol 1.3: caps 0x3C03 (SHARED_MODE bit 13 added)"))
    st = P.StatusResp(control=2, acq_state=3, flags=0x0B, capture_id=44, trigger_addr=6609, capture_start_word=6209,
                      ms_since_arm=3, uptime_ms=123456, battery_level=18, pass_ms=20, pass_max_ms=35,
                      settings_seq=17, capture_settings_seq=16, run_state=0, capture_origin=0)
    v.append(_vec("host_resp_get_status_shared", _f(P.Cmd.GET_STATUS, 8, st.pack()[:44], flags=R).encode(),
                  "GET_STATUS response, protocol 1.3 (44 bytes): control 2 SHARED, host single DONE, capture 44, "
                  "settings_seq 17, capture_settings_seq 16, run_state STOP, capture_origin host"))
    v.append(_vec("host_req_set_acq_state_run", _f(P.Cmd.SET_ACQ_STATE, 30, P.SetAcqStateReq(1).pack()).encode(),
                  "SET_ACQ_STATE 0x0208 RUN (u8 state 1, 3 reserved)"))
    v.append(_vec("host_req_get_capture_info", _f(P.Cmd.GET_CAPTURE_INFO, 31).encode(),
                  "GET_CAPTURE_INFO 0x0209 request (empty)"))
    ci = P.CaptureInfo(
        P.CaptureInfoHeader(capture_id=45, settings_seq=17, origin=1, flags=0x01, trigger_addr=6609,
                            capture_start_word=6209, divider=19, timeperdiv_index=24, trig_source=1, trig_edge=1,
                            trig_level=160, trig_mode=1, pretrigger_samples=800, total_samples=16000),
        [P.CaptureChannelInfo(1, 5, 0, 0, 2, 1000, 3325, 32768),
         P.CaptureChannelInfo(1, 2, 1, 0, 1, 1010, 33250, 33024)])
    v.append(_vec("host_resp_get_capture_info", _f(P.Cmd.GET_CAPTURE_INFO, 31, ci.pack(), flags=R).encode(),
                  "GET_CAPTURE_INFO response (68 bytes): capture 45 from the UI RUN loop, settings_seq 17, triggered, "
                  "divider 19, CH2 falling 160 normal, 800/16000; CH1 range 5 DC 10x, CH2 range 2 AC 1x"))
    return v


def check_file(path: Path) -> list[str]:
    """Return mismatches between the Python parsers and the file."""
    doc = json.loads(path.read_text(encoding="utf-8"))
    errs = []
    for vec in doc["vectors"]:
        data = bytes.fromhex(vec["hex"])
        hf = host_frames(data)
        if hf != vec["frames"]:
            errs.append(f"{vec['name']}: host frames {hf} != {vec['frames']}")
        de = device_events(data)
        exp = [dict(sorted(e.items())) for e in vec["device_events"]]
        if [dict(sorted(e.items())) for e in de] != exp:
            errs.append(f"{vec['name']}: device events {de} != {vec['device_events']}")
    return errs


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser(prog="python -m fnirsi1013d.vectors", description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--file", type=Path, default=DEFAULT_PATH,
                    help="the vectors file (default: docs/protocol-vectors.json of the checkout, when run from one)")
    ap.add_argument("--merge", action="store_true", help="add host vectors with new names (keeps the rest)")
    ap.add_argument("--check", action="store_true", help="check the Python parsers against the file")
    a = ap.parse_args(argv)
    if a.file is None:
        ap.error("--file is required: no repository checkout around this package to take "
                 "docs/protocol-vectors.json from")
    if not a.file.is_file():
        ap.error(f"--file {a.file}: no such file")
    if a.merge:
        doc = json.loads(a.file.read_text(encoding="utf-8"))
        names = {x["name"] for x in doc["vectors"]}
        new = [x for x in build_host_vectors() if x["name"] not in names]
        doc["vectors"].extend(new)
        with open(a.file, "w", newline="\n", encoding="utf-8") as fh:
            json.dump(doc, fh, indent=1)
            fh.write("\n")
        print(f"added {len(new)} host vectors; {len(doc['vectors'])} total")
    if a.check or not a.merge:
        errs = check_file(a.file)
        for e in errs:
            print("FAIL:", e)
        print("ok" if not errs else f"{len(errs)} mismatches")
        raise SystemExit(1 if errs else 0)


if __name__ == "__main__":
    main()
