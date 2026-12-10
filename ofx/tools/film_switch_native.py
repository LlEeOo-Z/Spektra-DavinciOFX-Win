"""Change one colour-pipeline parameter in the independent Vulkan engine."""

import argparse
import ctypes as c
import json
from pathlib import Path

import numpy as np
import tifffile

from film_switch import TO_2020, decode_srgb, read_frame, write_exr
from film_switch_desktop import CONTROLS, FILMS, FIXED_PRINT


class Image(c.Structure):
    _fields_ = [("data", c.POINTER(c.c_float)), ("width", c.c_uint32),
                ("height", c.c_uint32), ("channels", c.c_uint32)]


class Result(c.Structure):
    _fields_ = [("rgb", c.POINTER(c.c_float)), ("owner", c.c_void_p),
                ("width", c.c_uint32), ("height", c.c_uint32), ("pitch", c.c_uint32),
                ("elapsed", c.c_double), ("reprint", c.c_int32), ("cached", c.c_int32),
                ("progress_id", c.c_char * 40)]


def wire(dll, name, result, *args):
    fn = getattr(dll, "spk_" + name)
    fn.restype, fn.argtypes = result, args
    return fn


def run(engine, image, cfg, open_frame, render, error, free, close):
    frame = np.ascontiguousarray(image, dtype=np.float32)
    h, w, _ = frame.shape
    view = Image(frame.ctypes.data_as(c.POINTER(c.c_float)), w, h, 3)
    session = open_frame(engine, c.byref(view), json.dumps(cfg).encode("utf-8"), None)
    if not session:
        raise RuntimeError(error(engine))
    result = Result()
    try:
        if render(session, b"full", c.byref(result)) != 0:
            raise RuntimeError(error(engine))
        return np.ctypeslib.as_array(result.rgb, shape=(h * w * 3,)).reshape(h, w, 3).copy()
    finally:
        free(c.byref(result))
        close(session)


def main(dll_path, res, inputs, output):
    dll = c.CDLL(str(dll_path.resolve()))
    world = c.c_void_p
    create = wire(dll, "engine_create", world, c.c_char_p, world)
    destroy = wire(dll, "engine_destroy", None, world)
    error = wire(dll, "last_error", c.c_char_p, world)
    open_frame = wire(dll, "open", world, world, c.POINTER(Image), c.c_char_p, world)
    close = wire(dll, "session_release", None, world)
    render = wire(dll, "render_float", c.c_int32, world, c.c_char_p, c.POINTER(Result))
    free = wire(dll, "float_result_free", None, c.POINTER(Result))
    output.mkdir(parents=True, exist_ok=False)
    log = {}
    engine = create(str(res.resolve()).encode("utf-8"), None)
    if not engine:
        raise RuntimeError(error(None))
    try:
        for name in ("chart", "photo"):
            if not (inputs / f"{name}_srgb.tif").exists():
                continue
            rec2020 = read_frame(inputs / f"{name}_rec2020_linear.exr", "linear2020")
            rec709 = decode_srgb(tifffile.imread(inputs / f"{name}_srgb.tif") / 65535.0)
            wrong_gamma = (tifffile.imread(inputs / f"{name}_srgb.tif") / 65535.0) @ TO_2020.T
            for label, frame, overrides in (
                ("fixed", rec2020, {}),
                ("matched", rec2020, {}),
                ("wronggamma", wrong_gamma, {}),
                ("auto", rec2020, {"auto_exposure": True}),
                ("scan709", rec2020, {"output_color_space": "sRGB"}),
                ("input709", rec709, {"input_color_space": "sRGB"}),
            ):
                for arm, (film, target) in FILMS.items():
                    paper = target if label == "matched" else FIXED_PRINT
                    cfg = dict(CONTROLS, film_stock=film, print_stock=paper, preview_long_edge=960,
                               filter_shift_scale=40, grain_sublayers_active=False,
                               input_color_space="ITU-R BT.2020", input_cctf_decoding=False,
                               output_color_space="ITU-R BT.2020", output_cctf_encoding=False)
                    cfg.update(overrides)
                    rgb = run(engine, frame, cfg, open_frame, render, error, free, close)
                    tag = f"{name}-{label}-{arm}"
                    write_exr(output / f"{tag}.exr", rgb)
                    log[tag] = {"params": cfg, "range": [float(rgb.min()), float(rgb.max())],
                                "clipped_channels": int(((rgb < 0) | (rgb > 1)).sum())}
                    if label == "fixed":
                        write_exr(output / f"{name}-legacy-{arm}.exr",
                                  (np.clip(rgb, 0, 1) * 65535).round() / 65535)
    finally:
        (output / "manifest.json").write_text(json.dumps(log, indent=2), encoding="utf-8")
        destroy(engine)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("dll", type=Path)
    parser.add_argument("resources", type=Path)
    parser.add_argument("inputs", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    main(args.dll, args.resources, args.inputs, args.output)
