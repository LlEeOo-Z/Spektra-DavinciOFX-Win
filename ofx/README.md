# Spektra-DavinciOFX-Win

This OpenFX plug-in runs the SpektraLab film and print model in the Windows
edition of DaVinci Resolve. The source, build scripts and baked material data
are on `main`. [中文插件介绍](../docs/OFX-INTRO.zh-CN.md)

## Build and install

Use 64-bit Visual Studio 2022 with C++ desktop development, CMake 3.20 or
later, the Vulkan SDK for headers and `glslangValidator`, and a Vulkan-capable
graphics driver to render. Run from the repository root in PowerShell.

```powershell
cmake -S engine -B build/windows -G "Visual Studio 17 2022" -A x64 -DSPEKTRALAB_REQUIRE_VULKAN=ON -DSPEKTRALAB_BUILD_NATIVE_RAW=OFF
cmake --build build/windows --config Release --target spektralab_engine
cmake -S ofx -B ofx/build -G "Visual Studio 17 2022" -A x64
cmake --build ofx/build --config Release --target SpektraLab
```

The bundle is at `ofx/build/bundle/SpektraLab.ofx.bundle`. Close Resolve, then
run the deployment script from an administrator PowerShell in the repository
root. It checks the installed binary against the source bundle.

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\ofx\deploy.ps1"
```

Add **SpektraLab Film** in Resolve. With the default mode, convert the input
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
bridge. Resolve delivers CPU float RGBA frames to the bridge, which runs the
engine on its own Vulkan device and writes back CPU float RGBA. Keep
standalone bridge timings separate from Resolve playback and export timings.
See the [handoff](../docs/PROJECT-HANDOFF.zh-CN.md) for measured configurations
and the [project log](PLAN.md) for remaining host validation.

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

Use a new log per process and match the source clip, timeline, node settings,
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
