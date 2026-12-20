#!/usr/bin/env python3
"""Glow kernel A/B for the CAN FD eye: the same accumulated map, only the display kernel changes.

Reads raw captures saved as ``cap_NNNN.npz`` (keys t, CH1_volts, CH2_volts, CH1_codes, CH2_codes, meta_json: the host's
scope_capture dump), folds them with the Python eye engine (bit-exact with the firmware's eye_core.c; probe = differential
CH1 - CH2, the code -> mV tables from the capture's own channel metadata, Auto setup on, 8 Mb/s data phase shown) and paints
the one resulting map with seven display kernels. The kernels are display only: the map, the counters and the verdict are
those of the raw samples (the firmware's rule), and the exposure (the top of the log scale) is the one eye_norm takes from
the unfiltered map, the same for every kernel.

    uv run python tools/glow_ab.py --data <dir with cap_*.npz> --out ../docs/plans/glow-ab

Writes sheet.png (all variants side by side), crops.png (rail stripes and an edge shoulder, magnified), metrics.md /
metrics.json and the kernel cost table. Needs numpy and matplotlib (the dev extra).
"""
from __future__ import annotations

import argparse
import glob
import json
import sys
from pathlib import Path

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "src"))
from fnirsi1013d import canfd_eye as E  # noqa: E402

# (label, name, vertical taps, horizontal taps, integer denominator) -- the kernel is outer(vertical, horizontal) / D;
# None: no filter (Dots). Weights are integers so that the display count is exact: ceil(sum / D), as the firmware's
# (v + 15) >> 4 is for (b). Map rows are voltage (vertical), map columns are phase (horizontal).
KERNELS = [
    ("a", "Dots (no glow)", None, None, 1),
    ("b", "isotropic 3x3 [1 2 1]x[1 2 1]/16 (installed until fw 0.4.9)", [1, 2, 1], [1, 2, 1], 16),
    ("c", "H [1 6 1]/8 x V [1 2 1]/4", [1, 2, 1], [1, 6, 1], 32),
    ("d", "H [.15 .7 .15] x V [.25 .5 .25]", [1, 2, 1], [3, 14, 3], 80),
    ("e", "V 5-tap [1 4 6 4 1]/16 x H [1 2 1]/4", [1, 4, 6, 4, 1], [1, 2, 1], 64),
    ("f", "integer 3x3 [3 11 3; 5 20 5; 3 11 3]/64", None, None, 64),
    ("g", "H [1 2 1]/4 x V [1 3 4 3 1]/12", [1, 3, 4, 3, 1], [1, 2, 1], 48),
    # not asked for: the finding of a to g is that the rail stripes (two rails 3 rows apart) are set by the VERTICAL taps; these
    # two keep the vertical weight in the middle row
    ("h", "extra: H [1 2 1]/4 x V [1 6 1]/8", [1, 6, 1], [1, 2, 1], 32),
    ("i", "extra: H [1 6 1]/8 x V [1 6 1]/8", [1, 6, 1], [1, 6, 1], 64),
    # the ceil rule (every cell next to a measured one is lit) sets the footprint; rounding to nearest keeps (b)'s weights
    ("j", "extra: (b) rounded to nearest, measured cell >= 1", [1, 2, 1], [1, 2, 1], 16),
    ("k", "extra: (c) rounded to nearest, measured cell >= 1 (installed since fw 0.4.10)", [1, 2, 1], [1, 6, 1], 32),
]
F_WEIGHTS = np.array([[3, 11, 3], [5, 20, 5], [3, 11, 3]], np.int64)

