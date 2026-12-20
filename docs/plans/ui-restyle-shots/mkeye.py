"""Writes the eye_cli input blob the UI restyle renders read on stdin (scope_shot eye / eyeov): the 2 Mb/s bench capture
(mcp/tests/fixtures/eye_2M_oneterm_3caps.npz) with the Quality overlay's usual configuration. usage: mkeye.py OUT.blob"""
import dataclasses
import struct
import sys
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "mcp" / "src"))
import fnirsi1013d.canfd_eye as E  # noqa: E402

d = np.load(ROOT / "mcp" / "tests" / "fixtures" / "eye_2M_oneterm_3caps.npz")
cur = E.EyeConfig.defaults()
cfg, _, _ = E.merge_cfg(cur, dataclasses.replace(cur, mask=E.M_RATES | E.M_PHASE, nominal_bps=500_000, data_bps=2_000_000,
                                                 phase=E.PHASE_DATA))
cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING
caps = [(d["ch1"][i], d["ch2"][i]) for i in range(3)] * 4
n = len(caps[0][0])
b = bytearray(b"EYE1" + struct.pack("<III", n, int(d["sample_ps"]), len(caps)))
b += cfg.pack() + np.asarray(d["lut1"], "<i2").tobytes() + np.asarray(d["lut2"], "<i2").tobytes()
for a, c in caps:
    b += np.asarray(a, np.uint8).tobytes() + np.asarray(c, np.uint8).tobytes()
Path(sys.argv[1]).write_bytes(bytes(b))
