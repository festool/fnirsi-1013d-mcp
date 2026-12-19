"""Protocol 1.36 REBOOT: the request checks, the boot paths, the simulator's reset model, ``fnirsi1013d-sd write
--reboot``, ``fnirsi1013d-flash --persist-only --reboot`` and the MCP tool ``scope_reboot`` (no hardware)."""

from __future__ import annotations

import struct
from pathlib import Path

import pytest

from fnirsi1013d import flash as F
from fnirsi1013d import protocol as P
from fnirsi1013d import reboot as RB
from fnirsi1013d.scope import Scope
from fnirsi1013d.simulator import SIM_BUILD, make_egon_image
from fnirsi1013d.transport import DeviceError, Transport, open_link

NEW = P.ImageIdentity("0.4.9", 0x0BADCAFE, (26, 12, 19, 12, 0, 0), (1, 36))


def set_boot_byte(srv, mode: int) -> None:
    sec = bytearray(srv.device.sd.read(P.BOOT_MODE_SECTOR, 1))
    sec[P.BOOT_MODE_OFFSET] = mode
    srv.device.sd.put(P.BOOT_MODE_SECTOR, bytes(sec))


@pytest.fixture
def rsim(sim_factory):
    srv = sim_factory(reboot_return_s=0.3)
    set_boot_byte(srv, 4)  # the maintainer's card: the boot menu, the open firmware preselected
    return srv


def req(t: Transport, payload: bytes) -> P.Frame:
    return t.request(P.Cmd.REBOOT, payload, check=False, retries=0)


def test_protocol_constants():
    assert P.PROTO_MINOR >= P.REBOOT_MINOR == 36
    assert P.Caps.REBOOT == 1 << 31 and P.CMD_CAP[P.Cmd.REBOOT] == P.Caps.REBOOT
    assert P.Cmd.REBOOT == 0x0F03 and P.Cmd.REBOOT in P.BASIC_CMDS
    assert struct.pack("<I", P.REBOOT_MAGIC) == b"BOOT"
    assert P.RebootReq().pack() == b"BOOT\x01\x00\x00\x00" and P.RebootReq.size() == 8 == P.RebootResp.size()


@pytest.mark.parametrize("mode,target,menu", [
    (0, "open_firmware", False), (1, "stock_firmware", False), (2, "fel", False), (3, "updater", False),
    (4, "open_firmware", True), (5, "stock_firmware", True), (6, "fel", True), (7, "updater", True),
    (0xFC, "open_firmware", True)])
def test_boot_path(mode, target, menu):
    p = P.boot_path(mode)
    assert (p.target, p.menu, p.reaches_open_firmware) == (target, menu, target == "open_firmware")
    assert P.boot_path(None).target == "unknown" and not P.boot_path(None).reaches_open_firmware


def test_request_checks_in_firmware_order(rsim, transport):
    assert req(transport, b"BOOT").status == P.Status.E_BAD_LEN
    bad = [(P.RebootReq(magic=P.ENTER_FEL_MAGIC), P.REBOOT_D_MAGIC), (P.RebootReq(flags=2), P.REBOOT_D_FLAGS),
           (P.RebootReq(reserved=1), P.REBOOT_D_RESERVED), (P.RebootReq(delay_ms=5001), P.REBOOT_D_DELAY)]
    for r, detail in bad:
        f = req(transport, r.pack())
        assert f.status == P.Status.E_BAD_ARG and struct.unpack_from("<H", f.payload)[0] == detail
    assert rsim.device.reboots == 0 and rsim.device.reboot_requested is None


def test_answer_before_the_reset_and_back_with_a_new_uptime(rsim):
    s = Scope.connect(rsim.url)
    assert s.has_reboot and s.info.caps & P.Caps.REBOOT
    st0 = s.status()
    r = s.reboot(save=True, delay_ms=100)
    assert (r.boot_mode_known, r.will_save, r.delay_ms) == (4, True, 100)
    s.close()
    assert rsim.device.reboots == 1 and rsim.device.offline_until > 0
    import time
    info, st, since = RB.wait_for_scope(rsim.url, time.monotonic() - 0.05, 5.0)
    assert info.fw_build == SIM_BUILD and st.uptime_ms <= since * 1000 and st0.uptime_ms >= 0


def test_no_save_when_not_allowed_and_no_card(rsim):
    rsim.device.reboot_no_save = True
    rsim.device.sd.present = False
    s = Scope.connect(rsim.url)
    r = s.reboot(save=True)
    s.close()
    assert r.boot_mode_known is None and not r.will_save and r.boot_mode == 0xFF


