# export_print_luts.py -- export SpektraLab's baked print-preview LUTs to
# DaVinci Resolve-ready .cube files, plus a synthetic demo negative so the
# LUT can be evaluated inside Resolve without the full engine.
#
# Source data (read-only):
#   engine/resources/print_luts.json            -- index: stock -> pairing metadata
#   engine/resources/spektrafilm_constants.bin  -- blob with print_lut/<stock>
#                                                  and print_lut_axes/<stock>
#
# Semantics (from engine/src/shaders/util.metal spk_lut3d_trilinear and
# engine/src/core/print_lut.cpp):
#   input : negative CMY density (channel 0=C, 1=M, 2=Y), engine order
#   index : n = clamp((d - lo) * inv_span, 0, 1) -- axes are uniformly spaced
#   table : (S,S,S,3) row-major, index ((i*S + j)*S + k)*3 + ch
#           i <- C density, j <- M density, k <- Y density
#   output: Display P3, CCTF encoded, 0..1
#
# .cube mapping: Resolve reads red fastest, then green, then blue. We map
# C->R index, M->G index, Y->B index, and write DOMAIN_MIN/DOMAIN_MAX from
# the density axes so the host normalizes exactly like the engine kernel.

import json
import struct
import sys
from pathlib import Path

import numpy as np
from PIL import Image

ROOT = Path(__file__).resolve().parent.parent
RESOURCES = ROOT / "engine" / "resources"
BLOB = RESOURCES / "spektrafilm_constants.bin"
INDEX = RESOURCES / "print_luts.json"
OUT_DIR = ROOT / "resolve" / "cube"

DTYPES = {0: np.float64, 1: np.float32}


def read_blob(path):
    """Parse the SPKR blob: header + fixed-size directory entries."""
    data = path.read_bytes()
    if data[:4] != b"SPKR":
        sys.exit(f"{path}: not a spektrafilm resource blob")
    version, count = struct.unpack_from("<II", data, 4)
    if version != 1:
        sys.exit(f"{path}: blob version {version}, this exporter reads 1")
    entries = {}
    entry_size = 104  # name[64] + 6*u32 + 2*u64, see blob.cpp kEntrySize
    for i in range(count):
        base = 16 + i * entry_size
        name = data[base : base + 64].split(b"\0", 1)[0].decode()
        dtype, ndim = struct.unpack_from("<II", data, base + 64)
        dims = struct.unpack_from("<4I", data, base + 72)
        offset, nbytes = struct.unpack_from("<QQ", data, base + 88)
        entries[name] = (dtype, ndim, dims, offset, nbytes)
    return data, entries


def blob_array(data, entries, name):
    dtype, ndim, dims, offset, nbytes = entries[name]
    shape = tuple(d for d in dims[:ndim])
    n = int(np.prod(shape)) if ndim else 0
    if dtype not in DTYPES or n == 0:
        sys.exit(f"{name}: unsupported dtype tag {dtype}")
    a = np.frombuffer(data, dtype=DTYPES[dtype], count=n, offset=offset).reshape(shape)
    return np.array(a, dtype=np.float64)  # owned copy, widened


def export_cube(stock, table, axes):
    """Write one .cube. Returns (lo, hi) per channel for the report."""
    s = table.shape[0]
    lo = axes[:, 0].copy()
    hi = axes[:, -1].copy()

    # The kernel is only exact for uniform axes (bake checks this; re-check).
    for c in range(3):
        step = (hi[c] - lo[c]) / (s - 1)
        if not np.allclose(np.diff(axes[c]), step, rtol=0, atol=1e-6):
            sys.exit(f"{stock}: axis {c} is not uniformly spaced; cannot export as .cube")

    vals = table.reshape(-1, 3)
    # The bake carries small negative encoded values at the low-M corner
    # (extrapolated gamut edge); the engine interpolates them raw, any
    # display chain clamps at 0. Clamp here so the .cube is well-formed.
    n_neg = int((vals < -1e-6).any(axis=-1).sum())
    table = np.clip(table, 0.0, 1.0)

    lines = [
        "# SpektraLab print-preview LUT export (resolve/export_print_luts.py)",
        f"# input : negative CMY density, engine channel order (R=C, G=M, B=Y)",
        f"# output: Display P3, CCTF encoded",
        f"# pairing: paired_film from print_luts.json; spatial effects (glare,",
        f"#   contrast mask) and the whole shoot side are NOT in this table.",
        f"# {n_neg} corner cells had negative encoded values (gamut-edge",
        f"#   extrapolation in the bake); clamped to 0 for a well-formed cube.",
        f'TITLE "{stock}"',
        f"LUT_3D_SIZE {s}",
        "DOMAIN_MIN {:.8f} {:.8f} {:.8f}".format(*lo),
        "DOMAIN_MAX {:.8f} {:.8f} {:.8f}".format(*hi),
    ]
    # cube order: red (C=i) fastest, then green (M=j), then blue (Y=k).
    out = []
    for k in range(s):        # Y = blue index, slowest
        for j in range(s):    # M = green index
            for i in range(s):  # C = red index, fastest
                r, g, b = table[i, j, k]
                out.append(f"{r:.8f} {g:.8f} {b:.8f}")
    text = "\n".join(lines) + "\n" + "\n".join(out) + "\n"
    path = OUT_DIR / f"{stock}.cube"
    path.write_text(text, encoding="ascii")
    return lo, hi, len(out)