# cost per map cell if the kernel is run densely over the 364 x 200 map (the firmware skips cells whose neighbourhood is
# empty only for the paint, not for the sums; both are listed). ARM9 integer ops: shift-and-add weights (1, 2, 4, 6 = 4 + 2,
# 3 = 2 + 1, 14 = 16 - 2, 11, 20 = 16 + 4 ...) need no multiply; "mul" is the count of real multiplies if the weights were
# multiplied (symmetry folded: a (l + r) + b c).
COST = {
    "a": dict(taps="1", passes=0, mul=0, ops=0, note="none: the measured cell only"),
    "b": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=9, note="shifts and adds only; eye_render until fw 0.4.9"),
    "c": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=11, note="6 = (x << 2) + (x << 1): two more shifts"),
    "d": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=13, note="14 = (x << 4) - (x << 1); denominator 80 = 5 x 16: one multiply by a reciprocal, or use /64 "
                                                                       "weights [3 10 3] x [1 2 1] (sum 64)"),
    "e": dict(taps="3 + 5 (separable)", passes=2, mul=5, ops=14, note="6 = 4 + 2; five rows of the map live in the pass (one more than b)"),
    "f": dict(taps="3 x 3 (not separable)", passes=1, mul=6, ops=20, note="rank 2: nine weights, no row sharing; 20 = 16 + 4, 11 = 8 + 2 + 1"),
    "g": dict(taps="3 + 5 (separable)", passes=2, mul=5, ops=14, note="3 = 2 + 1; denominator 48 = 3 x 16: a multiply by a reciprocal, or /64 [1 4 5 4 1]-like weights"),
    "h": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=11, note="vertical 6 = 4 + 2; denominator 8 x 4 = 32: shift"),
    "i": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=13, note="both passes 6 = 4 + 2; denominator 64: shift"),
    "j": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=9, note="as (b); (v + 8) >> 4 instead of (v + 15) >> 4, plus one compare-and-select for a measured cell"),
    "k": dict(taps="3 + 3 (separable)", passes=2, mul=4, ops=11, note="as (c) with rounding to nearest and the measured-cell floor"),
}


def load_captures(folder: Path, limit: int | None):
    files = sorted(glob.glob(str(folder / "cap_*.npz")))
    if limit:
        files = files[:limit]
    if not files:
        raise SystemExit(f"no cap_*.npz in {folder}")
    for f in files:
        d = np.load(f, allow_pickle=True)
        meta = json.loads(str(d["meta_json"]))
        luts = [E.code_mv_lut(meta["channels"][c]["uv_per_lsb_q8"], meta["channels"][c]["zero_code_q8"],
                              meta["channels"][c]["probe_index"]) for c in ("CH1", "CH2")]
        yield (np.clip(np.rint(d["CH1_codes"]), 0, 255).astype(np.int64),
               np.clip(np.rint(d["CH2_codes"]), 0, 255).astype(np.int64), int(round(meta["dt"] * 1e12)), luts[0], luts[1])


def fold(folder: Path, limit: int | None, data_bps: int) -> E.EyeEngine:
    cfg = E.EyeConfig.defaults()
    cfg.data_bps, cfg.phase = data_bps, E.PHASE_DATA
    E.preset_apply(cfg)
    cfg.auto_status = E.AUTO_PRESET | E.AUTO_MEASURING      # the scope's Auto setup measures the levels, centres the mask
    eng = E.EyeEngine(cfg)
    eng.state = E.ST_RUNNING
    for c1, c2, ps, l1, l2 in load_captures(folder, limit):
        eng.add_capture(c1, c2, ps, l1, l2)
    return eng


def kernel_matrix(row) -> np.ndarray | None:
    _lab, _name, v, h, _d = row
    if v is None and h is None:
        return F_WEIGHTS if row[0] == "f" else None
    return np.outer(np.array(v, np.int64), np.array(h, np.int64))


def sigma(row) -> tuple[float, float]:
    """Standard deviation of the kernel's weights along the columns (H) and the rows (V), in cells."""
    k = kernel_matrix(row)
    if k is None:
        return 0.0, 0.0
    w = k / k.sum()
    kh, kw = k.shape
    xs, ys = np.arange(kw) - kw // 2, np.arange(kh) - kh // 2
    return float(np.sqrt((w.sum(0) * xs ** 2).sum())), float(np.sqrt((w.sum(1) * ys ** 2).sum()))


def sig(row) -> str:
    h, v = sigma(row)
    return f"{h:.2f}, {v:.2f}"


