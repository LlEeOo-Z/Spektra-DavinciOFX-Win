"""Check two Resolve 0.22 colour-chart captures against the desktop reference."""

import argparse
import hashlib
import json
from pathlib import Path

import numpy as np

from film_switch import changes, check, display, read_frame
from film_switch_resolve import CASES


PRINT_LABELS = {
    "fixed-A": "Kodak Portra Endura",
    "fixed-B": "Kodak Portra Endura",
    "matched-A": "Fujifilm Crystal Archive Type II",
    "matched-B": "Kodak 2383",
}


def read_capture(directory, chart, scan_gamut, reference):
    manifest = json.loads((directory / "manifest.json").read_text(encoding="utf-8"))
    if not manifest.get("resolve_version") or manifest["color_science_mode"] != "davinciYRGB":
        raise ValueError(f"{directory}: uncontrolled project colour management")

    frames = {}
    for name, stocks in CASES.items():
        job = manifest["jobs"][name]
        file = job["file"]
        if Path(file).name != file or Path(file).suffix.lower() != ".exr":
            raise ValueError(f"{directory}: {name} must name a single EXR in this directory")
        if job["status"]["JobStatus"] != "Complete":
            raise ValueError(f"{directory}: {name} did not complete")
        frames[name] = read_frame(directory / file, "linear2020", require_float32=True)
        if frames[name].shape != chart.shape:
            raise ValueError(f"{directory}: {name} dimensions differ from the chart")
        if stocks is None:
            continue
        expected = {
            "working_color_space": 0, "output_precision": 1, "scan_gamut": scan_gamut,
            "film_stock": stocks[0], "print_stock": stocks[1],
            "auto_exposure": 0, "exposure_locked": 0, "exposure_compensation_ev": 0,
            "print_exposure": 1, "y_filter_shift": 0, "m_filter_shift": 0, "halation_active": 0,
        }
        if job["controls"] != expected or job["actual_print_material"] != PRINT_LABELS[name]:
            raise ValueError(f"{directory}: {name} OFX controls or actual print do not match the reference setup")

    bypass_error = float(np.max(np.abs(frames["bypass"] - chart)))
    if bypass_error != 0:
        raise ValueError(f"{directory}: bypass changed the input by up to {bypass_error:.8g}; verify the colour pipeline")

    pairs = {}
    for mode in ("fixed", "matched"):
        a, b = frames[f"{mode}-A"], frames[f"{mode}-B"]
        pairs[mode] = {"linear": changes(a, b, None),
                       "srgb_display": changes(display(a)[1], display(b)[1], None)}
        pairs[mode]["gate_failures"] = check(pairs[mode], reference, mode)
    return {"resolve_version": manifest["resolve_version"], "bypass_max_error": bypass_error, "pairs": pairs}


def report(chart_path, working, desktop_srgb, reference):
    digest = hashlib.sha256(chart_path.read_bytes()).hexdigest()
    if digest != reference["desktop"]["input"]["sha256"]["chart_rec2020_linear.exr"]:
        raise ValueError("Use the original Rec.2020 Linear EXR from the reference ZIP")
    chart = read_frame(chart_path, "linear2020", require_float32=True)
    results = {"working": read_capture(working, chart, 0, reference),
               "desktop_srgb": read_capture(desktop_srgb, chart, 1, reference)}
    if results["working"]["resolve_version"] != results["desktop_srgb"]["resolve_version"]:
        raise ValueError("The two scan modes must use the same Resolve version")
    baseline = results["working"]["pairs"]["fixed"]["gate_failures"]
    expected = ("A/B magnitude", "A/B direction changed")
    blue = []
    unexpected = list(results["working"]["pairs"]["matched"]["gate_failures"])
    for message in baseline:
        if message.startswith("saturated_blue:") and any(key in message for key in expected):
            blue.append(message)
        else:
            unexpected.append(message)
    reproduced = {key for key in expected if any(key in message for message in blue)} == set(expected)
    scan_passed = all(not data["gate_failures"] for data in results["desktop_srgb"]["pairs"].values())
    return {
        "chart_sha256": digest, "desktop_reference": reference["desktop"],
        "known_working_blue_gap_reproduced": reproduced,
        "unexpected_working_failures": unexpected,
        "desktop_srgb_chart_gate_passed": scan_passed,
        "captures": results,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("chart", type=Path)
    parser.add_argument("working_capture", type=Path)
    parser.add_argument("desktop_srgb_capture", type=Path)
    parser.add_argument("reference", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    try:
        reference = json.loads(args.reference.read_text(encoding="utf-8"))
        result = report(args.chart, args.working_capture, args.desktop_srgb_capture, reference)
        with args.output.open("x", encoding="utf-8") as stream:
            json.dump(result, stream, indent=2, allow_nan=False)
            stream.write("\n")
    except (OSError, ValueError, KeyError) as error:
        parser.exit(2, f"Capture incomplete or invalid: {error}\n")
    print(f"Known Follow Working Space blue gap reproduced: {result['known_working_blue_gap_reproduced']}")
    print(f"Match Desktop sRGB chart gate passed: {result['desktop_srgb_chart_gate_passed']}")
    if result["unexpected_working_failures"]:
        print(f"Unexpected Follow Working Space failures: {result['unexpected_working_failures']}")
    return int(not result["desktop_srgb_chart_gate_passed"] or bool(result["unexpected_working_failures"]))


if __name__ == "__main__":
    raise SystemExit(main())
