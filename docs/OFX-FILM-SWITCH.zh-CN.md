# 换胶片的色彩差异复测

2026-12-10，用 Fujifilm Pro 400H 和 Kodak Vision3 500T 做实际导出，复现了两种差异。桌面版随胶片换印相材料、OFX 继续用 Portra Endura 时，OFX 的整体变化更小。固定同一张相纸后，两端的整体幅度接近，但 OFX 默认 Rec.2020 扫描的饱和蓝色块仍偏离桌面参考。只换扫描输出色域就能恢复蓝色色块的变化方向。

## 实测设置

- Resolve Studio 21.1.0.17 进程实际加载已安装的 OFX 0.17，模块 ID 为 `com.spektralab.ofx.film`，SHA-256 为 `06a9c56c64e2d267a3ad65597509c64e82e3c870a04f01ed2519b0d221420e59`。独立 DaVinci YRGB 测试项目通过 Fusion 调用插件，由 Deliver 导出单帧 RGB float32 EXR。旁路时，Rec.2020 和 Rec.709 的 EXR 分别与直接输入的像素完全一致。
- 参考是上游 Windows 2.0.0-alpha.3 原版便携包中未修改的桌面渲染程序，通过桌面导出使用的 `export_frame` 写出带 sRGB ICC 的 TIFF16。ZIP 和渲染程序哈希均与发布记录或包内构建记录一致。上游的命令行胶片选择逻辑会在未指定相纸时带入该胶片的目标材料。实测分别明确指定相纸，避免依赖界面或历史默认值。[上游发布](https://github.com/JamesQiu2005/SpektraLab/releases/tag/spektralab-windows-v2.0.0-alpha.3)
- 两端的五份胶片／相纸配置、印相 LUT 和中性滤色表解析为 JSON 后相同，光谱常数二进制的哈希相同。A 为 `fujifilm_pro_400h`，B 为 `kodak_vision3_500t`。固定相纸为 `kodak_portra_endura`。匹配轮使用 A 的 `fujifilm_crystal_archive_typeii` 和 B 的 `kodak_2383`。
- 输入是一张 480×320 的合成色卡和 Kodak 测试集的 768×512 肖像。桌面端读同一份 sRGB TIFF16，Resolve 端的线性 EXR 由这份 TIFF 的实际码值解码、转换原色得到。手动相机 EV 0、印相曝光 1、黄／洋红偏移 0，关闭锁定、自动测光、光晕、颗粒和眩光。肖像覆盖肤色、绿色织物、亮背景和暗头发。[Kodak 样片](https://r0k.us/graphics/kodak/kodim15.html) · [样片区域](../ofx/tools/fixtures/film-switch/kodim15-regions.json)

先把可取得的结果转换到 D65 CIELAB，再给全部样片应用同一个 sRGB 显示变换，输出同时记录这两组量化结果。桌面端可获得的是已完成 sRGB 映射的 16 位导出。它解码后的浮点值已包含桌面本身的输出映射。以下数字均来自统一 sRGB 显示后的 A→B 差异。

| 相纸 | 输入 | 原版桌面中位 ΔE76 | OFX Rec.2020 中位 ΔE76 |
|---|---|---:|---:|
| 固定 Portra Endura | 色卡 | 3.21 | 3.21 |
| 固定 Portra Endura | 肖像 | 2.80 | 2.84 |
| 各自匹配 | 色卡 | 4.69 | 5.22 |
| 各自匹配 | 肖像 | 4.06 | 4.07 |

## 最早定位到的环节

**印相选择解释整体幅度。** 用原版匹配轮对比 OFX 默认的固定 Portra Endura，肖像中位差异是 4.06 对 2.84。只把 OFX 相纸选择改为「匹配胶片的印相材料」，便达到 4.07。线性色卡的绿叶块也从 3.05 升到 16.34 ΔE76。同一策略下两端中位数接近。匹配轮中，胶片与相纸共同变化，因此这些数字描述的是换组合的观感。

**扫描输出解释固定相纸下的饱和蓝。** 下表是固定 Portra Endura、相同手动曝光下的色卡中间区域。ΔL* 和 ΔC* 为带符号的亮度与色度变化，Δh 为带符号的 CIELAB 色相角变化。灰阶的色度太低，省略色相角。

| 色块 | 原版 ΔL* / ΔC* / Δh | OFX Rec.2020 ΔL* / ΔC* / Δh | OFX Rec.709 ΔL* / ΔC* / Δh |
|---|---|---|---|
| 中灰 | −0.11 / +0.08 / · | −0.11 / +0.08 / · | −0.11 / +0.08 / · |
| 肤色 | −1.64 / −4.61 / +3.51° | −1.64 / −4.76 / +3.49° | −1.64 / −4.70 / +3.49° |
| 绿叶 | +1.16 / −1.36 / −4.01° | +1.15 / −1.50 / −3.62° | +1.17 / −1.10 / −3.65° |
| 饱和蓝 | +2.69 / +4.30 / +2.57° | +2.42 / −1.50 / −1.43° | +3.14 / +4.35 / +2.56° |
| 暖高光 | −1.27 / +0.25 / +9.84° | −1.30 / +0.16 / +9.68° | −1.30 / +0.17 / +9.67° |

独立 Vulkan 对照使用已安装 OFX 的资源。保持输出 Rec.2020，只将同源输入表示换为线性 Rec.709，蓝色仍为 3.26 ΔE76、−1.43°。保持输入 Rec.2020，只改引擎扫描输出为线性 Rec.709，蓝色从 3.25 恢复到 5.80 ΔE76，色相从 −1.43° 回到 +2.56°。原版是 5.53、+2.57°。Resolve 真实导出中，把前后工作空间一起正确接到 Rec.709 Linear，也得到 5.80、+2.56°。最早可确认的环节是扫描的 XYZ→RGB 和按目标色域确定的 CAM16 压缩。单条件试验覆盖这两个相邻运算的组合。[扫描实现](../engine/src/pipeline/pipeline.cpp#L1851)

- 单独开启 Resolve 自动测光，固定相纸的色卡中位数从 3.21 变为 3.46，蓝色色相仍向负方向变化。独立测试故意漏掉 sRGB 解码，400H 的中灰 L* 从 48.94 变为 73.26。正确输入、手动曝光下已经能复现蓝色问题。
- 肖像的 OFX float32 EXR 与独立 Vulkan 浮点对照，在固定及匹配两轮的四张图上逐像素相同。照片改用 Legacy 16-bit 写回，全图中位数仍四舍五入为 2.84。独立色卡模拟裁切、量化后饱和蓝仍是 3.25 ΔE76、−1.43°。最后的共同 sRGB 映射也会进一步压缩宽色域结果。例如匹配轮的 Rec.2020 色卡从 7.19 变为 5.22 ΔE76。第一个有对照支持的蓝色差异发生在写回和共同显示变换之前。

要复现桌面版随胶片一起换材料的习惯，选择「匹配胶片的印相材料」。在 0.17 上，要对照桌面 sRGB 成片，可把插件前后都接成 Rec.709 Linear。0.22 增加了独立的扫描目标和实际印相材料显示。选择「匹配桌面版 sRGB」后，可继续使用原有的 Rec.2020 Linear 接线。[CST 接线](OFX-CONTROLS.zh-CN.md)

## 0.22 实装复测

Resolve Studio 21.1.0.17 通过进程专用的 OFX 搜索路径加载了工作区 0.22，SHA-256 为
`e64adaadc56f3952e0b301e065d73a974ea49eedf32b6e2e3586ae673c2fdcb8`。
同一色卡、同一肖像都保留 Rec.2020 Linear 输入和输出。固定与匹配两轮均从 Deliver 导出 float32 EXR。

| 对照项目 | 跟随工作空间 | 匹配桌面版 sRGB | 原版桌面 |
|---|---:|---:|---:|
| 固定相纸，饱和蓝 ΔE76 | 3.25 | 5.80 | 5.53 |
| 固定相纸，饱和蓝 Δh | −1.43° | +2.56° | +2.57° |
| 固定相纸，肖像中位 ΔE76 | 2.84 | 2.83 | 2.80 |
| 匹配相纸，肖像中位 ΔE76 | 4.07 | 4.06 | 4.06 |

「匹配桌面版 sRGB」的两轮色卡都通过原版回归门禁。「跟随工作空间」的八张对照图与 0.17 逐像素相同，肖像两张 Legacy 16-bit 对照和从原 0.17 测试工程直接重开的成片也逐像素相同。Resolve 读回了胶片下方正确的实际印相材料。保存后重新打开新版测试项目时，扫描目标仍为桌面 sRGB，工作空间仍为 Rec.2020 Linear。

独立 OFX 检查通过 45 组，验证了切换扫描目标可复用负片、还原默认输出及换帧后保留选择。0.21 与 0.22 的默认探针图哈希相同，69 份随包资源和编译后的着色器也逐文件相同。默认扫描无需额外 GPU 色域转换。工作空间与扫描目标不同时，才执行一次线性矩阵转换。四轮 Resolve 的原始导出、回读参数与测量结果保存在 `ofx/build/scan-target-20261210/`。

## 2026-12-11 开发机实际工程复测

**宿主与接线。** Resolve Studio `21.1.0.17` 实际加载系统安装的 0.22，SHA-256 为 `E64ADAADC56F3952E0B301E065D73A974EA49EEDF32B6E2E3586AE673C2FDCB8`。两个工程均为手动 DaVinci YRGB，时间线标签为 Rec.709 (Scene)。在工程副本中抓取三帧，将同源线性帧分别送入 OFX 和原版 Windows 桌面程序 `2.0.0-alpha.3`。OFX 前后保持 Rec.2020 Linear，Deliver 导出 RGB float32 EXR。桌面程序读取经过 CAT02 转换的 Linear ProPhoto TIFF32 并导出 sRGB TIFF16。三帧的 OFX 旁路像素与输入逐像素一致，共同比较采用 sRGB 显示，无额外色调映射。素材输入分别按 BT.2100 HLG 和 BT.709 转为线性。[BT.2100 规范](https://www.itu.int/dms_pubrec/itu-r/rec/bt/R-REC-BT.2100-2-201807-S%21%21PDF-E.pdf#page=9)

**色卡。** 固定 Portra Endura 时，「跟随工作空间」复现了已知饱和蓝偏差，换片色相 −1.43°、ΔE76 3.25。「匹配桌面版 sRGB」的结果为 +2.56°、ΔE76 5.80，桌面参考为 +2.57°、ΔE76 5.53。桌面 sRGB 扫描的固定和匹配相纸均通过门禁，默认轮无新增失败项，两轮旁路均逐像素通过。

**换胶片。** 三帧为同一银杏实拍镜头的两个时点和另一个工程里带标题合成的蓝绿画面。使用 Pro 400H、Vision3 500T、Portra 400，固定 Portra Endura、手动相机 EV 0、印相曝光 1、两路滤色 0、光晕关闭。下表为 Pro 400H → Vision3 500T 的 Lab 变化向量与同源桌面版参考的距离。数字越小，换片时的颜色变化越接近参考。

| 取样区域 | 跟随工作空间 | 匹配桌面版 sRGB |
|---|---:|---:|
| 两帧银杏素材的手部肤色 | 0.30 / 0.28 | 0.07 / 0.07 |
| 两帧银杏素材的蓝天 | 1.14 / 0.70 | 0.31 / 0.27 |
| 两帧银杏素材的叶片 | 0.81 / 0.78 | 0.26 / 0.22 |
| 合成画面的饱和蓝 | 1.29 | 0.06 |
| 合成画面的绿色灯光 | 2.94 | 0.43 |
| 合成画面的亮面板 | 0.02 | 0.02 |

饱和蓝的亮度／色度／色相变化为 **+1.10 / −2.15 / −0.95°**，选桌面 sRGB 后为 **+1.10 / −0.88 / −0.29°**，参考为 **+1.04 / −0.89 / −0.33°**。Pro 400H → Portra 400 的蓝天误差也在两帧均缩小，由 0.35 / 0.34 降至 0.09 / 0.09。两帧银杏来自同一镜头，独立场景的覆盖范围仍有限。

**换相纸。** 固定桌面 sRGB 后，Vision3 500T 由 Portra Endura 改用 Kodak 2383，银杏叶片变化为 5.53 / 5.72 ΔE76，手部肤色为 5.71 / 5.75。Pro 400H 改用 Fujifilm Crystal Archive Type II 后，合成画面绿光变化为 6.13 ΔE76。Portra 400 仍使用 Portra Endura，三帧全图逐像素一致。合成画面的深阴影仍有差异。匹配相纸后，两种扫描模式的 A/B 色度变化均约为 −2.10，桌面参考接近 0，三者的亮度变化均约为 −3.20。手动指定与匹配模式使用同一相纸时，两款胶片的 EXR 均逐像素一致。该差异随取样位置改变，且同时出现在两种扫描模式，现有证据未定位到 0.22 的扫描或相纸选择缺陷。

**兼容性。** 重新读取已有 Resolve 0.17 升级样例的输出，八张默认浮点 EXR 和此前直接重开旧测试工程的色卡输出，均和 0.17 参考像素一致。此前两张传统 16 位肖像也通过。用本轮工程副本保存、关闭并重开，扫描模式、工作空间和实际相纸读回一致，覆盖了跟随工作空间加固定相纸、桌面 sRGB 加匹配相纸。生产旧工程、RCM 和 ACES 的实片兼容仍待实机验证。

原始 EXR、桌面 TIFF、项目副本、宿主散列和逐区测量仅保存在开发机 `ofx/build/real-color-022-20261211/`。仓库保留[小型色卡与参考](../ofx/tools/fixtures/film-switch/chart-and-desktop-reference.zip)和[实片复跑参数](../ofx/tools/fixtures/film-switch/real-project-20261211.json)。

## 目标 Windows 电脑验收（待验证）

目标机的插件加载身份、色卡、实际工程色彩管理、同源实片 A/B、相纸和旧工程重开均待采集。按 [跨机验收清单](OFX-022-WINDOWS-ACCEPTANCE.zh-CN.md) 回填通过、失败及待验证项。

## 回归与复跑

[色卡和四份原版输出](../ofx/tools/fixtures/film-switch/chart-and-desktop-reference.zip) 保存了源 TIFF16、两种原色的 float32 EXR 和原版两轮各自的 A/B TIFF。 [reference.json](../ofx/tools/fixtures/film-switch/reference.json) 保存来源、哈希、实际参数和测量值。照片大图和可视对照留在本地 `ofx/build/film-switch-20261210/`。

在仓库根目录运行。图像比较依赖 Python 的 NumPy、OpenEXR、Pillow 和 tifffile。下面用已安装好 Resolve 脚本接口的 Python 运行捕获脚本。它为每次捕获新建独立项目，并记录实际回读的控件和导出文件名。

```powershell
$fixture = 'ofx/tools/fixtures/film-switch'
$work = 'ofx/build/film-switch-rerun'
Expand-Archive "$fixture/chart-and-desktop-reference.zip" "$work/fixture"
python ofx/tools/film_switch_resolve.py "$work/fixture/input/chart_rec709_linear.exr" "$work/resolve709" --space linear709
$m = Get-Content -Raw "$work/resolve709/manifest.json" | ConvertFrom-Json
foreach ($mode in @('fixed','matched')) {
    $a = Join-Path "$work/resolve709" $m.jobs."$mode-A".file
    $b = Join-Path "$work/resolve709" $m.jobs."$mode-B".file
    python ofx/tools/film_switch.py compare $a $b --space linear709 --output "$work/${mode}.json"
    python ofx/tools/film_switch.py check "$work/${mode}.json" "$fixture/reference.json" --mode $mode
}
```

复跑 0.22 的独立扫描目标时，用色卡的 `chart_rec2020_linear.exr`，
捕获参数设为 `--space linear2020 --scan-gamut desktop-srgb`，比较参数设为
`--space linear2020`。将捕获的 `--scan-gamut` 改成 `working` 可导出同样接线的默认对照。
工作区构建可通过 Resolve 启动进程的 `OFX_PLUGIN_PATH` 指向仓库的 `ofx/build/bundle` 进行验证。[OpenFX 插件搜索路径](https://openfx.readthedocs.io/en/latest/Reference/ofxPackaging.html)

Resolve MCP 可从运行中进程调用同一脚本的 `capture` 函数。本机用它复跑了 Rec.2020 色卡，两轮的 A/B EXR 与首次导出逐像素相同。

```python
from pathlib import Path
import runpy
kit = runpy.run_path(r"D:/project/SpektraLab-main/ofx/tools/film_switch_resolve.py")
kit["capture"](resolve, Path(r"D:/project/SpektraLab-main/ofx/build/film-switch-rerun/fixture/input/chart_rec709_linear.exr"),
               Path(r"D:/project/SpektraLab-main/ofx/build/film-switch-rerun/resolve709"), 1)
```

用 `film_switch.py prepare <目录> --photo <sRGB 照片>` 可重新生成输入。要重新取原版参考，运行 `python ofx/tools/film_switch_desktop.py <上游便携包解压目录> <输入目录> <新输出目录>`。独立单条件试验可用 `python ofx/tools/film_switch_native.py <Vulkan引擎DLL> <已安装OFX的engine资源目录> <输入目录> <新输出目录>`。解读 `scan709` 输出时用 `--space linear709`。其余独立输出用 `--space linear2020`。

门禁按原版参考检查整张色卡中位数与 11 个色块。显著变化至少保留 75% 幅度，且 A→B 的 Lab 向量余弦至少为 0.8。弱变化使用 0.75 Lab 的绝对误差上限。固定轮的 Rec.2020 实测在饱和蓝的幅度和方向两项均失败。Rec.709 固定轮与匹配轮实测通过。在 `compare` 增加 `--negative-control`，线性 B 只保留原有 A→B 差值的 25%，再执行同一个 `check`。两轮都返回退出码 1，分别报告 10 项失败。