def display_counts(m: np.ndarray, row) -> np.ndarray:
    """ceil(m * K / D) with the cells outside the map counting 0 (eye_render's rule for kernel b, the one before fw 0.4.10)."""
    k = kernel_matrix(row)
    if k is None:
        return m.astype(np.int64)
    kh, kw = k.shape
    p = np.pad(m.astype(np.int64), ((kh // 2, kh // 2), (kw // 2, kw // 2)))
    acc = np.zeros(m.shape, np.int64)
    for i in range(kh):
        for j in range(kw):
            acc += k[i, j] * p[i:i + m.shape[0], j:j + m.shape[1]]
    d = row[4]
    assert int(k.sum()) == d, (row[0], int(k.sum()), d)
    if row[0] in ("j", "k"):
        # rounded to nearest: a cell only the faint tail of a sample reaches stays dark; a measured cell is never darker than
        # one count (else a lone hit, 4 / 16 of its own weight, would round to nothing)
        return np.where(m > 0, np.maximum((acc + d // 2) // d, 1), (acc + d // 2) // d)
    return (acc + d - 1) // d


def paint(m: np.ndarray, cnt: np.ndarray, cfg: E.EyeConfig, mask_hits: int, top: int) -> tuple[np.ndarray, np.ndarray]:
    """RGB per cell and the level (0 .. LEVELS) per cell; eye_render's colouring with the counts replaced."""
    pal = E.palette565(cfg.display)
    lv = E.level(cnt, top, cfg.display)
    out = pal[lv]
    inside = E.mask_cells(cfg)
    lit = cnt > 0
    out = np.where(inside & (m > 0) & (mask_hits > 0), E.HIT_565, out)
    out = np.where(inside & ~lit, E.FILL_565, out)
    rgb = E.rgb565_to_rgb(out)
    rgb[~(lit | inside)] = 0
    return rgb, lv


# --- metrics --------------------------------------------------------------------------------------------------------

def rail_pair(profile: np.ndarray) -> tuple[int, int]:
    """The two nearest peaks of a vertical profile (local maxima above 5 % of the highest): the pair a display must keep
    apart. Rows."""
    mx = profile.max()
    pk = [i for i in range(2, len(profile) - 2) if profile[i] >= 0.05 * mx and profile[i] == profile[i - 2:i + 3].max()]
    pk = sorted(set(pk))
    # merge plateaus: peaks closer than 3 rows are one
    merged: list[int] = []
    for i in pk:
        if merged and i - merged[-1] < 3:
            if profile[i] > profile[merged[-1]]:
                merged[-1] = i
            continue
        merged.append(i)
    if len(merged) < 2:
        raise SystemExit("fewer than two rails found in the window")
    gaps = [(merged[i + 1] - merged[i], i) for i in range(len(merged) - 1)]
    _g, i = min(gaps)
    return merged[i], merged[i + 1]


def dark_runs(lv: np.ndarray, x0: int, x1: int) -> np.ndarray:
    """Per column of [x0, x1): the longest vertical run of unlit cells (level 0) that has lit cells above and below it."""
    out = np.zeros(x1 - x0, np.int64)
    for k, x in enumerate(range(x0, x1)):
        col = lv[:, x] > 0
        nz = np.nonzero(col)[0]
        if len(nz) < 2:
            continue
        best = run = 0
        for r in range(nz[0], nz[-1] + 1):
            if col[r]:
                run = 0
            else:
                run += 1
                best = max(best, run)
        out[k] = best
    return out


def metrics(m: np.ndarray, cnt: np.ndarray, lv: np.ndarray, cfg: E.EyeConfig, rows: tuple[int, int], cols: tuple[int, int],
            ref_height: int | None) -> dict:
    r1, r2 = rows
    c0, c1 = cols
    prof = cnt[:, c0:c1].mean(axis=1)
    peak = min(prof[max(r1 - 2, 0):r1 + 3].max(), prof[r2 - 2:r2 + 3].max())
    valley = prof[r1 + 1:r2].min()
    level_prof = E.level(np.rint(prof).astype(np.int64), TOP, cfg.display)
    sat = int((lv == E.LEVELS).sum())
    x0, x1 = E.HALF_COLS, E.HALF_COLS + E.UI_COLS
    runs = dark_runs(lv, x0, x1)
    height = int(runs.max())
    span_mv = cfg.v_max_mv - cfg.v_min_mv
    thr = max(1, (ref_height if ref_height is not None else height) // 2)
    width_cols = int((runs >= thr).sum())
    # blur of the strongest rail: rows at half its peak in the window's mean profile
    pk = int(prof.argmax())
    half_p = prof[pk] / 2
    up = dn = pk
    while up > 0 and prof[up - 1] >= half_p:
        up -= 1
    while dn + 1 < len(prof) and prof[dn + 1] >= half_p:
        dn += 1
    return {
        "rail_fwhm_rows": int(dn - up + 1),
        "rail_rows": [int(r1), int(r2)],
        "peak": float(peak), "valley": float(valley), "peak_valley": float(peak / valley) if valley > 0 else float("inf"),
        "peak_level": int(level_prof[r1 - 2:r1 + 3].max()), "valley_level": int(level_prof[r1 + 1:r2].min()),
        "measured_dark": int(((m > 0) & (cnt == 0)).sum()),
        "saturated_cells": sat, "hot_cells": int((lv >= HOT_LEVEL).sum()), "max_level": int(lv.max()), "lit_cells": int((lv > 0).sum()),
        "open_height_cells": height, "open_height_mv": round(height * span_mv / E.MAP_H),
        "open_width_cols": width_cols, "open_width_pm": round(width_cols * 1000 / E.UI_COLS),
    }


TOP = 0
HOT_LEVEL = 28      # the top four of the 32 steps (white / red end of the heat palette)


def main(argv: list[str] | None = None) -> int:
    global TOP
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--data", type=Path, required=True, help="folder with cap_*.npz")
    ap.add_argument("--out", type=Path, required=True, help="output folder")
    ap.add_argument("--captures", type=int, default=0, help="use the first N captures (0 = all)")
    ap.add_argument("--data-bps", type=int, default=8_000_000)
    ap.add_argument("--crop-rail", default="58,205", help="ROW,COL centre of the rail crop (map cells)")
    ap.add_argument("--crop-edge", default="62,80", help="ROW,COL centre of the edge crop")
    ap.add_argument("--crop-size", default="64,64", help="ROWS,COLS of a crop")
    ap.add_argument("--rail-window", default="0.55,0.75", help="phase window (UI) of the rail profile")
    args = ap.parse_args(argv)
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt

    args.out.mkdir(parents=True, exist_ok=True)
    eng = fold(args.data, args.captures or None, args.data_bps)
    cfg, m = eng.cfg, eng.map
    res = eng.result()
    cfg_glow = E.EyeConfig(**{**cfg.__dict__, "display": cfg.display & ~E.DISP_SHARP})
    TOP = E.norm_top(m, int(m.max()), cfg_glow.display)
    print(f"{eng.captures} captures, {eng.wfm_tested} waveforms, mask hits {eng.mask_hits}, map max {int(m.max())}, "
          f"top {TOP}, Th {cfg.threshold_mv} mV, mask {cfg.mask_vc_mv} +- {cfg.mask_hh_mv} mV")

    w0, w1 = (float(x) for x in args.rail_window.split(","))
    cols = (E.HALF_COLS + int(w0 * E.UI_COLS), E.HALF_COLS + int(w1 * E.UI_COLS))
    rows = rail_pair(m[:, cols[0]:cols[1]].mean(axis=1))
    print("nearest rails: rows", rows, "window columns", cols)

    results, rgbs, cnts = {}, {}, {}
    ref_h = None
    for row in KERNELS:
        lab = row[0]
        cnt = display_counts(m, row)
        if row[0] == "k":
            assert np.array_equal(cnt, E.glow(m)), "kernel k is no longer what canfd_eye.glow paints"
        rgb, lv = paint(m, cnt, cfg_glow, eng.mask_hits, TOP)
        mt = metrics(m, cnt, lv, cfg_glow, rows, cols, ref_h)
        if lab == "a":
            ref_h = mt["open_height_cells"]
            mt = metrics(m, cnt, lv, cfg_glow, rows, cols, ref_h)
        results[lab], rgbs[lab], cnts[lab] = mt, rgb, cnt
    base = results["a"]

    # the sheet: every variant as the scope shows it (2 x 2 pixels per cell), same exposure
    nrows = (len(KERNELS) + 2) // 2
    fig, axs = plt.subplots(nrows, 2, figsize=(14.6, 4.1 * nrows), dpi=100)
    for ax in axs.flat:
        ax.axis("off")
    for ax, row in zip(axs.flat, KERNELS):
        img = np.kron(rgbs[row[0]], np.ones((2, 2, 1), np.uint8))
        ax.imshow(img, interpolation="nearest")
        ax.set_title(f"({row[0]}) {row[1]}", fontsize=10, loc="left")
    last = axs.flat[len(KERNELS)]
    last.axis("off")
    last.text(0, 1, "CAN FD eye, 8 Mb/s, long wire, %d captures\nsame map, same exposure (top %d, log scale);\n"
              "only the display kernel differs.\nmask hits %d, map max %d" % (eng.captures, TOP, eng.mask_hits,
                                                                          int(m.max())), va="top", fontsize=11)
    fig.tight_layout()
    fig.savefig(args.out / "sheet.png")
    plt.close(fig)

    # crops: rail stripes and an edge shoulder, magnified, one column per variant
    ch, cw = (int(x) for x in args.crop_size.split(","))
    centres = {"rail stripes": tuple(int(x) for x in args.crop_rail.split(",")),
               "edge shoulder": tuple(int(x) for x in args.crop_edge.split(","))}
    per = 5
    rr = (len(KERNELS) + per - 1) // per
    fig, axs = plt.subplots(2 * rr, per, figsize=(2.9 * per, 3.1 * 2 * rr), dpi=100, squeeze=False)
    for ax in axs.flat:
        ax.axis("off")
    for r, (title, (cr, cc)) in enumerate(centres.items()):
        r0 = int(np.clip(cr - ch // 2, 0, E.MAP_H - ch))
        c0 = int(np.clip(cc - cw // 2, 0, E.MAP_W - cw))
        for c, row in enumerate(KERNELS):
            ax = axs[r * rr + c // per, c % per]
            ax.axis("on")
            ax.imshow(rgbs[row[0]][r0:r0 + ch, c0:c0 + cw], interpolation="nearest")
            ax.set_xticks([])
            ax.set_yticks([])
            ax.set_title(f"({row[0]}) {title}", fontsize=9, loc="left")
    fig.suptitle("crops of %d x %d map cells (the scope paints each as 2 x 2 px = %d x %d px), same exposure"
                 % (ch, cw, 2 * cw, 2 * ch), fontsize=10)
    fig.tight_layout()
    fig.savefig(args.out / "crops.png")
    plt.close(fig)

    # vertical profile plot over the rails (counts as displayed), same window
    fig, ax = plt.subplots(figsize=(12, 4.2), dpi=100)
    for row in KERNELS:
        ax.plot(cnts[row[0]][:, cols[0]:cols[1]].mean(axis=1), label=f"({row[0]})", lw=1.2)
    ax.axvline(rows[0], color="k", lw=.5, ls=":")
    ax.axvline(rows[1], color="k", lw=.5, ls=":")
    ax.set_yscale("log")
    ax.set_xlabel("map row (voltage; row 0 = %d mV)" % cfg.v_max_mv)
    ax.set_ylabel("displayed count, mean over phase %.2f .. %.2f UI" % (w0, w1))
    ax.legend(ncol=11)
    ax.set_xlim(rows[0] - 25, rows[1] + 25)
    fig.tight_layout()
    fig.savefig(args.out / "profile.png")
    plt.close(fig)

    # tables
    span = cfg.v_max_mv - cfg.v_min_mv
    lines = ["| kernel | peak / valley (counts) | peak level / valley level | max level, cells at level 32, cells >= 28 | "
             "open height (cells, mV) | open width (cols, pm) | lit cells (measured cells dark) | rail FWHM (rows) | "
             "sigma H, V (cells) |", "|---|---|---|---|---|---|---|---|---|"]
    for row in KERNELS:
        t = results[row[0]]
        pv = "inf" if t["peak_valley"] == float("inf") else f"{t['peak_valley']:.1f}"
        d_h = 100 * (t["open_height_cells"] - base["open_height_cells"]) / max(base["open_height_cells"], 1)
        d_w = 100 * (t["open_width_cols"] - base["open_width_cols"]) / max(base["open_width_cols"], 1)
        d_l = 100 * (t["lit_cells"] - base["lit_cells"]) / max(base["lit_cells"], 1)
        lines.append(f"| ({row[0]}) {row[1]} | {pv} | {t['peak_level']} / {t['valley_level']} | {t['max_level']}, "
                     f"{t['saturated_cells']}, {t['hot_cells']} | {t['open_height_cells']}, {t['open_height_mv']} mV ({d_h:+.0f} %) | "
                     f"{t['open_width_cols']}, {t['open_width_pm']} pm ({d_w:+.0f} %) | {t['lit_cells']} ({d_l:+.0f} %; {t['measured_dark']}) | "
                     f"{t['rail_fwhm_rows']} | {sig(row)} |")
    cost = ["| kernel | taps (V + H) | passes | multiplies / cell (folded) | shift-add ops / cell (est.) | note |",
            "|---|---|---|---|---|---|"]
    for row in KERNELS:
        c = COST[row[0]]
        cost.append(f"| ({row[0]}) | {c['taps']} | {c['passes']} | {c['mul']} | {c['ops']} | {c['note']} |")
    head = (f"Rails: rows {rows[0]} and {rows[1]} (the two nearest rails in the phase window {w0:.2f} .. {w1:.2f} UI, "
            f"{(rows[1] - rows[0]) * span / E.MAP_H:.0f} mV apart); exposure top {TOP}; map {E.MAP_W} x {E.MAP_H} cells, "
            f"{span / E.MAP_H:.1f} mV per cell, {1000 / E.UI_COLS:.2f} pm per column.\n")
    (args.out / "metrics.md").write_text(head + "\n" + "\n".join(lines) + "\n\n" + "\n".join(cost) + "\n")
    (args.out / "metrics.json").write_text(json.dumps({"captures": eng.captures, "top": TOP, "rows": list(rows),
                                                       "columns": list(cols), "kernels": {k: v for k, v in results.items()}},
                                                      indent=1))
    print("\n".join(lines))
    print("\n".join(cost))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
