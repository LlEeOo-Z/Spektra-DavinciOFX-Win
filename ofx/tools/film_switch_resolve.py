"""Export one frame per film and pairing from a fresh Resolve test project."""

import argparse
from datetime import datetime
import json
from pathlib import Path
import time


OFX_ID = "ofx.com.spektralab.ofx.film"
CASES = {
    "bypass": None,
    "fixed-A": (1, 5), "fixed-B": (15, 5),
    "matched-A": (1, 8), "matched-B": (15, 8),
}


def queue(resolve, project, timeline, width, height, output, name, working_space, stocks,
          scan_gamut=None, output_precision=1):
    comp = timeline.GetItemListInTrack("video", 1)[0].GetFusionCompByIndex(1)
    source = comp.FindTool("MediaIn1")
    effect = comp.FindToolByID(OFX_ID)
    controls = {}
    if stocks is not None:
        controls = {
            "working_color_space": working_space, "output_precision": output_precision,
            "film_stock": stocks[0], "print_stock": stocks[1],
            "auto_exposure": 0, "exposure_locked": 0, "exposure_compensation_ev": 0,
            "print_exposure": 1, "y_filter_shift": 0, "m_filter_shift": 0, "halation_active": 0,
        }
        if scan_gamut is not None:
            controls["scan_gamut"] = scan_gamut
        for key, value in controls.items():
            effect.SetInput(key, value, 0)
        applied = {key: effect.GetInput(key, 0) for key in controls}
        if applied != controls:
            raise RuntimeError(f"Resolve did not apply every OFX parameter: {applied}")
    if not comp.FindTool("MediaOut1").ConnectInput("Input", source if stocks is None else effect):
        raise RuntimeError("Could not connect the fixture output")
    if resolve.GetCurrentPage() != "deliver" and not resolve.OpenPage("deliver"):
        raise RuntimeError("Could not open Deliver")
    start = timeline.GetStartFrame()
    settings = {
        "SelectAllFrames": False, "MarkIn": start, "MarkOut": start,
        "TargetDir": output, "CustomName": name, "UseUniqueFilenames": True,
        "ExportVideo": True, "ExportAudio": False, "FormatWidth": width,
        "FormatHeight": height, "ReplaceExistingFilesInPlace": False,
    }
    if not project.SetCurrentRenderFormatAndCodec("exr", "RGBFloatZIP") or not project.SetRenderSettings(settings):
        raise RuntimeError("Could not configure full-float EXR")
    job = project.AddRenderJob()
    if not job or not project.StartRendering([job], False):
        raise RuntimeError(f"Could not start {name}")
    result = {"job": job, "controls": controls, "render_settings": settings}
    if stocks is not None and scan_gamut is not None:
        result["actual_print_material"] = effect.GetInput("resolved_print_stock", 0)
    return result


def capture(resolve, source, output, working_space, scan_gamut=None):
    manager = resolve.GetProjectManager()
    name = f"SpektraLab Film Switch {datetime.now():%Y%m%d-%H%M%S-%f}"
    output.mkdir(parents=True, exist_ok=False)
    project = manager.CreateProject(name)
    if not project or not project.SetSetting("colorScienceMode", "davinciYRGB") or not resolve.OpenPage("edit"):
        raise RuntimeError("Could not start the isolated unmanaged project")
    pool = project.GetMediaPool()
    clips = pool.ImportMedia([str(source.resolve())])
    if not clips:
        raise RuntimeError(f"Resolve could not import {source}")
    width, height = map(int, clips[0].GetClipProperty("Resolution").split("x"))
    settings = {
        "timelineResolutionWidth": width, "timelineResolutionHeight": height,
        "timelineOutputResolutionWidth": width, "timelineOutputResolutionHeight": height,
    }
    for key, value in settings.items():
        if not project.SetSetting(key, str(value)):
            raise RuntimeError(f"Could not set {key}={value}")
    timeline = pool.CreateEmptyTimeline(source.stem)
    items = pool.AppendToTimeline(clips) if timeline else []
    comp = items[0].AddFusionComp() if items else None
    if not comp:
        raise RuntimeError("Could not make the fixture composition")
    effect = comp.AddTool(OFX_ID)
    if not effect or not effect.ConnectInput("Source", comp.FindTool("MediaIn1")):
        raise RuntimeError("Could not connect SpektraLab Film")

    manifest = {"resolve_version": resolve.GetVersionString(), "project": name,
                "input": str(source.resolve()), "color_science_mode": project.GetSetting("colorScienceMode"),
                "jobs": {}}
    try:
        for case, stocks in CASES.items():
            job = queue(resolve, project, timeline, width, height, str(output.resolve()), case,
                        working_space, stocks, scan_gamut)
            manifest["jobs"][case] = job
            deadline = time.monotonic() + 45
            status = None
            while time.monotonic() < deadline:
                status = project.GetRenderJobStatus(job["job"])
                if status and status.get("JobStatus") in {"Complete", "Failed", "Cancelled"}:
                    break
                time.sleep(0.3)
            if not status or status.get("JobStatus") != "Complete":
                raise RuntimeError(f"{case} did not complete: {status}")
            exports = list(output.glob(f"*{case}*.exr"))
            if len(exports) != 1:
                raise RuntimeError(f"Expected one EXR for {case}, got {len(exports)}")
            job["file"] = exports[0].name
            job["status"] = status
    finally:
        (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    import DaVinciResolveScript

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Corresponding linear EXR made by film_switch.py")
    parser.add_argument("output", type=Path, help="A new capture directory")
    parser.add_argument("--space", choices=("linear2020", "linear709"), required=True)
    parser.add_argument("--scan-gamut", choices=("working", "desktop-srgb"))
    args = parser.parse_args()
    resolve = DaVinciResolveScript.scriptapp("Resolve")
    if resolve is None:
        raise SystemExit("Open Resolve and enable local scripting access")
    scan_gamut = {"working": 0, "desktop-srgb": 1}.get(args.scan_gamut)
    capture(resolve, args.source, args.output, int(args.space == "linear709"), scan_gamut)
