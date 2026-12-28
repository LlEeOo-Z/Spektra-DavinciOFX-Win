# FilmWeave

**English** · [简体中文](README.zh-CN.md) · **Windows x64 · DaVinci Resolve · OFX 0.27**

[**Download FilmWeave 0.27 for Windows x64 (ZIP)**](https://github.com/LlEeOo-Z/FilmWeave/releases/download/v0.27/FilmWeave-OFX-0.27-Windows-x64.zip) · [Release notes](https://github.com/LlEeOo-Z/FilmWeave/releases/tag/v0.27)

Close Resolve, extract the ZIP, then right-click `Install.cmd` and choose **Run as administrator**. Reopen Resolve and search for **FilmWeave**.

FilmWeave brings a photographic darkroom into the Resolve Color page. Choose a film stock, expose the negative, then decide how to print and scan it. The same negative can produce different color and contrast depending on the paper or motion picture print stock you pair it with.

FilmWeave is an independent Windows plug-in built on the [SpektraLab](https://github.com/JamesQiu2005/SpektraLab) engine. It uses measured material profiles to model film development, light passing through the negative, and the response of the print. Halation and emulsion scatter also depend on nearby pixels, so a bright window against a dark room is a useful test shot.

[Build and install](ofx/README.md) · [Color workflow (中文)](docs/OFX-CONTROLS.zh-CN.md) · [Performance tests (中文)](docs/OFX-027-PERFORMANCE.zh-CN.md)

## Install on Windows

You need DaVinci Resolve and a Vulkan-capable GPU and driver. Compatible NVIDIA systems can exchange frames directly between CUDA and Vulkan. The plug-in also supports transfers through system memory.

1. If you have the packaged FilmWeave ZIP, extract it completely and close Resolve. If you downloaded the GitHub **source** ZIP, follow the [build guide](ofx/README.md#build-and-install) first.
2. Run `Install.cmd` as administrator. Keep the backup path printed by the installer. Install the whole bundle so the shaders and material profiles match the binary.
3. Open the Color page, search Effects for **FilmWeave**, and add it to a node. After rendering a frame, click **Check Input / CST Guide** to see the version and active transfer path.

The plug-in uses Simplified Chinese when Resolve is set to Chinese and English otherwise. Existing projects retain the ID `com.spektralab.ofx.film` and the folder `SpektraLab.ofx.bundle`. If a grade used automatic or locked exposure before 0.25, check a project copy first. Exposure is now manual and starts at 0 EV.

## Grade your first shot

In a manually managed DaVinci YRGB project, start with this node order. CST means Color Space Transform.

```text
Camera footage → CST to Rec.2020 / Linear → FilmWeave → Grade → Output CST
```

Match the plug-in's working space to the signal **at its input**. If your node already receives DaVinci Wide Gamut / DaVinci Intermediate, select that space in FilmWeave. When Resolve Color Management handles the input and display transforms, leave those transforms to Resolve.

Try **Kodak Portra 400** with **Kodak Portra Endura**. Keep exposure fixed and switch only the paper. Then restore the paper and switch only the film. The material shown under the film selector tells you what was actually used. Automatic pairing can change both at once.

| What you want to adjust | Where to start |
|---|---|
| Where shadows and highlights fall on the film curve | Film exposure or an upstream node. This can also change contrast. |
| Print brightness, warmth or green–magenta balance | Print exposure and the yellow and magenta filters. |
| Light spreading around bright edges | Halation range, highlight boost and emulsion scatter. |
| Final brightness and contrast | A grading node after FilmWeave, before the display transform. |

The default scan follows the working space. Choose **Match Desktop sRGB** to compare with an sRGB desktop render using the same film, paper and exposure. For more room to grade, **Grading** skips the final CAM16 compression. Both Grading and DWG/Intermediate use float32 output. The film and paper curves still apply.

## What we measured

On an RTX 5070 Laptop GPU, a standalone 0.27 comparison used one 3840 × 2160 photo, alternating the initial and optimized builds across four pairs of runs. Median device time fell from **49.98 to 44.84 ms** per full-resolution frame and from **8.26 to 6.17 ms** during exposure edits. All 72 frozen RGBA cases matched bit for bit.

These timings exclude decoding, display and encoding. First-preview latency and film switching showed mixed results. Resolve playback and export performance for this build still need host testing. See the [test conditions and slow-frame results](docs/OFX-027-PERFORMANCE.zh-CN.md#第二轮独立对照).

## Development

The [OFX adapter](ofx/src) and [C++ engine](engine/src) run in-process. [Material data](engine/resources) ships with the plug-in. See the [render contract](API-SPEC-callable-render-service.md), [roadmap](ofx/PLAN.md) and [original desktop documentation](https://github.com/LlEeOo-Z/FilmWeave/blob/ce005d4c7952175894cd6d7281a56945682191ad/README.md#upstream-macos-desktop-app).

## Credits and licence

Andrea Volpato's [spektrafilm](https://github.com/andreavolpato/spektrafilm) provides the process model, measured color profiles and print LUTs. Hanze Qiu contributed the black-and-white profiles. SpektraLab provided the native engine and desktop implementation.

[Code](LICENSE.txt) is GPL-3.0-or-later. Film and paper profiles and print LUTs are CC BY-SA 4.0. See [licences](license) and the notices bundled with third-party components. FilmWeave is unofficial. The SpektraLab name and icon remain with their respective owners.
