# FilmWeave

[English](README.md) · **简体中文** · **Windows x64 · DaVinci Resolve · OFX 0.27**

[**下载 FilmWeave 0.27 Windows x64 安装包（ZIP）**](https://github.com/LlEeOo-Z/FilmWeave/releases/download/v0.27/FilmWeave-OFX-0.27-Windows-x64.zip) · [版本说明](https://github.com/LlEeOo-Z/FilmWeave/releases/tag/v0.27)

关闭达芬奇，完整解压 ZIP，右键点击 `Install.cmd`，选择「以管理员身份运行」。重新打开达芬奇后，在效果库搜索 **FilmWeave**。

FilmWeave 把底片曝光、显影、印相和扫描放进达芬奇调色页的一个节点。你可以先选一卷胶片，再决定用什么相纸或电影正片印出来。即使底片完全相同，换一种印相材料，画面的色彩和反差也会变化。

这是基于 [SpektraLab](https://github.com/JamesQiu2005/SpektraLab) 引擎开发的独立 Windows 插件。它依据实测材料数据，计算底片显影后的染料密度、穿过底片的光，以及相纸对这些光的响应。光晕和乳剂散射还会受周围像素影响。想看清它们的作用，可以选一个暗室里有明亮窗户的镜头。

[构建与安装](ofx/README.md) · [胶片算法](docs/OFX-INTRO.zh-CN.md) · [控件与色彩接线](docs/OFX-CONTROLS.zh-CN.md) · [性能实测](docs/OFX-027-PERFORMANCE.zh-CN.md)

## 安装到 Windows

需要 DaVinci Resolve 和支持 Vulkan 的显卡及驱动。兼容的 NVIDIA 显卡可以在 CUDA 与 Vulkan 之间直接传递画面，插件也支持通过主存中转。

1. 如果拿到的是 FilmWeave 安装包，完整解压 ZIP 并关闭 Resolve。如果下载的是 GitHub 的 **源码 ZIP**，请先按[构建指南](ofx/README.md#build-and-install)编译。
2. 右键点击 `Install.cmd`，选择「以管理员身份运行」。记下安装程序显示的备份路径。请安装整个插件包，确保着色器和材料数据与插件版本匹配。
3. 在调色页的效果库里搜索 **FilmWeave**，把它添加到节点。渲染一帧后，点击「检查输入／CST 接线」，查看版本和实际传输方式。

Resolve 使用中文时，插件显示简体中文，其他语言下显示英文。为兼容旧工程，插件沿用原 ID `com.spektralab.ofx.film` 和安装目录 `SpektraLab.ofx.bundle`。从 0.25 起，曝光改为手动控制，默认 0 EV。用过自动曝光或锁定测光的旧工程，请先在副本上检查画面。

## 调第一个镜头

在手动管理色彩的 DaVinci YRGB 工程里，可以先按下面的顺序接节点。CST 指色彩空间变换。

```text
相机素材 → CST 转到 Rec.2020 / Linear → FilmWeave → 后续调色 → 输出 CST
```

插件工作空间要与**进入当前节点的信号**一致。如果节点收到的已经是 DaVinci Wide Gamut / DaVinci Intermediate，直接在插件中选择对应工作空间。使用 Resolve 色彩管理时，已经由系统完成的输入和显示变换无需重复添加。

建议从 **Kodak Portra 400** 搭配 **Kodak Portra Endura** 开始。固定曝光，只换相纸看一次。再换回原相纸，只换底片看一次。胶片选择器下方会显示实际使用的印相材料。开启「匹配胶片的印相材料」后，换胶片可能会同时改变相纸。

| 想调整什么 | 从哪里开始 |
|---|---|
| 阴影和高光落在胶片曲线的哪个位置 | 调胶片曝光或前置节点，画面反差也可能随之变化。 |
| 印相亮度、冷暖、偏绿或偏洋红 | 调印相曝光、黄色和洋红色滤镜。 |
| 亮部边缘向周围扩散的程度 | 调光晕范围、高光增强和乳剂散射。 |
| 成片的亮度与反差 | 在 FilmWeave 之后、输出变换之前加调色节点。 |

默认扫描目标为「跟随工作空间」。想与桌面版导出的 sRGB 照片对照时，先统一胶片、相纸和曝光，再选「匹配桌面版 sRGB」。如果还要继续调色，可以选「调色优先」跳过末端 CAM16 压缩。「调色优先」和 DWG/Intermediate 都会启用 32 位浮点输出，胶片和相纸本身的曲线仍然生效。

## 性能和画质验证

在 RTX 5070 Laptop 上，用同一张 3840 × 2160 照片，对首版和优化版 0.27 做了四组交错测试。独立探针测得，全分辨率每帧中位耗时从 **49.98 降至 44.84 毫秒**，拖动曝光时从 **8.26 降至 6.17 毫秒**。72 组冻结 RGBA 画面逐位一致。

计时不含解码、显示和编码。首次进入预览和切换胶片的提升并不稳定，当前版本在 Resolve 内的播放和导出速度仍待实测。详见[测试条件与慢帧记录](docs/OFX-027-PERFORMANCE.zh-CN.md#第二轮独立对照)。

## 开发与文档

[OFX 插件](ofx/src)和 [C++ 引擎](engine/src)在同一进程内运行，[材料数据](engine/resources)随插件分发。可继续阅读[渲染接口契约](API-SPEC-callable-render-service.md)、[开发计划](ofx/PLAN.md)、[项目交接](docs/PROJECT-HANDOFF.zh-CN.md)和[原桌面版文档](https://github.com/LlEeOo-Z/FilmWeave/blob/ce005d4c7952175894cd6d7281a56945682191ad/README.zh-CN.md#上游-macos-桌面版)。

## 致谢与许可

胶片过程模型、实测彩色材料配置和印相 LUT 来自 Andrea Volpato 的 [spektrafilm](https://github.com/andreavolpato/spektrafilm)。黑白材料配置由 Hanze Qiu 提供，原生引擎和桌面实现来自 SpektraLab。

[代码](LICENSE.txt)采用 GPL-3.0-or-later，胶片与相纸配置及印相 LUT 采用 CC BY-SA 4.0。详见[许可文件](license)和随包附带的第三方声明。FilmWeave 是独立项目，SpektraLab 名称和图标的权利归原权利人所有。
