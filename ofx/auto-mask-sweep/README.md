# 自动扫动蒙版 · Auto Mask Sweep

Windows x64 版 DaVinci Resolve OpenFX 滤镜。解压整个安装包，退出 Resolve，右键以管理员身份运行 `Install.cmd`。重新打开 Resolve，从效果库搜索 **Auto Mask Sweep**，将 **自动扫动蒙版 2** 拖到上层视频片段。在下方轨道放置要露出的画面。

默认从 OFX 宿主第 0 帧向右扫动，第 48 帧到达完全透明。前 12 帧走过约 3.6% 的画宽，第 24 帧到达画面中心，第 36 帧走过约 96.4%。反转蒙版可让上层从透明逐渐显现。

羽化默认 **0%**，即硬边。提高羽化值可按画宽扩展余弦过渡带。插件只改变覆盖率，保留前景本色。预乘输出的 RGB 随透明度一起衰减，已有半透明区域按输入的 Alpha 格式参与合成。

新版和 1.x 使用不同的安装目录和 OFX 主版本。旧项目要采用新版效果，可添加 **自动扫动蒙版 2**，按项目帧率将原来的时长和偏移从秒换算成帧，再移除旧效果。

## 对齐片段首帧

如果片段经过裁剪或第一帧的 OFX 帧号并非 0，将播放头停在片段的第一帧，点击 **用当前帧作为开始**。也可以直接输入 **开始时间（OFX 宿主帧号）**。这是效果接收的时间坐标，时间线上显示的 SMPTE 时间码可能有不同的原点。重新裁剪片头后可再次取帧。**起始偏移**以帧计，正值延后，负值提前。例如开始帧为 100、偏移 6 帧、时长 48 帧时，第 106 帧保持起始状态，第 154 帧到达结束状态。

Resolve 随附 SDK 将输入帧范围定义为可读取的素材范围，其起点可能早于剪辑入点。插件保存显式起点，每次直接按宿主请求的帧号求值。[Resolve 剪辑与 Fusion 片段的宿主时间实测](https://github.com/johnloser-lwi/resolve-text-animator#the-measurements-behind-that)

## 构建和卸载

在仓库根目录使用 Visual Studio 2022 的 CMake 工具执行以下命令。

```powershell
cmake -S ofx/auto-mask-sweep -B build/auto-mask-sweep -A x64
cmake --build build/auto-mask-sweep --config Release
ctest --test-dir build/auto-mask-sweep -C Release --output-on-failure
cmake --build build/auto-mask-sweep --config Release --target PACKAGE
```

标识符为 `com.spektralab.ofx.autoMaskSweep`，OFX 主版本为 2。卸载时退出 Resolve，移除 `C:\Program Files\Common Files\OFX\Plugins\AutoMaskSweep2.ofx.bundle`。
