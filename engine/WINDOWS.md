# Windows build and validation

The Windows port uses the existing C++20 film/print pipeline with a Vulkan
compute backend. It includes a native RAW-to-TIFF command-line host and a
minimal Win32 viewer, plus a Qt Quick editor. These executables do not require Python at runtime. The
macOS `build.sh`, Metal implementation and Xcode frontend retain their own
build paths.

The port began at `8a3187434ced21253940f84c746b94128860a2f8` and is integrated
with the author's `Windows_Port` starting point, `61bfc49a38e92b9d7915754982de3af13245403f`.
The engine reports unsupported capabilities at runtime. The fixed Metal/Vulkan
comparison and the external Python film-model reference have separate coverage.

- [Native RAW and TIFF contracts](WINDOWS_NATIVE_RAW.md)
- [Minimal Win32 viewer](WINDOWS_DESKTOP.md)
- [Qt Quick editor and its separate build](../windows_UI/README.md)
- [Implemented and tested feature coverage](WINDOWS_FEATURE_COVERAGE.md)

## Requirements and build

The validated toolchain is 64-bit MinGW GCC 15.2 and CMake/CTest 3.25.0 on
Windows, with an NVIDIA GeForce RTX 5070 Ti. MSVC and other GPU vendors have
not completed the same acceptance tests.

Install a C++20 MinGW compiler, CMake/CTest and Vulkan development tools. Put
the compiler and CMake tools on `PATH`; the build wrapper can find
`mingw32-make.exe` beside the compiler. Vulkan needs headers, a shader compiler
(`glslangValidator`) and an installed GPU driver. An installed Vulkan SDK can
be selected through `VULKAN_SDK`; every tool path can also be supplied
explicitly. With MinGW, the Windows Vulkan loader DLL can be used as linker
input when no SDK import library is supplied.

Run commands from the repository root:

```powershell
$build = Join-Path (Get-Location) 'build/windows'
$deps = Join-Path (Split-Path (Get-Location) -Parent) 'deps'
& .\engine\setup-libraw.ps1 -DependencyDirectory $deps
& .\engine\build-windows.ps1 `
    -BuildDirectory $build `
    -LibRawSourceDirectory (Join-Path $deps 'LibRaw-0.22.2')
```

`setup-libraw.ps1` downloads and verifies a fixed official source archive; it
does not install a system-wide library. CMake itself does not download it.
The wrapper builds, deploys adjacent MinGW runtime DLLs, runs CTest, and writes
`toolchain.json` containing source, shader, dependency and executable hashes.
A failed run records failure instead of leaving an old success manifest.

The wrapper defaults to this checkout's `build/windows` directory. Use a
different `-BuildDirectory` when preserving an earlier baseline or building
another checkout. Do not reuse a CMake directory configured for another
source tree. `-Fresh` requires CMake 3.24 or newer; the project itself requires
CMake 3.20 or newer.

Useful options:

| Option | Effect |
|---|---|
| `-Desktop:$false` | Build the native RAW CLI and engine without the Win32 viewer |
| `-NativeRaw:$false` | Build the pixel-input engine and its tests; also disables the viewer |
| `-Compiler`, `-MakeExecutable` | Select the MinGW compiler and make program |
| `-CMakeExecutable`, `-CTestExecutable` | Select the configure/build and test tools |
| `-VulkanIncludeDirectory`, `-VulkanLibrary`, `-GlslangExecutable` | Select Vulkan development tools explicitly |
| `-LibRawSourceDirectory` | Use an already extracted, verified LibRaw 0.22.2 tree |

Direct CMake configuration supports `SPEKTRALAB_BUILD_NATIVE_RAW`,
`SPEKTRALAB_BUILD_DESKTOP` and `SPEKTRALAB_LIBRAW_SOURCE`.
`SPEKTRALAB_REQUIRE_VULKAN=ON` makes missing Vulkan tools a configuration
failure; without it, CMake can build only the portable core. The wrapper
always requires Vulkan. Generated SPIR-V and binaries stay in the build
directory; tracked baked resources do not need regeneration.

## Runtime and result ownership

Build outputs are in `build/windows/engine`. The native CLI is
`spk_raw_render.exe`, the minimal viewer is `SpektraLab.exe`, and regression
tools use `spektrafilm_engine.dll`. Keep each executable's adjacent runtime
DLLs, complete `resources` directory and licence notices when moving it.
The native hosts statically link the engine and LibRaw; the shared engine DLL
is still needed by tools that explicitly load it. Vulkan comes from the GPU
driver.

On Windows, `spk_result.rgba16` points to an independently owned CPU RGBA16
result. `texture` is its opaque ownership handle, **not a drawable Vulkan
image**. Respect `row_stride_px` and release with `spk_result_free`. Previously
returned results remain valid after further renders and after their session
or engine is destroyed. Existing public C API signatures are unchanged; the
three additional upstream entry points are exported, bringing the total to 28.

