"""Resolve exposure & DWG/DI regression fixtures. No camera footage is bundled."""
import argparse
import json
from pathlib import Path

import numpy as np


# BMD DaVinci Wide Gamut Intermediate v1.1 p.3. Use the published inverse
# independently of the renderer (which derives the inverse numerically).
TO_DWG = np.array([[1.51667204, -0.28147805, -0.14696363],
                   [-0.46491710, 1.25142378, 0.17488461],
                   [0.06484905, 0.10913934, 0.76141462]])
TO_XYZ = np.array([[0.70062239, 0.14877482, 0.10105872],
                   [0.27411851, 0.87363190, -0.14775041],
                   [-0.09896291, -0.13789533, 1.32591599]])
REC2020 = np.array([[0.6369580483, 0.1446169036, 0.1688809752],
                    [0.2627002120, 0.6779980715, 0.0593017165],
                    [0.0, 0.0280726930, 1.0609850577]])
STOPS = np.arange(-10, 10)


def to_di(linear):
    x = np.asarray(linear, dtype=np.float64)
    return np.where(x <= 0.00262409, x * 10.44426855,
                    (np.log2(np.maximum(x, 0) + 0.0075) + 7) * 0.07329248)


def from_di(encoded):
    x = np.asarray(encoded, dtype=np.float64)
    return np.where(x <= 0.02740668, x / 10.44426855,
                    np.exp2(x / 0.07329248 - 7) - 0.0075)


def encode(rgb):
    return to_di(rgb @ (TO_DWG @ REC2020).T)


def decode(rgb):
    return from_di(rgb) @ np.linalg.solve(REC2020, TO_XYZ).T


def charts():
    # 48-pixel steps. Sample only the centres, away from any spatial filters.
    ramp = np.repeat(0.18 * np.exp2(STOPS), 48)
    yield "stops", np.broadcast_to(ramp[None, :, None], (540, 960, 3))
    primaries = np.array([[1,0,0], [0,1,0], [0,0,1], [1,1,0], [0,1,1], [1,0,1],
                          [0.64,0.31,0.18], [0.04,0.15,0.8], [0.0,0.0,0.0], [-0.02,0.01,0.13]])
    patches = np.outer([0.05, 0.18, 0.5, 1, 2, 8], primaries).reshape(6, 10, 3)
    yield "patches", np.repeat(np.repeat(patches, 90, axis=0), 96, axis=1)
    for name, level in [("dark", 0.01), ("bright", 0.95), ("grey", 0.18)]:
        pixels = np.full((540, 960, 3), level)
        pixels[194:346, 368:592] = 0.18
        yield name, pixels


def read(path):
    import OpenEXR
    pixels = OpenEXR.File(str(path)).channels()["RGB"].pixels
    if pixels.dtype != np.float32 or pixels.ndim != 3 or pixels.shape[2] != 3 or not np.isfinite(pixels).all():
        raise ValueError(f"Expected finite RGB float32 in {path}")
    return pixels


def prepare(dest, shots):
    import OpenEXR
    inputs = list(charts())
    for path in shots:
        source = read(path)
        h, w, _ = source.shape
        if h % 540 or w % 960 or h // 540 != w // 960:
            raise ValueError("Shot must be a 960x540 or integer multiple Rec.2020 Linear RGB float EXR")
        inputs.append((path.parent.name, source.reshape(540, h//540, 960, w//960, 3).mean(axis=(1,3))))
    dest.mkdir(parents=True, exist_ok=False)
    for folder in ("linear", "intermediate"):
        (dest / folder).mkdir()
    for i, (_, pixels) in enumerate(inputs):
        pixels = np.ascontiguousarray(pixels, np.float32)
        for name, data in (("linear", pixels), ("intermediate", encode(pixels))):
            out = dest / name / f"chart{i:04d}.exr"
            OpenEXR.File({}, {"RGB": np.ascontiguousarray(data, np.float32)}).write(str(out))
    (dest / "frames.json").write_text(json.dumps([name for name, _ in inputs], indent=2) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    parser.add_argument("shots", type=Path, nargs="*")
    args = parser.parse_args()
    prepare(args.directory, args.shots)
