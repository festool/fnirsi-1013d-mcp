"""REBOOT (protocol 1.36, docs/protocol.md section 8.8 and row 77): restart the scope into the image its card boots, and
wait for it to come back on USB.

The firmware resets the SoC with the watchdog; the boot ROM loads Atlan's bootloader from sector 16, which acts on the
boot-mode byte (sector 710 byte 31): 0 starts the open firmware at sector 750 at once, > 3 shows the boot menu and,
untouched, starts the preselected target (``mode & 3``) when its countdown ends (``protocol.boot_path``). REBOOT never
changes that byte. ``set_boot_mode`` is the separate, explicit way to change it (a guarded SD write of sector 710 with a
verified backup); nothing here calls it on its own.

Used by ``fnirsi1013d-sd write --reboot``, ``fnirsi1013d-flash --persist-only --reboot`` and the MCP tool
``scope_reboot``.
"""

from __future__ import annotations

import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable

from . import protocol as P
from .scope import Scope
from .transport import DeviceError, TransportError

#: how long to wait for the scope to come back after REBOOT: the delay, 0.3 s detach, 0.5 s watchdog, the boot menu's
#: countdown (boot mode > 3; a few seconds) and about 1.5 s from the image's start to USB enumeration [U: not measured]
DEFAULT_RETURN_S = 30.0
POLL_S = 0.5


class RebootError(Exception):
    pass


@dataclass
class RebootResult:
    old_version: str
    old_build: int
    boot: P.BootPath
    will_save: bool
    new_version: str | None = None
    new_build: int | None = None
    new_proto: str | None = None
    uptime_ms: int | None = None
    seconds: float = 0.0
    waited: bool = False
    notes: list[str] = field(default_factory=list)

    @property
    def back(self) -> bool:
        return self.new_version is not None

    @property
    def changed(self) -> bool:
        return self.back and (self.new_version, self.new_build) != (self.old_version, self.old_build)

    def as_dict(self) -> dict[str, Any]:
        return {"before": {"fw_version": self.old_version, "fw_build": f"{self.old_build:08x}"},
                "after": ({"fw_version": self.new_version, "fw_build": f"{self.new_build:08x}",
                           "protocol": self.new_proto, "uptime_s": round((self.uptime_ms or 0) / 1000, 2)}
                          if self.back else None),
                "image_changed": self.changed, "boot_mode": self.boot.mode, "boot_path": self.boot.text,
                "settings_saved": self.will_save, "seconds": round(self.seconds, 2), "notes": self.notes}


def read_boot_mode(s: Scope) -> int | None:
    """The card's boot-mode byte (sector 710 byte 31) through SD_READ_SECTORS, or None without SD access / a card."""
    if not s.info.caps & P.Caps.SD_SECTORS:
        return None
    try:
        return s.sd_read(P.BOOT_MODE_SECTOR, 1)[P.BOOT_MODE_OFFSET]
    except (DeviceError, TransportError):
        return None


def image_problem(s: Scope) -> str | None:
    """Why the card's sector 750 would not start (SD_INFO with VERIFY), or None when it holds an eGON.EXE whose
    checksum is right. The bootloader hangs on "Not an executable" otherwise."""
    if not s.info.caps & P.Caps.SD_SECTORS:
        return None
    info = s.sd_info(verify=True)
    h = next((h for h in info.headers if h.sector == 750), None)
    if h is None or h.magic != 2:
        return "sector 750 holds no eGON.EXE image: the bootloader would stop at 'Not an executable'"
    if h.check != P.SD_CHECK_OK:
        return f"sector 750's eGON.EXE image fails its check ({h.check}): it may not start"
    return None


def set_boot_mode(s: Scope, mode: int, backup_dir: Path, say: Callable[[str], None] = print) -> int:
    """Write ``mode`` to the card's boot-mode byte (sector 710 byte 31), nothing else of the sector: a verified backup
    of sector 710 first, then the guarded SD write (flag CONFIG) and the read-back compare. Persistent: it changes
    every later power-on too. Returns the previous value."""
    if not 0 <= mode <= 255:
        raise ValueError("boot mode 0..255")
    stamp = time.strftime("%Y%m%d-%H%M%S")
    bk = s.sd_card().backup(P.BOOT_MODE_SECTOR, 1, Path(backup_dir) / f"sd_710-711_{stamp}.bin")
    say(f"backup of sector 710 verified: {bk.path} sha256 {bk.sha256}")
    sec = bytearray(s.sd_read(P.BOOT_MODE_SECTOR, 1))
    old = sec[P.BOOT_MODE_OFFSET]
    if old == mode:
        say(f"boot-mode byte already {mode}: nothing written")
        return old
    sec[P.BOOT_MODE_OFFSET] = mode
    plan = s.sd_write(bytes(sec), P.BOOT_MODE_SECTOR, P.SD_WR_CONFIG)
    if not plan.ok:
        raise RebootError("; ".join(plan.refusals))
    say(f"boot-mode byte {old} -> {mode} written and read back")
    return old