Compute planes and caches use device-local GPU memory. Explicit upload,
device-copy and readback operations use staging buffers; readback prefers
host-cached memory. Transfers and dispatches remain synchronous with explicit
dependencies. The original per-node flush policy remains in place. Staging
capacity is tracked separately from the engine's pool ledger; neither ledger
is a measurement of physical peak VRAM.

## Reproduce the local gates

The integrated Win32 build passed **16 CTest tests**. The backend-only build
has 11, and the native RAW build without desktop has 15. These cover schema,
setup, GPU math and transfers, geometry, LUT/DI, C ABI ownership, TIFF, RAW
error handling, headroom math, metadata-only LibRaw linkage and desktop
conversion/viewport boundaries. The default desktop CTest does not open a
visible window or require a private RAW fixture.

```powershell
ctest --test-dir build/windows --output-on-failure
```

Python 3.11 or newer is optional test tooling. With NumPy and Pillow available, run the
portable tool tests and a generated deterministic engine fixture:

```powershell
python -m unittest discover -s engine/tests -p 'test_*.py'
python engine/tools/windows_fixture.py generate `
    --output-dir build/validation/fixture --size 180
python engine/tools/windows_fixture.py run `
    --driver build/windows/engine/spk_render_fixture.exe `
    --resources build/windows/engine/resources `
    --fixture-dir build/validation/fixture `
    --output-dir build/validation/fixture-run
python engine/tools/windows_features.py `
    --library build/windows/engine/spektrafilm_engine.dll `
    --resources build/windows/engine/resources `
    --output build/validation/features
```

The recorded Python tool gate passed 47 tests. Test outputs must use fresh
paths: the fixture and integration tools intentionally refuse overwrites.
Generated manifests bind inputs, resolved parameters, binaries, resources and
outputs by hash. Their reports explicitly distinguish local execution from
external parity. The [backend comparison workflow](../.github/workflows/backend-parity.yml)
passes the same fixture and baked-resource identity between runners. It records
the Metal reference only after the driver reports `native-metal` and renders
successfully. The comparator also checks the input, parameters, output layout,
and artifact digest before evaluating pixels.

For camera-input tests, supply your own supported RAW and follow
[WINDOWS_NATIVE_RAW.md](WINDOWS_NATIVE_RAW.md). Private RAWs and full-size
developer render outputs are not distributed with this repository.

## Correctness and performance boundaries

The Vulkan port contains 34 registered kernels, including two diagnostic
probes. The independent IIR, resample, geometry and LUT/DI tests compare with
analytic or float64 references. Grain tests check exact Philox integers and
distribution moments; they do not establish equality of every seeded Metal
Poisson draw. Exact repeated-image comparisons disable stochastic effects.
Default-effect rendering is exercised separately with grain, glare and
automatic exposure enabled.

A FIR boundary repair avoids GLSL signed remainder on negative coordinates.
The old implementation produced incorrect edge values in both whole frames
and stripes. Its output is deliberately **not** the current pixel baseline.
The corrected shader passes 144 exact boundary cases, 35 deterministic
whole/stripe/reprint combinations and a full-size ARW stripe comparison.
Material data and baked LUTs were unchanged. Stochastic stripe combinations
and broader cross-backend whole-image coverage still need validation. The
240×180 fixture with manual exposure and grain and glare disabled was compared
with Metal on Apple Paravirtual. Vulkan on lavapipe and on the RTX 5070 Laptop
GPU both differed by at most one RGBA16 RGB count, with no values above one
count out of 129,600 RGB values per comparison.

Recorded developer measurements on 2026-10-03 used a 4688×7028 (32.95 MP)
decoded ARW and default effects, across three processes with one first full
render, five warm full renders and five cached reprints each:

| Complete render call | Median | Range |
|---|---:|---:|
| First full | 871.41 ms | 864.83–873.88 ms |
| Warm full | 229.30 ms | 227.10–232.89 ms |
| Cached reprint | 66.72 ms | 65.33–73.46 ms |

These calls include negative-cache handling and owned CPU RGBA16 delivery.
They exclude RAW decoding, engine creation, input upload and file export.
They are historical measurements for that input and GPU, not a portable
performance guarantee or a matched 45 MP Nikon/Mac comparison. Use
`tools/windows_performance.py --help` to repeat the protocol on your own
decoded fixture. Native RAW timing is covered separately in the RAW guide.
Do not replace complete-call timing with a sum of GPU node measurements.

Formal timing disables verbose diagnostics. For a separate diagnostic run,
`SPEKTRAFILM_TRANSFER_TIMINGS=1` logs memory types, transfer byte counts,
elapsed time and staging capacity. It is disabled by default.

