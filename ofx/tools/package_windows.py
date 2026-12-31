"""Build the Windows OFX candidate ZIP from a verified Release tree, including source."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tarfile
import tempfile
import zipfile

ROOT = Path(__file__).resolve().parents[2]
OFX = ROOT / "ofx"
BUNDLE = "SpektraLab.ofx.bundle"
BINARY = "Contents/Win64/SpektraLab.ofx"
VERSION = "0.28"
NAME = f"FilmWeave-OFX-{VERSION}-Windows-x64"
LICENSES = {
    "Credits-and-Project-README.md": "README.md",
    "Project-LICENSE.txt": "LICENSE.txt",
    "Material-LICENSE.txt": "license/LICENSE",
    "SPEKTRAFILM_LICENSE.txt": "license/SPEKTRAFILM_LICENSE.txt",
    "OpenFX-LICENSE.txt": "ofx/third_party/openfx/Support/LICENSE",
    "stb-LICENSE.txt": "engine/third_party/stb/LICENSE",
    "volk-LICENSE.md": "engine/third_party/volk/LICENSE.md",
}


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def files_at(root):
    return {p.relative_to(root).as_posix(): p for p in root.rglob("*") if p.is_file()}


def checked_files(build):
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    if "SPEKTRALAB_OFX_TEST_ID:BOOL=OFF" not in cache.splitlines():
        raise ValueError("Use the standard OFX ID for distribution")
    sdk = next((line.partition("=")[2] for line in cache.splitlines()
                if line.startswith("SPEKTRALAB_CUDA_ROOT:PATH=")), "")
    if sdk.upper() in {"", "0", "OFF", "FALSE", "NO", "NOTFOUND"} or sdk.endswith("-NOTFOUND"):
        raise ValueError("The accelerated package requires a CUDA-enabled OFX build")
    engine = Path(next(x.split("=", 1)[1] for x in cache.splitlines()
                       if x.startswith("SPEKTRALAB_ENGINE_BUILD:PATH=")))
    kernels = next(x.split("=", 1)[1] for x in (engine / "CMakeCache.txt").read_text(
        encoding="utf-8").splitlines() if x.startswith("SPEKTRALAB_VULKAN_KERNELS:INTERNAL="))
    shaders = {f"vulkan/{k}.spv": engine / "resources/vulkan" / f"{k}.spv"
               for k in kernels.split(";")}
    required = {"vulkan/spk_ofx_input.spv", "vulkan/spk_ofx_present.spv",
                "vulkan/spk_iir_df_lines.spv", "vulkan/spk_iir_df_acc.spv", "vulkan/spk_fir_tile.spv",
                "vulkan/spk_spectral_epilogue.spv", "vulkan/spk_spectral_tile.spv", "vulkan/spk_print_highlights.spv",
                "vulkan/spk_cctf_decode.spv", "vulkan/spk_cctf_encode_matrix.spv"}
    if not required <= shaders.keys():
        raise ValueError(f"Missing required CUDA, filter or transfer shaders: {required - shaders.keys()}")
    expected = files_at(ROOT / "engine/resources")
    expected.update(shaders)
    hashes = {"Contents/Resources/engine/" + key: digest(path) for key, path in expected.items()}
    bundle = build / "bundle" / BUNDLE
    actual = files_at(bundle)
    if set(actual) != set(hashes) | {BINARY}:
        raise ValueError(f"Unexpected or missing files: {set(actual) ^ (set(hashes) | {BINARY})}")
    for name, sha in hashes.items():
        if digest(actual[name]) != sha:
            raise ValueError(f"Stale bundled resource: {name}")
    subprocess.run([sys.executable, str(OFX / "tools/load_probe.py"), "--bundle", str(bundle)],
                   check=True)
    return actual

def source_files():
    # Use the actual working tree, including the new bridge and kernels.
    # Never put local projects, SDKs, exports or unrelated experiments in a ZIP.
    paths = set(LICENSES.values()) | {
        "ofx/README.md", "ofx/CMakeLists.txt", "ofx/deploy.ps1", "ofx/tools/load_probe.py",
        "ofx/tools/package_windows.py", "ofx/tools/test_package_windows.py",
        "ofx/tools/analyze_timing.py", "ofx/tools/test_analyze_timing.py",
        "ofx/tools/check_resolve_export.py", "ofx/tools/test_check_resolve_export.py",
        "ofx/tools/grading_check.py", "ofx/tools/test_grading_check.py",
        "docs/OFX-025-GRADING.zh-CN.md", "docs/OFX-027-PERFORMANCE.zh-CN.md",
        "engine/CMakeLists.txt", "engine/windows_exports.def", "engine/setup-deps.sh",
        "engine/tests/fixtures/windows/abi_probe.f32",
        "engine/tests/fixtures/windows/abi_probe_params.json",
        "engine/third_party/README.md", "docs/OFX-CONTROLS.zh-CN.md",
        "docs/OFX-024-PERFORMANCE.zh-CN.md", "ARCHITECTURE.md", "API-SPEC-callable-render-service.md",
    }
    for directory in ("engine/resources", "engine/include", "engine/src/core", "engine/src/gpu",
                      "engine/src/pipeline", "engine/src/shaders/vulkan", "engine/third_party/volk",
                      "engine/third_party/stb", "engine/cmake", "engine/tests", "ofx/src",
                      "ofx/third_party/openfx/include", "ofx/third_party/openfx/Support/include",
                      "ofx/third_party/openfx/Support/Library", "ofx/packaging"):
        for name, path in files_at(ROOT / directory).items():
            if path.suffix in {".cpp", ".h", ".c", ".hpp", ".glsl", ".comp", ".inl",
                               ".inc", ".cmake", ".md", ".cmd"} or directory == "engine/resources":
                paths.add(f"{directory}/{name}")
    return sorted(paths)


def package(build, path):
    if path.exists():
        raise FileExistsError(path)
    files = checked_files(build)
    manifest = dict(version=VERSION, cuda=True, files=[
        dict(path=name, sha256=digest(f)) for name, f in sorted(files.items())])
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=path.parent) as tmp:
        src = Path(tmp) / f"Source-{VERSION}.tar.gz"
        with tarfile.open(src, "w:gz") as out:
            for name in source_files():
                f = ROOT / name
                if not f.is_file() or not f.resolve().is_relative_to(ROOT):
                    raise ValueError(f"Missing or unsafe source: {name}")
                out.add(f, arcname=name, recursive=False)
        archive = Path(tmp) / "candidate.zip"
        with zipfile.ZipFile(archive, "x", zipfile.ZIP_DEFLATED) as out:
            for name, f in files.items():
                out.write(f, f"{NAME}/{BUNDLE}/{name}")
            out.writestr(f"{NAME}/BundleSHA256.json", json.dumps(manifest, indent=2))
            out.write(OFX / "deploy.ps1", f"{NAME}/Install.ps1")
            out.write(OFX / "tools/load_probe.py", f"{NAME}/load_probe.py")
            for key in ("Install.cmd", "README.zh-CN.md"):
                out.write(OFX / "packaging" / key, f"{NAME}/{key}")
            for key, name in LICENSES.items():
                out.write(ROOT / name, f"{NAME}/Licenses/{key}")
            out.write(src, f"{NAME}/{src.name}", zipfile.ZIP_STORED)
        with zipfile.ZipFile(archive) as check:
            if check.testzip() is not None:
                raise ValueError("ZIP failed CRC check")
            for item in manifest["files"]:
                data = check.read(f"{NAME}/{BUNDLE}/" + item["path"])
                if hashlib.sha256(data).hexdigest() != item["sha256"]:
                    raise ValueError("Files changed while packaging")
        if path.exists():
            raise FileExistsError(path)
        archive.rename(path)
    print(path, len(files), "bundle files, SHA256", digest(path))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=OFX / "build")
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    package(args.build.resolve(), args.output or args.build / "packages" / f"{NAME}.zip")
