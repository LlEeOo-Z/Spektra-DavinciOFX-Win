"""Export the fixture with an unmodified SpektraLab desktop release host."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import subprocess


FILMS = {
    "A": ("fujifilm_pro_400h", "fujifilm_crystal_archive_typeii"),
    "B": ("kodak_vision3_500t", "kodak_2383"),
}
FIXED_PRINT = "kodak_portra_endura"
CONTROLS = {
    "auto_exposure": False, "exposure_compensation_ev": 0.0, "print_exposure": 1.0,
    "y_filter_shift": 0.0, "m_filter_shift": 0.0, "scan_film": False,
    "halation_active": False, "grain_active": False, "glare_active": False,
    "extended_dynamic_range": False,
}


def capture(bundle, inputs, output, *, films=FILMS, sources=None):
    executable = bundle / "spektralab-host.exe"
    resource = bundle / "host" / "engine"
    output.mkdir(parents=True, exist_ok=False)
    manifest = {"host_sha256": hashlib.sha256(executable.read_bytes()).hexdigest(), "runs": {}}
    with (output / "host.log").open("wb") as log, subprocess.Popen(
        [str(executable.resolve()), "--resources", str(resource.resolve())],
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=log,
    ) as process:
        request_id = 0

        def call(method, params):
            nonlocal request_id
            request_id += 1
            packet = json.dumps({"id": request_id, "method": method, "params": params}).encode("utf-8")
            process.stdin.write(struct.pack("<II", len(packet), 0) + packet)
            process.stdin.flush()
            while True:
                header = process.stdout.read(8)
                if len(header) != 8:
                    raise RuntimeError(f"{method}: desktop host exited. See {output / 'host.log'}")
                header_size, payload_size = struct.unpack("<II", header)
                reply = json.loads(process.stdout.read(header_size))
                process.stdout.read(payload_size)
                if reply.get("id") == request_id:
                    if not reply.get("ok"):
                        raise RuntimeError(f"{method}: {reply['error']}")
                    return reply["result"]

        try:
            hello = call("hello", {})
            manifest["version"] = {key: hello[key] for key in ("host_version", "build_info", "backend", "methods")}
            if sources is None:
                sources = {name: inputs / f"{name}_srgb.tif" for name in ("chart", "photo")}
            for name, source in sources.items():
                if not source.exists():
                    continue
                for mode in ("fixed", "matched"):
                    for arm, (film, target) in films.items():
                        paper = target if mode == "matched" else FIXED_PRINT
                        params = dict(CONTROLS, film_stock=film, print_stock=paper)
                        tag = f"{name}-{mode}-{arm}"
                        source_path = str(source.resolve())
                        opened = call("open", {"path": source_path, "params": params})
                        request = {
                            "source_path": source_path, "params": params,
                            "session": opened["session"], "format": "tiff16", "color_space": "sRGB",
                            "tiff_compression": "none", "embed_preview": False, "long_edge": 0,
                            "path": str((output / f"{tag}.tif").resolve()), "overwrite": False,
                        }
                        result = call("export_frame", request)
                        call("close", {"session": opened["session"]})
                        manifest["runs"][tag] = {
                            "source_sha256": hashlib.sha256(source.read_bytes()).hexdigest(),
                            "detected_input": opened.get("detected_input"), "open_params": opened["params"],
                            "export_request": request, "export_result": result,
                        }
        finally:
            (output / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
            call("shutdown", {})


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path)
    parser.add_argument("inputs", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    capture(args.bundle, args.inputs, args.output)