OFX 0.11 adds `SPEKTRAFILM_VULKAN_PROFILE_LOG=<fresh.csv>`. GPU timestamps bracket
each submitted command buffer; `record_ms`, `submit_ms`, `wait_ms` and `gpu_ms`
are reported separately, with additional CPU upload/readback-copy records.
CPU wait includes GPU execution: do not add wait and GPU times or interpret
their difference as a precise queue-idle measurement. Frame markers count
`Gpu::begin_frame` calls, not necessarily timeline frames. Diagnostic timestamps,
query retrieval and file writes affect timing; disable this mode for speed A/B.
Use `python engine/tools/analyze_vulkan_profile.py <csv> --min-frame 9` to skip
warm-up markers in the matched-control probe. Unsupported timestamp queues or
an unwritable requested profile path fail visibly instead of silently logging
invented GPU durations.

Vulkan output conversion now uses device-pool scratch. CPU result storage is
reused only after its caller releases the result; a private shared owner keeps
outstanding results valid after engine destruction. The released CPU cache is
bounded to two allocations / 256 MiB combined payload capacity. It is separate
from the GPU ledger; `spk_memory_report().pool.cpu_result_*` exposes its cached
and live bytes plus allocation/reuse counts (API-SPEC §19). Setting
`SPEKTRAFILM_VULKAN_HOST_RESULT_POOL=0` disables CPU storage caching, and
`SPEKTRAFILM_VULKAN_RESULT_SCRATCH_POOL=0` restores persistent device scratch.
Both default to enabled. Disable both for an equivalent allocation-path A/B.

The legacy submission path (`SPEKTRAFILM_VULKAN_BATCH=0`) also reuses synchronous command buffers and per-kernel
descriptor sets. Inline parameter blocks up to 4096 bytes use bounded mapped
host-visible storage buffers (at most eight binding slots), with host writes
made visible before dispatch. Large inline blocks still use staging. These
small allocations, like staging, are outside the compute-pool memory ledger;
allocation diagnostics identify them as `inline_parameter`. Dispatch still
waits for completion before any parameter buffer or descriptor set is reused.
For a controlled A/B, set both `SPEKTRAFILM_VULKAN_INLINE_HOST=0` and
`SPEKTRAFILM_VULKAN_REUSE_DISPATCH=0` before creating the engine. Defaults are
enabled. `spk_vulkan_smoke` checks changing parameter bytes, growing/shrinking
the slots, and crossing the staging fallback boundary.

OFX 0.12 enables ordered Vulkan command batches by default. Upload/copy/fill and
compute commands accumulate across pipeline node boundaries. CPU readback,
explicit flush, frame completion and pool trimming remain completion boundaries.
Metal retains its existing node flush policy. This changes submission scheduling,
not shader arithmetic, image resolution or measured material responses.

Each recorded dispatch gets an independent descriptor-set slot and aligned host
parameter slice; upload payloads are copied before the caller can reuse them.
Pending persistent resources survive until execution completes. Temporary device
buffers can be reused in command order behind memory barriers, so batching does
not retain every full-resolution intermediate until the end of the frame.
Recording is bounded at 128 operations / 128 MiB of host slices (checked before
the next operation, with one oversized upload allowed). Idle host pages retain
at most 128 MiB, or a larger image page plus 256 KiB. They are reported outside
the device ledger via `vulkan_host_scratch_bytes`; API-SPEC §20 documents the
three additional submission/pending counters.

For same-binary A/B, set `SPEKTRAFILM_VULKAN_BATCH=0` or `1` before engine
creation. Disabling `SPEKTRAFILM_VULKAN_REUSE_DISPATCH` also disables batching.
Detailed node timings deliberately flush and are not a production speed gate.
The optional GPU CSV reports a whole `Vulkan batch` interval in batched mode;
its CPU record window includes intervening host work, so it must not be added
to the separately logged CPU copies. GPU execution and CPU waits still overlap.

The resource rules follow Vulkan's [descriptor update restrictions](https://docs.vulkan.org/refpages/latest/refpages/source/vkUpdateDescriptorSets.html)
and [synchronization examples](https://docs.vulkan.org/guide/latest/synchronization_examples.html).
`spk_vulkan_transfer` now checks differing inline values/descriptor bindings,
staging-page rollover, pending persistent release, ordered scratch reuse,
automatic batch rollover, trimming and recovery after a rejected dispatch.

The existing parity entry points accept `--resources`; ctypes-based entry
points also accept `--library` (`--dylib` is an alias). Environment overrides
are `SPEKTRAFILM_ENGINE_LIBRARY` and `SPEKTRAFILM_ENGINE_RESOURCES`. External
Metal/Python film-model parity requires a matching reference checkout or
independently produced outputs; the local gates do not provide that oracle.