def trilinear_apply(density, table, lo, inv_span):
    """Reference trilinear lookup, mirrors spk_lut3d_trilinear (for previews)."""
    s = table.shape[0]
    fS = s - 1
    c = np.clip((density - lo) * inv_span, 0.0, 1.0) * fS
    i0 = np.floor(c).astype(int)
    f = c - i0
    i1 = np.minimum(i0 + 1, s - 1)

    def corner(ii, jj, kk, ch):
        return table[ii, jj, kk, ch]

    out = np.empty_like(density)
    for ch in range(3):
        acc = np.zeros(density.shape[:-1])
        for w0, ii in ((1.0 - f[..., 0], i0[..., 0]), (f[..., 0], i1[..., 0])):
            for w1, jj in ((1.0 - f[..., 1], i0[..., 1]), (f[..., 1], i1[..., 1])):
                for w2, kk in ((1.0 - f[..., 2], i0[..., 2]), (f[..., 2], i1[..., 2])):
                    acc += w0 * w1 * w2 * table[ii, jj, kk, ch]
        out[..., ch] = acc
    return out


def srgb_decode(x):
    x = np.asarray(x, dtype=np.float64)
    return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)


def make_demo_negative(lo, hi, size=512):
    """A synthetic scene, inverted into approximate CMY negative densities.

    This is only a visualization aid: real negatives come from the engine
    (Hanatos -> D-logE). Film dye density grows with scene exposure, and the
    film's red-sensitive layer forms cyan dye, so per channel:
        C density ~ scene R,  M ~ scene G,  Y ~ scene B
    (bright scene -> heavy negative -> dark print, and back to a bright print).
    """
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float64) / (size - 1)

    # scene: sky (top), land (bottom), colour patches, grey ramp
    scene = np.zeros((size, size, 3))
    sky_top, sky_bot = np.array([0.35, 0.55, 0.85]), np.array([0.95, 0.75, 0.55])
    land_a, land_b = np.array([0.25, 0.18, 0.10]), np.array([0.65, 0.50, 0.30])
    half = size // 2
    for ch in range(3):
        scene[:half, :, ch] = sky_top[ch] + (sky_bot[ch] - sky_top[ch]) * yy[:half] * 2
        scene[half:, :, ch] = land_a[ch] + (land_b[ch] - land_a[ch]) * (yy[half:] * 2 - 1)
    patch_cols = np.array(
        [[0.85, 0.20, 0.15], [0.95, 0.60, 0.10], [0.90, 0.85, 0.15],
         [0.20, 0.65, 0.25], [0.15, 0.35, 0.70], [0.45, 0.25, 0.60],
         [0.90, 0.90, 0.90], [0.15, 0.15, 0.15]])
    pw = size // len(patch_cols)
    for i, col in enumerate(patch_cols):
        scene[half - pw:half, i * pw:(i + 1) * pw] = col
    ramp = np.linspace(0.02, 0.98, size)
    for i in range(3):
        scene[half + pw:half + 2 * pw, :, i] = ramp[None, :]

    # Map the scene's encoded value across ~92% of the density axis so the
    # demo print lands mid-scale (a real engine negative has its own absolute
    # placement from the D-logE curves and print-exposure normalisation).
    v = scene
    span = hi - lo
    neg = lo[None, None, :] + v * span[None, None, :] * 0.92
    return np.clip(neg, lo, hi), scene


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    data, entries = read_blob(BLOB)
    index = json.loads(INDEX.read_text(encoding="utf-8"))

    report = []
    axes_cache = {}
    for stock in sorted(index):
        meta = index[stock]
        s = meta["lut_size"]
        table = blob_array(data, entries, f"print_lut/{stock}")
        axes = blob_array(data, entries, f"print_lut_axes/{stock}")
        if table.shape != (s, s, s, 3) or axes.shape != (3, s):
            sys.exit(f"{stock}: unexpected shapes {table.shape} / {axes.shape}")
        lo, hi, nlines = export_cube(stock, table, axes)
        axes_cache[stock] = (table, lo, 1.0 / (hi - lo))
        report.append(
            f"  {stock:34s} size={s} domain C[{lo[0]:.4f},{hi[0]:.4f}] "
            f"M[{lo[1]:.4f},{hi[1]:.4f}] Y[{lo[2]:.4f},{hi[2]:.4f}] "
            f"paired={meta['paired_film']} declared={meta['declared_pairing']}")

    # Demo negative + engine-style preview, using the declared-default stock.
    stock = "kodak_portra_endura"
    table, lo, inv_span = axes_cache[stock]
    neg, scene = make_demo_negative(lo, hi := lo + 1.0 / inv_span)

    import tifffile
    tifffile.imwrite(str(ROOT / "resolve" / "demo_negative_CMY_density.tif"),
                     neg.astype(np.float32))

    preview = trilinear_apply(neg, table, lo, inv_span)
    Image.fromarray((np.clip(preview, 0, 1) * 255).astype(np.uint8)).save(
        ROOT / "resolve" / "demo_preview_expected.png")
    Image.fromarray((scene * 255).astype(np.uint8)).save(
        ROOT / "resolve" / "demo_scene_reference.png")

    print("exported .cube files ->", OUT_DIR)
    print("\n".join(report))
    print(f"\ndemo negative (CMY density, {neg.shape}) + expected preview written to resolve/")
    print("note: demo 'scene reference' is the synthetic scene, NOT an engine render.")


if __name__ == "__main__":
    main()