def test_older_firmware_has_no_reboot(sim_factory):
    srv = sim_factory(proto_minor=33)
    s = Scope.connect(srv.url)
    assert not s.has_reboot and not s.info.caps & P.Caps.REBOOT
    with pytest.raises(DeviceError):
        s.reboot()
    f = s.t.request(P.Cmd.REBOOT, P.RebootReq().pack(), check=False, retries=0)
    assert f.status in (P.Status.E_UNKNOWN_CMD, P.Status.E_UNSUPPORTED)
    s.close()


def test_reboot_and_wait_reports_the_cards_image(rsim):
    rsim.device.sd.put(750, make_egon_image(200 * 1024, ident=NEW))
    lines: list[str] = []
    r = RB.reboot_and_wait(Scope.connect(rsim.url), rsim.url, timeout_s=5, say=lines.append)
    assert r.back and r.changed and r.new_version == "0.4.9" and r.new_build == 0x0BADCAFE
    assert r.boot.mode == 4 and r.boot.menu and r.will_save
    d = r.as_dict()
    assert d["after"]["fw_build"] == "0badcafe" and d["before"]["fw_build"] == f"{SIM_BUILD:08x}"
    assert any("boot menu" in ln for ln in lines) and any("scope back after" in ln for ln in lines)
    # the boot-mode byte is never changed by REBOOT
    assert rsim.device.sd.read(P.BOOT_MODE_SECTOR, 1)[P.BOOT_MODE_OFFSET] == 4
    assert not any(w[0] <= P.BOOT_MODE_SECTOR < w[0] + w[1] for w in rsim.device.sd.writes)


def test_refuses_when_sector_750_would_not_start(rsim):
    rsim.device.sd.put(750, bytes(512))
    s = Scope.connect(rsim.url)
    with pytest.raises(RB.RebootError, match="no eGON.EXE"):
        RB.reboot_and_wait(s, rsim.url, say=lambda m: None)
    assert rsim.device.reboots == 0
    s.close()


@pytest.mark.parametrize("mode", [1, 2, 3, 5])
def test_paths_away_from_the_open_firmware_do_not_wait(rsim, mode):
    set_boot_byte(rsim, mode)
    r = RB.reboot_and_wait(Scope.connect(rsim.url), rsim.url, timeout_s=1, say=lambda m: None)
    assert not r.waited and not r.back and any("not waiting" in n for n in r.notes)
    assert rsim.device.offline_forever


def test_set_boot_mode_backs_up_and_changes_only_byte_31(rsim, tmp_path):
    before = rsim.device.sd.read(P.BOOT_MODE_SECTOR, 1)
    s = Scope.connect(rsim.url)
    lines: list[str] = []
    assert RB.set_boot_mode(s, 0, tmp_path / "bk", say=lines.append) == 4
    after = rsim.device.sd.read(P.BOOT_MODE_SECTOR, 1)
    assert after[P.BOOT_MODE_OFFSET] == 0 and after[:31] == before[:31] and after[32:] == before[32:]
    bk = list((tmp_path / "bk").glob("sd_710-711_*.bin"))
    assert len(bk) == 1 and bk[0].read_bytes() == before
    assert RB.set_boot_mode(s, 0, tmp_path / "bk", say=lines.append) == 0 and "nothing written" in lines[-1]
    s.close()


def test_sd_cli_write_then_reboot(rsim, tmp_path):
    from fnirsi1013d import sdcli
    img = tmp_path / "scope.bin"
    img.write_bytes(make_egon_image(100 * 1024, ident=NEW))
    out: list[str] = []
    kw = dict(scope_factory=lambda url: Scope.connect(url), out=out.append, backup_dir=tmp_path / "bk")
    assert sdcli.run(["--port", rsim.url, "write", str(img), "--sector", "750", "--dry-run", "--reboot"], **kw) == 2
    rc = sdcli.run(["--port", rsim.url, "write", str(img), "--sector", "750", "--yes", "--reboot",
                    "--reboot-timeout", "5"], confirm=lambda p: "WRITE 200@750", **kw)
    assert rc == 0, "\n".join(out)
    text = "\n".join(out)
    assert "written and read back identically" in text and "fw 0.4.9 build 0badcafe" in text
    assert text.index("read back identically") < text.index("REBOOT accepted")


def test_sd_cli_reboot_refused_on_old_firmware(sim_factory, tmp_path):
    from fnirsi1013d import sdcli
    srv = sim_factory(proto_minor=33)
    img = tmp_path / "scope.bin"
    img.write_bytes(make_egon_image(10 * 1024))
    out: list[str] = []
    rc = sdcli.run(["--port", srv.url, "write", str(img), "--sector", "750", "--yes", "--reboot"],
                   scope_factory=lambda url: Scope.connect(url), out=out.append, backup_dir=tmp_path / "bk",
                   confirm=lambda p: "WRITE 20@750")
    assert rc == 2 and "no REBOOT" in out[-1] and srv.device.sd.writes == []


