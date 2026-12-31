# FilmWeave

FilmWeave runs the SpektraLab film and print model in the Windows
edition of DaVinci Resolve. The source, build scripts and baked material data
are on `main`. [中文插件介绍](../docs/OFX-INTRO.zh-CN.md)

## Build and install

Use 64-bit Visual Studio 2022 with C++ desktop development, CMake 3.20 or
later, the Vulkan SDK for headers and `glslangValidator`, and a Vulkan-capable
graphics driver to render. Run from the repository root in PowerShell.
For the 0.28 accelerated build set `$sdk` to the NVIDIA CUDA Toolkit root that
contains `include/cuda.h` and `lib/x64/cuda.lib`. The plug-in uses the driver
API and delay-loads nvcuda.dll. Users do not need the SDK. Set `$sdk = ''`
for a host-memory-only build. Keep the SDK option consistent in both trees.

```powershell
$sdk = $env:CUDA_PATH
$engine = Join-Path $PWD 'build/windows-ofx027'
cmake -S engine -B $engine -G "Visual Studio 17 2022" -A x64 "-DSPEKTRALAB_CUDA_ROOT=$sdk" -DSPEKTRALAB_REQUIRE_VULKAN=ON -DSPEKTRALAB_BUILD_NATIVE_RAW=OFF -DBUILD_TESTING=OFF
cmake --build $engine --config Release --target spektralab_engine
cmake -S ofx -B ofx/build -G "Visual Studio 17 2022" -A x64 "-DSPEKTRALAB_CUDA_ROOT=$sdk" "-DSPEKTRALAB_ENGINE_BUILD=$engine" "-DSPEKTRALAB_ENGINE_RESOURCES=$engine/resources" -DSPEKTRALAB_OFX_TEST_ID=OFF
cmake --build ofx/build --config Release --target SpektraLab
```

