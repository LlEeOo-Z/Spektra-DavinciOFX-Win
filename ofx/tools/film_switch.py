"""Prepare a common input and measure the colour change from film A to film B."""

import argparse
import hashlib
import json
from pathlib import Path

import numpy as np
import OpenEXR
from PIL import Image
import tifffile


ROOT = Path(__file__).resolve().parents[2]
ICC = ROOT / "engine/resources/io/sRGB.icc"
TILE = 80
COLUMNS = 6
PATCHES = [
    ("gray_-6", (0.18 / 64,) * 3), ("gray_-4", (0.18 / 16,) * 3),
    ("gray_-2", (0.045,) * 3), ("gray_-1", (0.09,) * 3),
    ("gray_0", (0.18,) * 3), ("gray_+1", (0.36,) * 3),
    ("gray_+2", (0.72,) * 3), ("white", (0.99,) * 3),
    ("light_skin", (0.49, 0.24, 0.16)), ("dark_skin", (0.17, 0.08, 0.045)),
    ("foliage", (0.055, 0.16, 0.025)), ("leaf_shadow", (0.015, 0.037, 0.008)),
    ("sky", (0.15, 0.33, 0.63)), ("saturated_red", (0.8, 0.025, 0.017)),
    ("saturated_green", (0.022, 0.58, 0.028)), ("saturated_blue", (0.022, 0.044, 0.72)),
    ("yellow", (0.82, 0.65, 0.028)), ("cyan", (0.025, 0.58, 0.64)),
    ("magenta", (0.66, 0.04, 0.51)), ("warm_highlight", (0.98, 0.72, 0.45)),
    ("cool_highlight", (0.58, 0.79, 0.99)), ("red_shadow", (0.032, 0.009, 0.007)),
    ("blue_shadow", (0.01, 0.015, 0.05)), ("orange", (0.61, 0.21, 0.018)),
]

RGB709_XYZ = np.array([
    [0.4123907993, 0.3575843394, 0.1804807884],
    [0.2126390059, 0.7151686788, 0.0721923154],
    [0.0193308187, 0.1191947798, 0.9505321522],
])
RGB2020_XYZ = np.array([
    [0.6369580483, 0.1446169036, 0.1688809752],
    [0.2627002120, 0.6779980715, 0.0593017165],
    [0.0, 0.0280726930, 1.0609850577],
])
TO_2020 = np.linalg.solve(RGB2020_XYZ, RGB709_XYZ)
TO_709 = np.linalg.solve(RGB709_XYZ, RGB2020_XYZ)


def decode_srgb(rgb):
    return np.where(rgb <= 0.04045, rgb / 12.92, ((np.maximum(rgb, 0) + 0.055) / 1.055) ** 2.4)


def encode_srgb(rgb):
    rgb = np.clip(rgb, 0, 1)
    return np.where(rgb <= 0.0031308, rgb * 12.92, 1.055 * rgb ** (1 / 2.4) - 0.055)


def write_exr(path, rgb):
    rgba = np.ones((*rgb.shape[:2], 4), dtype=np.float32)
    rgba[:, :, :3] = rgb
    with OpenEXR.File({"compression": OpenEXR.ZIP_COMPRESSION}, {"RGBA": rgba}) as frame:
        frame.write(str(path))