def wait_for_scope(url: str, t_sent: float, timeout_s: float = DEFAULT_RETURN_S,
                   connect: Callable[[str], Scope] = Scope.connect,
                   sleep: Callable[[float], None] = time.sleep) -> tuple[P.InfoResp, P.StatusResp, float]:
    """Poll ``url`` until a scope answers whose uptime is shorter than the time since REBOOT was sent (so the old
    instance, still answering during its delay, is not taken for the new one). Returns GET_INFO, GET_STATUS and the
    seconds since ``t_sent``."""
    deadline = t_sent + timeout_s
    last = "no answer"
    while time.monotonic() < deadline:
        try:
            s = connect(url)
        except (TransportError, DeviceError, OSError) as e:
            last = str(e)
            sleep(POLL_S)
            continue
        try:
            info = s.info
            st = s.status()
            since = time.monotonic() - t_sent
            if st.uptime_ms / 1000.0 <= since:
                return info, st, since
            last = f"the old instance still answers (uptime {st.uptime_ms / 1000:.1f} s)"
        except (TransportError, DeviceError) as e:
            last = str(e)
        finally:
            s.close()
        sleep(POLL_S)
    raise RebootError(f"the scope did not come back within {timeout_s:g} s ({last})")


def reboot_and_wait(s: Scope, url: str, *, save: bool = True, delay_ms: int = 0, wait: bool = True,
                    timeout_s: float = DEFAULT_RETURN_S, connect: Callable[[str], Scope] = Scope.connect,
                    sleep: Callable[[float], None] = time.sleep, say: Callable[[str], None] = print,
                    force: bool = False) -> RebootResult:
    """REBOOT the connected scope ``s`` (closed afterwards), then wait for it on ``url`` and read the new GET_INFO.
    Refuses (before anything is sent) when the card's sector 750 would not start and the boot path leads there, unless
    ``force``. Does not wait when the boot path leads away from the open firmware (no protocol port comes back)."""
    if not s.has_reboot:
        raise RebootError(f"firmware {s.info.fw_version_str} (protocol 1.{s.info.proto_minor}) has no REBOOT "
                          "(protocol 1.36, caps REBOOT): load such an image first, or power-cycle by hand")
    old = s.info
    mode = read_boot_mode(s)
    path = P.boot_path(mode)
    if path.reaches_open_firmware and not force:
        problem = image_problem(s)
        if problem:
            raise RebootError(f"{problem}; not rebooting (pass force to reboot anyway)")
    say(f"next boot: {path.text}")
    t_sent = time.monotonic()
    try:
        resp = s.reboot(save=save, delay_ms=delay_ms)
    finally:
        s.close()
    path = P.boot_path(resp.boot_mode_known)  # the firmware's own read, the moment it accepted
    res = RebootResult(old.fw_version_str, old.fw_build, path, resp.will_save)
    if save and not resp.will_save:
        res.notes.append("the settings were not saved (a picture / waveform viewer was open, or the settings sector "
                         "is not in a state the power-off save writes)")
    say(f"REBOOT accepted (fw {old.fw_version_str} build {old.fw_build:08x}); "
        f"settings {'saved' if resp.will_save else 'not saved'}")
    if not wait:
        return res
    if not path.reaches_open_firmware:
        res.notes.append(f"not waiting: {path.text}")
        return res
    info, st, since = wait_for_scope(url, t_sent, timeout_s + resp.delay_ms / 1000.0, connect, sleep)
    res.waited = True
    res.new_version, res.new_build = info.fw_version_str, info.fw_build
    res.new_proto, res.uptime_ms, res.seconds = f"{info.proto_major}.{info.proto_minor}", st.uptime_ms, since
    say(f"scope back after {since:.1f} s: fw {res.new_version} build {res.new_build:08x}, protocol {res.new_proto}"
        + ("" if res.changed else " (the same image as before)"))
    return res
