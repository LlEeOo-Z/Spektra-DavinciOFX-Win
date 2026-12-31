# FilmWeave OFX 0.28 · Windows x64 本地测试版

在「印相」中新增「高光延展（档）」，默认 0。可先试 0.5–1.5 档。开启后强制 32 位浮点输出，亮部可超过 1，请在后置节点或输出 CST 中做高光滚降。需配套安装 `spk_print_highlights.spv`。此包通过独立测试，尚待 Resolve 实机验收。

0.27 增加了光谱系数共享、预览显存复用和印相表按需上传。胶片、相纸、曝光、扫描目标和色彩空间选项沿用 0.25。请整体安装，勿单独替换 `.ofx` 文件。较早的 0.27 包缺少新版需要的 `spk_spectral_tile.spv`。

0.25 移除了逐帧测光和测光锁定。胶片曝光默认 0 EV。前置曝光改变底片落在曲线上的位置，反差会随之变化。要调整成片亮度和影调，请在插件后、输出变换前调色。旧工程若用过自动或锁定曝光，请先备份工程，用副本核对画面。需要原效果时保留旧插件与原工程。

## 安装与回退

1. 完整解压 ZIP，保留同目录的清单、脚本和插件文件夹。关闭 Resolve。
2. 右键 **Install.cmd**，选择「以管理员身份运行」。脚本校验所有文件，在插件扫描目录外暂存和备份，再整体替换。记下窗口中显示的旧版备份路径。
3. 打开 Resolve，搜索 **FilmWeave**。先在工程副本里验证。渲染一帧后点「检查输入／CST 接线」，查看版本和最近一次成功渲染的传输方式。

在解压目录运行以下命令，可分别只检查安装包、核对已安装文件。两条命令均不安装、不重启。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1 -VerifyOnly
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Install.ps1 -VerifyInstalled
```

回退时关闭 Resolve，把当前的 `SpektraLab.ofx.bundle` 移到扫描目录外，再将备份中的同名目录放回 `C:\Program Files\Common Files\OFX\Plugins`。扫描目录内只留一个版本。

## 如何确认加速

- 要求 Windows x64、支持 Vulkan 的 GPU 和驱动，以及 Microsoft Visual C++ v14 x64 运行库。安装插件无需 CUDA Toolkit。
- Resolve 提供 CUDA 图像且同一块 NVIDIA 显卡允许共享时，插件优先在显存中传输。不能共享时经主存中转。宿主提供主存图像时继续使用 Vulkan 渲染。
- 排查问题可在启动 Resolve 的 PowerShell 进程里先设置 `$env:SPEKTRALAB_OFX_CUDA='0'` 禁用直传。宿主仍提供 CUDA 帧时会中转。单独设置 `$env:SPEKTRALAB_OFX_IIR_PREFETCH='0'` 可关闭滤波预取。关闭这个终端，正常启动 Resolve 即可恢复默认环境。
- 单独设置 `$env:SPEKTRALAB_OFX_TILED_FIR='0'` 可恢复分两次执行的小半径模糊。设置 `$env:SPEKTRALAB_OFX_FUSED_OUTPUT='0'` 可恢复原尺寸 16 位输出的中间缓冲。每次只改一个选项，重启 Resolve 后比较。
- 0.27 在 RTX 5070 Laptop 上通过独立探针检查。Resolve Studio 21.1 的历史工程数据来自早期版本，0.27 的播放和实际导出速度仍需在宿主中复测。

## 色彩与接线

只有实际节点信号为 DaVinci Wide Gamut / DaVinci Intermediate 时，才可选同名输入／输出空间直接接入。手动 YRGB 可用素材 CST → DWG/Intermediate → FilmWeave → 调色 → 输出 CST。由 RCM 管理输出时避免重复变换。Fusion 可能使用线性光，不能只看时间线名称。

「调色优先」跳过扫描末端的 CAM16 色域和亮度压缩。选择它、DWG 或开启高光延展都会强制输出 32 位浮点。胶片和相纸曲线仍生效，已经饱和的细节无法还原。默认仍为 Rec.2020 Linear 和跟随工作空间。

源码快照和许可在包内。不要把测试用的 SpektraLabTest 或探针放进系统插件目录。