def persister(srv, tmp_path: Path, image: bytes, **kw):
    from test_flash import FakeHost
    p = tmp_path / "fnirsi_1013d.bin"
    p.write_bytes(image)
    lines: list[str] = []
    f = F.Flasher(port=srv.url, image=p, windows=True, runner=FakeHost(), out=lines.append,
                  transport_factory=lambda url: Transport(open_link(url)), sleep=lambda s: None, fel_timeout=5,
                  port_timeout=5, backup_dir=tmp_path / "backups", persist_only=True, force=True, reboot=True,
                  reboot_timeout=5, **kw)
    return f, lines


def test_flash_persist_only_reboot(rsim, tmp_path):
    image = make_egon_image(120 * 1024, ident=NEW)
    assert F.image_build(image) == 0x0BADCAFE and F.image_build(make_egon_image(4096)) is None
    f, lines = persister(rsim, tmp_path, image)
    assert f.run_all() == 0, "\n".join(lines)
    text = "\n".join(lines)
    assert "verified on the card" in text and "fw 0.4.9 build 0badcafe" in text and "FAILED" not in text


def test_flash_reboot_into_stock_firmware_fails_with_8(rsim, tmp_path):
    set_boot_byte(rsim, 1)
    f, lines = persister(rsim, tmp_path, make_egon_image(64 * 1024, ident=NEW))
    assert f.run_all() == 8, "\n".join(lines)
    assert "stock FNIRSI firmware" in "\n".join(lines)


def test_flash_reboot_needs_persist(capsys):
    with pytest.raises(SystemExit):
        F.main(["--image", __file__, "--reboot"])
    assert "--reboot needs --persist" in capsys.readouterr().err


# --- MCP tool ---------------------------------------------------------------------------------------------------


@pytest.fixture
def anyio_backend():
    return "asyncio"


@pytest.mark.anyio
async def test_scope_reboot_tool(rsim, tmp_path):
    from test_server import client_for
    rsim.device.sd.put(750, make_egon_image(150 * 1024, ident=NEW))
    async with client_for(rsim, tmp_path, max_tier=3, enable_raw=False) as c:
        r = await c.call("scope_reboot", timeout_s=5)
        assert r["confirmation_required"] and "boot menu" in r["summary"] and "boot_mode_token" not in r
        assert rsim.device.reboots == 0
        r = await c.call("scope_reboot", timeout_s=5, confirm_token=r["token"])
        assert r["ok"] and r["after"]["fw_version"] == "0.4.9" and r["after"]["fw_build"] == "0badcafe"
        assert r["image_changed"] and r["boot_mode"] == 4 and r["settings_saved"]
        info = await c.call("scope_info")  # the server reconnects to the new instance
        assert info["fw_version"] == "0.4.9"
    assert rsim.device.sd.read(P.BOOT_MODE_SECTOR, 1)[P.BOOT_MODE_OFFSET] == 4


@pytest.mark.anyio
async def test_scope_reboot_set_boot_mode_needs_both_tokens(rsim, tmp_path):
    from test_server import client_for
    async with client_for(rsim, tmp_path, max_tier=3, enable_raw=False) as c:
        args = {"timeout_s": 5, "set_boot_mode": "open_firmware"}
        r = await c.call("scope_reboot", **args)
        assert r["confirmation_required"] and "PERSISTENT" in r["boot_mode_summary"]
        tok, btok = r["token"], r["boot_mode_token"]
        r2 = await c.call("scope_reboot", **args, confirm_token=tok)  # the boot-mode token missing
        assert r2["confirmation_required"] and rsim.device.reboots == 0
        tok, btok = r2["token"], r2["boot_mode_token"]
        r3 = await c.call("scope_reboot", **args, confirm_token=tok, boot_mode_token=btok)
        assert r3["ok"] and r3["boot_mode"] == 0 and rsim.device.reboots == 1
    assert rsim.device.sd.read(P.BOOT_MODE_SECTOR, 1)[P.BOOT_MODE_OFFSET] == 0
    assert list((tmp_path / "data" / "backups").glob("sd_710-711_*.bin"))


@pytest.mark.anyio
async def test_scope_reboot_refuses_a_card_without_an_image(rsim, tmp_path):
    from test_server import client_for
    rsim.device.sd.put(750, bytes(512))
    async with client_for(rsim, tmp_path, max_tier=3, enable_raw=False) as c:
        msg = await c.fails("scope_reboot")
        assert "no eGON.EXE" in msg and rsim.device.reboots == 0


@pytest.mark.anyio
async def test_scope_reboot_is_tier_3(rsim, tmp_path):
    from test_server import client_for
    async with client_for(rsim, tmp_path, max_tier=2, enable_raw=False) as c:
        names = {t.name for t in (await c.session.list_tools()).tools}
        assert "scope_reboot" not in names