The bundle is at `ofx/build/bundle/SpektraLab.ofx.bundle`. Close Resolve, then
run the deployment script from an administrator PowerShell in the repository
root. The script checks the complete staging tree, moves an existing bundle
outside the scan directory and verifies the replacement. Use `-VerifyOnly`
to inspect the source or `-VerifyInstalled` to compare it to the installation
without installing anything.

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\ofx\deploy.ps1"
```

The 0.28 development build adds **Highlight Extension (EV)** under Print.
It defaults to zero and requires the bundled `spk_print_highlights.spv`.
Positive values force float32 and lift bright print tones before output
encoding. Use a downstream roll-off for values above display white.
See [highlight checks](../docs/OFX-CONTROLS.zh-CN.md#高光延展).
Check pre-0.25 grades that used automatic exposure or saved locks on project
copies. Select DWG / Intermediate only on nodes receiving that encoding.
Grading skips CAM16 compression. Both options force float32.
[Resolve checks for 0.25](../docs/OFX-025-GRADING.zh-CN.md) ·
[0.27 standalone comparisons](../docs/OFX-027-PERFORMANCE.zh-CN.md)

Add **FilmWeave** in Resolve. With the default mode, convert the input
from its actual gamut and transfer function to Rec.2020 Linear before the
plug-in. In a colour-managed project, convert the output from Rec.2020 Linear
back to the node working space before the project output transform. For a
manual timeline, use an output CST for the intended display or delivery
space. See the [controls and CST guide](../docs/OFX-CONTROLS.zh-CN.md).

## Verify the build

```powershell
cmake --build ofx/build --config Release --target spektralab_ofx_output_probe spektralab_ofx_probe
python ofx/tools/load_probe.py
& '.\ofx\build\Release\spektralab_ofx_output_probe.exe'
& '.\ofx\build\Release\spektralab_ofx_probe.exe' 'ofx/build/bundle/SpektraLab.ofx.bundle/Contents/Resources/engine' 'ofx/build/probe.ppm'
```

The first probe verifies the plug-in identity, the second checks CPU output
layouts, and the third renders synthetic frames on Vulkan through the OFX
bridge. CPU input and CUDA input both run the same Vulkan film model. Keep
standalone bridge timings separate from Resolve playback and export timings.
See the [handoff](../docs/PROJECT-HANDOFF.zh-CN.md) for measured configurations
and the [project log](PLAN.md) for remaining host validation.

### Device transfers and release checks

In Resolve, render a frame then use **Check Input / CST Guide** to see the
version and most recent successful transfer. `cuda-vulkan` uses same-device
copies through an exported buffer. `cuda-staged` uses pinned host memory.
`cpu` means host-supplied rows. To diagnose an issue set one variable before
launch. `SPEKTRALAB_OFX_CUDA=staged` forces staging of CUDA frames.
`SPEKTRALAB_OFX_CUDA=0` also declines CUDA at describe time. A host with
cached capabilities may still deliver CUDA frames, which will be staged.
`SPEKTRALAB_OFX_IIR_PREFETCH=0` selects the original IIR shader independently.
`SPEKTRALAB_OFX_TILED_FIR=0` restores the separate vertical and horizontal
passes for small blurs. `SPEKTRALAB_OFX_FUSED_OUTPUT=0` restores the packed
16-bit intermediate on native-size CUDA output. Change one variable per
diagnostic run and restart the host. Use the matching shaders for each build.

The updated 0.27 bundle also requires `spk_spectral_tile.spv`. On supported
NVIDIA hardware, `SPEKTRALAB_OFX_TILED_SPECTRAL=0` selects the original
spectral kernel. `SPEKTRALAB_OFX_PREVIEW_POOL=0` disables recycling of
small retained planes. Neither switch disables print table reuse.

For the direct filter and quantization tests configure the CUDA-enabled
engine with `-DBUILD_TESTING=ON` in a separate directory. Build only
`spk_ofx_filters` and run `ctest --test-dir $engine -C Release -R '^spk_ofx_filters$' --output-on-failure`.
The test skips when the tiled path is unavailable. A skip gives no GPU
parity evidence.

Use a separate build directory and `-DSPEKTRALAB_OFX_TEST_ID=ON` for
side-by-side tests. Only the test ID reads `SPEKTRALAB_OFX_TEST_TIMING_LOG`.
Never deploy SpektraLabTest or the optional SpektraCudaProbe passthrough.
The hardware gate below uses two generated frames and a local 3840×2160
planar float32 GBR photo. Pick a new baseline path with 5 GB free. It compares
all RGBA bits and checks output padding, both strides and two CUDA streams.

```powershell
cmake --build ofx/build --config Release --target spektralab_ofx_cuda_transfer_probe
$probe = 'ofx/build/Release/spektralab_ofx_cuda_transfer_probe.exe'
$resources = 'ofx/build/bundle/SpektraLab.ofx.bundle/Contents/Resources/engine'
$photo = 'ofx/build/headroom-013-20261117/photo.gbrpf32'
$ref = "ofx/build/reference-$(Get-Date -Format yyyyMMdd-HHmmss).raw"
$env:SPEKTRALAB_OFX_CUDA = '1'
& $probe $resources --preview-scales
if ($LASTEXITCODE) { throw 'preview scale validation failed' }
& $probe $resources $photo --settle 14
if ($LASTEXITCODE) { throw 'full-quality restore failed' }
& $probe $resources $photo --preview-cycles 10
if ($LASTEXITCODE) { throw 'preview transition or pixel check failed' }
& $probe $resources --stress-upload 2000
if ($LASTEXITCODE) { throw 'stream ordering failed' }
$env:SPEKTRALAB_OFX_IIR_PREFETCH = '0'
$env:SPEKTRALAB_OFX_TILED_FIR = '0'
$env:SPEKTRALAB_OFX_FUSED_OUTPUT = '0'
& $probe $resources $photo --capture $ref
if ($LASTEXITCODE) { throw 'capture failed' }
$env:SPEKTRALAB_OFX_IIR_PREFETCH = '1'
$env:SPEKTRALAB_OFX_TILED_FIR = '1'
$env:SPEKTRALAB_OFX_FUSED_OUTPUT = '1'
& $probe $resources $photo --compare $ref
if ($LASTEXITCODE) { throw 'direct comparison failed' }
$env:SPEKTRALAB_OFX_CUDA = 'staged'
& $probe $resources --stress-upload 1200
if ($LASTEXITCODE) { throw 'staged ordering failed' }
& $probe $resources $photo --compare $ref
if ($LASTEXITCODE) { throw 'staged comparison failed' }
```

Run this in a dedicated PowerShell and close it before normal use. The probe
records an event after uploading its fixture and filling the output padding.
The two non-blocking test streams wait on this event before consuming either
buffer. With `--stress-upload` the source RGB is constant, the alpha and
stride directions change, and every RGBA component is compared on each call.

`--preview-scales` compares legacy and float output to the host adapter at
2×, 4×, 8× and a rounded short edge. `--settle 14` alternates two films on
the same frame and verifies the returned full-resolution pixels after each
preview. Use `& $probe $resources $photo --recovery 22` to follow a sequence
of exposure, filter and stock changes with 21 fresh full-resolution frames.
The probe checks the first and last against the host path, and checks the
dimensions and cache flags on every frame. Keep `end` and `after` separate
from steady motion. For timing only, use `& $probe $resources $photo 22` on each build
in alternating order. Pair each executable with its own resources and rebuild
the probe explicitly after engine changes. The plug-in target alone can leave
an older probe in Release. Separate `warm`, `warm-live` and `end` from the
four repeated cases. Timing rows with `verified=0` need the separate
`--capture` / `--compare` gate above.

`python ofx/tools/package_windows.py` (Python 3.10+) checks the standard ID,
compares the bundled resources to the source data and compiled shaders, and
builds a new ZIP with hashes, source and licenses under `ofx/build/packages`.
Use `--output` for a different filename. Existing packages are preserved.

### Fixed-frame edit probe

Build `spektralab_ofx_headroom_performance` and supply a 3840×2160 linear
Rec.2020 planar GBR float32 photo. Repeat with `--verify` for separate
whole-output fingerprints and `--desktop-srgb` for the desktop scan target.

```powershell
$resources = 'ofx/build/bundle/SpektraLab.ofx.bundle/Contents/Resources/engine'
$photo = 'ofx/build/headroom-013-20261117/photo.gbrpf32'
foreach ($edit in 'print','filter','exposure','film') {
    & 'ofx/build/Release/spektralab_ofx_headroom_performance.exe' $resources $photo --prepared-rgb --stock-defaults --iterations 22 --edit $edit
}
```

Iteration 0 includes startup. Iterations 1–20 change print exposure, yellow
filter shift, camera exposure or film at fixed time. The last row restores
full quality at the last setting. Inspect `negative_cached` separately from
`cache_hit`. With `--full-only`, every iteration is a full-resolution edit.
The probe excludes host image fetch and display latency.

## GPU memory and Resolve performance

OFX 0.18 and later follow the selected Vulkan device's available budget. The Memory
and GPU preferences item **Limit Resolve Memory Usage to** controls system
RAM. The Resolve scripting API and the OFX interfaces used here expose no
separate numeric VRAM cap to this plug-in. The process can apply a lower
engine limit with `SPEKTRALAB_VULKAN_VRAM_LIMIT_MIB`, in MiB. Setting 0 or
leaving it unset uses the automatic budget. [Resolve 21.1 reference manual](https://documents.blackmagicdesign.com/UserManuals/DaVinciResolveReferenceManual.pdf#page=96)

To capture a full-resolution playback or export run, close Resolve and launch
it from the same PowerShell window that defines the trace path. Set
`$resolveExe` to the installed application's path.

```powershell
$env:SPEKTRALAB_OFX_TIMING_LOG = Join-Path $env:TEMP "spektralab-$(Get-Date -Format yyyyMMdd-HHmmss).csv"
Start-Process -FilePath $resolveExe
```

Use a new log per process. If an old header is present the writer selects a
separate `.v2.csv` or numbered sidecar. Inspect `transport` and `negative_cached`
for each run. A missing field in a 0.22 log is unknown. For GPU delivery
`open_ms` includes input handoff and preparation, `engine_ms` includes the
presentation shader, and `result_copy_ms` covers submission of output work.
Zero CPU copy time does not imply zero GPU transfer time.

Match the source clip, timeline, node settings,
cache policy and render range across versions. For an export, record Resolve's
elapsed time and output frame count. For 4K60 playback, record Resolve's viewer
FPS and whether the callbacks actually ran at full 3840×2160 resolution. Use
a separate launch/trace for playback and export. Running the analyzer below
breaks callbacks into ten-second windows and keeps full and draft samples
apart. Each window reports host and engine frame sizes and callback P95.
The summary also reports gaps between the first and last recorded callbacks.
These gaps can include pauses, host processing and scheduling.

```powershell
python ofx/tools/analyze_timing.py $env:SPEKTRALAB_OFX_TIMING_LOG --window-seconds 10
```

For a separate memory diagnostic run, set `$env:SPEKTRALAB_OFX_MEMORY_LOG = '1'`
before launching Resolve with callback logging enabled. The working engine
is sampled at most once a second, after a completed render. Pass the companion
file to the analyzer to match driver budget, estimated usage, plug-in
allocations, and cumulative budget reclaims with the same callback.

```powershell
$csv = $env:SPEKTRALAB_OFX_TIMING_LOG
python ofx/tools/analyze_timing.py $csv --window-seconds 10 --memory-log "$csv.memory.jsonl"
```

Use a fresh CSV path per process. The memory log samples the Vulkan device's
heaps and the plug-in's process-local counters. Samples can miss a peak or a
failed callback. Use an ordinary timing run for the export speed comparison.

For an export regression check, give the analyzer two per-job logs and the
allowed increase in callback time. This example allows a 5% increase.

```powershell
python ofx/tools/analyze_timing.py candidate.csv --baseline baseline.csv --max-regression-percent 5
```

For non-overlapping Fusion clips with local times starting at zero, add
`--clip-frames 16` when each instance supplies exactly 16 frames. To check
the movie as well, install PyAV and use the job manifests described in
[check_resolve_export.py](tools/check_resolve_export.py). The checker requires
full callbacks, correct frame counts, dimensions, rates and timestamps.

```powershell
python ofx/tools/check_resolve_export.py --clip-frames 16 --require-equal baseline.json candidate.json
```

See [0.24 local acceptance](../docs/OFX-024-PERFORMANCE.zh-CN.md) for results
and conditions. The decoded video check complements the float EXR comparison.

The comparison requires one full-resolution callback per timeline frame and
matching frame times, dimensions and host modes. It pairs frames where both
runs were warm and missed the completed-result cache, then checks the median
and 95th percentile callback durations. Use logs cropped to the export jobs if
the Resolve process also rendered the timeline outside the jobs. Record
Resolve's actual export time and playback FPS separately. Match the machine,
media, OFX controls, codec and cache policy when recording the two runs.

## Repository boundaries

- The build uses the tracked profiles, constants and shader source. Generated
  shaders, the OFX bundle, tests' rendered output and CMake directories belong
  under the ignored `build/` or `ofx/build/` directories.
- The repository also carries the source snapshot's macOS, Qt and Tauri
  frontends and Resolve LUT tools. [Architecture](../ARCHITECTURE.md)
  describes what each integration exercises.
- See the root [licence](../LICENSE.txt) and [credits](../README.md#credits-and-licence).
