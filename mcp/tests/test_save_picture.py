"""Protocol 1.37 (docs/protocol.md section 14 row 80): SAVE_PICTURE 0x0505, MENU > Save picture from the host, and the
tool scope_save_picture (tier 1)."""

from __future__ import annotations

import anyio
import pytest

from fnirsi1013d import protocol as P
from fnirsi1013d.scope import Scope
from fnirsi1013d.transport import DeviceError


def test_layout_and_constants():
    r = P.SavePictureResp(P.PICTURE_FILE_BYTES, 9, 14, b"pictures/1.bmp")
    b = r.pack()
    assert len(b) == 56 and b[:4] == (768070).to_bytes(4, "little") and b[4:6] == b"\x09\x00"
    assert b[6:8] == b"\x0e\x00" and b[8:22] == b"pictures/1.bmp" and b[22:] == bytes(34)
    back = P.SavePictureResp.unpack(b)
    assert back.name_str == "pictures/1.bmp" and back.notice == P.PIC_E_THUMB_CORRUPT
    assert P.Cmd.SAVE_PICTURE == 0x0505 and P.CMD_CAP[P.Cmd.SAVE_PICTURE] == P.Caps.SD_SECTORS
    assert P.Cmd.SAVE_PICTURE in P.BASIC_CMDS and P.REQUEST_SIZES[P.Cmd.SAVE_PICTURE] == 0
    assert P.PROTO_MINOR >= P.SAVE_PICTURE_MINOR == 37


def test_save_picture_sim(sim_factory):
    srv = sim_factory()
    d = srv.device
    with Scope.connect(srv.url) as s:
        assert s.has_save_picture
        sd_before = bytes(d.sd.read(0, 64))
        r1, r2 = s.save_picture(), s.save_picture()
        assert (r1.name_str, r2.name_str) == ("pictures/1.bmp", "pictures/2.bmp")
        assert r1.bytes_written == P.PICTURE_FILE_BYTES and r1.notice == 0
        assert list(d.pictures) == ["pictures/2.bmp", "pictures/1.bmp"]
        assert len(d.pictures["pictures/1.bmp"]) == 800 * 480 * 2
        assert bytes(d.sd.read(0, 64)) == sd_before          # no sector of the card image touched
        d.pic_notice = P.PIC_E_THUMB_CORRUPT
        assert s.save_picture().notice == P.PIC_E_THUMB_CORRUPT
        d.pic_notice = 0
        for code in (P.PIC_E_CREATE, P.PIC_E_WRITE, P.PIC_E_DIR, P.PIC_E_FS, P.PIC_E_FULL):
            d.pic_fail = code
            with pytest.raises(DeviceError) as e:
                s.save_picture()
            assert (e.value.status, e.value.detail) == (P.Status.E_IO, code)
        d.pic_fail = 0
        d.pic_viewer = True
        with pytest.raises(DeviceError) as e:
            s.save_picture()
        assert (e.value.status, e.value.detail) == (P.Status.E_STATE, P.PIC_ST_VIEWER)
        d.pic_viewer = False
        d.sd.present = False
        with pytest.raises(DeviceError) as e:
            s.save_picture()
        assert (e.value.status, e.value.detail) == (P.Status.E_IO, P.PIC_E_NO_CARD)
        assert len(d.pictures) == 3


def test_older_firmware_has_no_save_picture(sim_factory):
    srv = sim_factory(proto_minor=36)
    with Scope.connect(srv.url) as s:
        assert not s.has_save_picture
        with pytest.raises(DeviceError) as e:
            s.save_picture()
        assert e.value.status == P.Status.E_UNKNOWN_CMD
        assert not srv.device.pictures


def test_save_picture_tool(sim_factory, tmp_path):
    from test_server import client_for

    srv = sim_factory()
    d = srv.device

    async def main():
        async with client_for(srv, tmp_path) as c:
            r = await c.call("scope_save_picture")
            assert r["ok"] and r["file"] == "pictures/1.bmp" and r["bytes"] == 768070
            assert any("not on this computer" in x for x in r["caveats"])
            d.pic_notice = P.PIC_E_THUMB_CORRUPT
            r = await c.call("scope_save_picture")
            assert "corrupt thumbnail file" in r["caveats"][0]
            d.pic_notice = 0
            d.pic_fail = P.PIC_E_WRITE
            assert "card full" in await c.fails("scope_save_picture")
            d.pic_fail = 0
            d.pic_viewer = True
            assert "viewer is open" in await c.fails("scope_save_picture")
            d.pic_viewer = False
            d.sd.present = False
            assert "no SD card" in await c.fails("scope_save_picture")
    anyio.run(main)


def test_save_picture_tool_old_firmware(sim_factory, tmp_path):
    from test_server import client_for

    srv = sim_factory(proto_minor=36)

    async def main():
        async with client_for(srv, tmp_path) as c:
            assert "protocol 1.37" in await c.fails("scope_save_picture")
    anyio.run(main)