def prepare(output, photo):
    patches = np.array([rgb for _, rgb in PATCHES]).reshape(-1, COLUMNS, 3)
    chart = np.repeat(np.repeat(patches, TILE, axis=0), TILE, axis=1)
    output.mkdir(parents=True, exist_ok=True)
    inputs = {"chart": chart}
    if photo:
        with Image.open(photo) as image:
            inputs["photo"] = decode_srgb(np.asarray(image.convert("RGB"), dtype=np.float64) / 255)
    manifest = {"inputs": {}, "chart_patches": [
        {"name": name, "linear_srgb": value, "row": i // COLUMNS, "column": i % COLUMNS}
        for i, (name, value) in enumerate(PATCHES)
    ]}
    for name, linear709 in inputs.items():
        srgb_codes = (encode_srgb(linear709) * 65535).round().astype(np.uint16)
        desktop = output / f"{name}_srgb.tif"
        tifffile.imwrite(desktop, srgb_codes, photometric="rgb", iccprofile=ICC.read_bytes(), metadata=None)
        # Derive the Resolve inputs from the exact codes handed to the desktop.
        linear709 = decode_srgb(srgb_codes.astype(np.float64) / 65535)
        linear2020 = linear709 @ TO_2020.T
        # A trailing digit would make Fusion group these as sparse sequences.
        ofx = output / f"{name}_rec2020_linear.exr"
        legacy = output / f"{name}_rec709_linear.exr"
        write_exr(ofx, linear2020)
        write_exr(legacy, linear709)
        manifest["inputs"][name] = {
            "size": list(srgb_codes.shape[:2][::-1]),
            "sha256": {path.name: hashlib.sha256(path.read_bytes()).hexdigest()
                       for path in (desktop, ofx, legacy)},
        }
    if photo:
        manifest["photo_source_sha256"] = hashlib.sha256(photo.read_bytes()).hexdigest()
    (output / "inputs.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


def read_frame(path, space, *, require_float32=False):
    if path.suffix.lower() == ".exr":
        with OpenEXR.File(str(path)) as frame:
            groups = frame.channels()
            rgb = next((groups[key].pixels[:, :, :3] for key in ("RGBA", "RGB") if key in groups), None)
            if rgb is None:
                rgb = np.stack([groups[key].pixels for key in "RGB"], axis=-1)
    elif path.suffix.lower() in {".tif", ".tiff"}:
        rgb = tifffile.imread(path)
    else:
        raise ValueError(f"{path}: use EXR or TIFF to preserve output precision")
    if rgb.ndim != 3 or rgb.shape[-1] not in (3, 4):
        raise ValueError(f"{path}: RGB image required")
    if require_float32 and rgb.dtype != np.float32:
        raise ValueError(f"{path}: RGB float32 required, got {rgb.dtype}")
    code_max = np.iinfo(rgb.dtype).max if np.issubdtype(rgb.dtype, np.unsignedinteger) else 1
    rgb = rgb[:, :, :3].astype(np.float64) / code_max
    if not np.isfinite(rgb).all():
        raise ValueError(f"{path}: non-finite output")
    if space == "linear2020":
        return rgb
    return (decode_srgb(rgb) if space == "srgb" else rgb) @ TO_2020.T


def lab(rgb):
    xyz = rgb @ RGB2020_XYZ.T / RGB2020_XYZ.sum(axis=1)
    d = 6 / 29
    x, y, z = np.moveaxis(np.where(xyz > d**3, np.cbrt(xyz), xyz / (3 * d**2) + 4 / 29), -1, 0)
    return np.stack((116 * y - 16, 500 * (x - y), 200 * (y - z)), axis=-1)


def patch_samples(rgb, regions):
    if regions is None:
        expected_shape = (len(PATCHES) // COLUMNS * TILE, COLUMNS * TILE)
        if rgb.shape[:2] != expected_shape:
            raise ValueError(f"Expected chart dimensions {expected_shape[::-1]}, got {rgb.shape[:2][::-1]}")
        regions = {
            name: (i % COLUMNS * TILE + TILE // 4, i // COLUMNS * TILE + TILE // 4, TILE // 2, TILE // 2)
            for i, (name, _) in enumerate(PATCHES)
        }
    samples = {}
    for name, (x, y, width, height) in regions.items():
        if min(x, y) < 0 or min(width, height) < 1 or x + width > rgb.shape[1] or y + height > rgb.shape[0]:
            raise ValueError(f"{name}: sampling region is outside the frame")
        samples[name] = np.median(rgb[y:y + height, x:x + width], axis=(0, 1))
    return samples


def changes(a, b, regions):
    if a.shape != b.shape:
        raise ValueError("Film A and B must have the same dimensions")
    lab_a, lab_b = lab(a), lab(b)
    delta_e = np.linalg.norm(lab_b - lab_a, axis=-1)
    samples_a, samples_b = patch_samples(lab_a, regions), patch_samples(lab_b, regions)
    patches = {}
    for name, first in samples_a.items():
        second = samples_b[name]
        delta = second - first
        c_a, c_b = (np.linalg.norm(value[1:]) for value in (first, second))
        h_a, h_b = (np.degrees(np.arctan2(value[2], value[1])) for value in (first, second))
        patches[name] = {
            "a_lab": first.tolist(), "b_lab": second.tolist(), "delta_lab": delta.tolist(),
            "delta_e76": float(np.linalg.norm(delta)), "delta_chroma": float(c_b - c_a),
            "delta_hue_degrees": float((h_b - h_a + 180) % 360 - 180) if min(c_a, c_b) >= 2 else None,
        }
    return {"median_delta_e76": float(np.median(delta_e)),
            "p95_delta_e76": float(np.percentile(delta_e, 95)), "patches": patches}


def display(rgb):
    # Apply the same sRGB gamut clipping and transfer, with no tone mapping,
    # to all four images. Convert back to Rec.2020 for Lab measurements.
    linear709 = np.clip(rgb @ TO_709.T, 0, 1)
    encoded = encode_srgb(linear709)
    return encoded, decode_srgb(encoded) @ TO_2020.T


def compare(args):
    a, b = (read_frame(path, args.space) for path in (args.a, args.b))
    if a.shape != b.shape:
        raise ValueError("Film A and B must have the same dimensions")
    if args.negative_control:
        b = a + (b - a) * 0.25
    regions = json.loads(args.regions.read_text(encoding="utf-8")) if args.regions else None
    display_a, viewed_a = display(a)
    display_b, viewed_b = display(b)
    result = {"linear": changes(a, b, regions), "srgb_display": changes(viewed_a, viewed_b, regions)}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    if args.preview:
        strip = np.concatenate((display_a, display_b), axis=1)
        Image.fromarray((strip * 255).round().astype(np.uint8)).save(args.preview)


def check(result, reference, mode):
    """Reject flat or reversed film changes against the measured desktop pair."""
    measured = result["srgb_display"]
    expected = reference["pairs"][mode]["srgb_display"]
    rules = reference["criteria"]
    minimum_ratio = rules["minimum_ratio"]
    minimum_cosine = rules["minimum_cosine"]
    failures = []
    if measured["median_delta_e76"] < expected["median_delta_e76"] * minimum_ratio:
        failures.append("Whole-chart median A/B difference shrank")
    for name in rules["patches"]:
        a = np.array(expected["patches"][name]["delta_lab"])
        b = np.array(measured["patches"][name]["delta_lab"])
        ref_norm, test_norm = np.linalg.norm(a), np.linalg.norm(b)
        if ref_norm < rules["weak_delta_threshold"]:
            if np.linalg.norm(a - b) > rules["weak_delta_max_error"]:
                failures.append(f"{name}: weak reference delta drifted by {np.linalg.norm(a-b):.2f} Lab")
            continue
        if test_norm < ref_norm * minimum_ratio:
            failures.append(f"{name}: only {test_norm / ref_norm:.0%} of the reference A/B magnitude")
        if test_norm and np.dot(a, b) / (ref_norm * test_norm) < minimum_cosine:
            failures.append(f"{name}: A/B direction changed")
    return failures


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    make = commands.add_parser("prepare")
    make.add_argument("output", type=Path)
    make.add_argument("--photo", type=Path, help="Optional source photo with sRGB encoding")
    measure = commands.add_parser("compare")
    measure.add_argument("a", type=Path)
    measure.add_argument("b", type=Path)
    measure.add_argument("--space", choices=("linear2020", "linear709", "srgb"), required=True)
    measure.add_argument("--regions", type=Path, help="Optional photo regions as name -> [x, y, width, height]")
    measure.add_argument("--output", type=Path, required=True)
    measure.add_argument("--preview", type=Path)
    measure.add_argument("--negative-control", action="store_true", help="Retain only 25%% of the linear A/B change")
    gate = commands.add_parser("check")
    gate.add_argument("result", type=Path)
    gate.add_argument("reference", type=Path)
    gate.add_argument("--mode", required=True, choices=("fixed", "matched"))
    args = parser.parse_args()
    if args.command == "prepare":
        prepare(args.output, args.photo)
    elif args.command == "compare":
        compare(args)
    else:
        measurement = json.loads(args.result.read_text(encoding="utf-8"))
        reference = json.loads(args.reference.read_text(encoding="utf-8"))
        failures = check(measurement, reference, args.mode)
        if failures:
            for failure in failures:
                print(f"FAIL {failure}")
            raise SystemExit(1)
        print(f"PASS {args.mode}: chart median and {len(reference['criteria']['patches'])} reference patches")


if __name__ == "__main__":
    main()
