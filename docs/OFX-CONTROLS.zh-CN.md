# OFX 控件与 CST 接线

## 高光延展

0.28 本地测试版在印相组增加「高光延展（档）」。默认 0，原样保留扫描结果。调节范围 0–3 档，代表最大增益。线性印相亮度 Y 在 0.36 以下保持不变，0.36 到 0.90 平滑过渡，达到 0.90 后按所选档数提亮。三个通道共用增益，按当前扫描色域计算 Y。该控件不测光，不改变胶片或相纸响应，也不能还原已经合并的亮度层次。

手动 YRGB 下，若前置 CST 已输出 DWG / Intermediate，插件选同一工作空间。先保持原扫描模式，用 0.5、1、1.5 档逐步查看云和白色物体。开启时自动保留 32 位浮点超白。后置节点或输出 CST 需要把超白柔和映射至显示范围，直接截断会丢失高光差别。切换「调色优先」会另外改变扫描映射，请单独对照。

2026-12-31 独立 Vulkan 对照使用 Portra 400、Portra Endura、胶片曝光 0、印相曝光 1、滤色归零，灰阶关闭光晕。DWG / Intermediate 解码回线性后，「跟随工作空间」的 +3、+4、+5 EV 中性灰分别为 0.674、0.699、0.704，延展 1.5 档后为 1.285、1.428、1.459。18% 灰均为 0.174。路牌镜头使用独立 V-Log 解码，三种扫描模式下关闭延展与 0.27 引擎逐像素一致。另测三张实片的三种扫描模式，Y 低于 0.3599 的像素逐位未变。Resolve 21.1 的现场画面来自安装版 0.27，0.28 尚待同工程副本验收。复跑灰阶用 `spektralab_ofx_headroom_probe`，设备路径用 `spektralab_ofx_cuda_transfer_probe`。

## 确认版本与加速方式

从 0.24 起，停在已渲染的画面，点击 **检查输入／CST 接线**。弹窗显示版本和当前效果上一次成功渲染的传输方式。

| 显示 | 含义 |
|---|---|
| CUDA 与 Vulkan 显存直传 | 同卡交换图像，避免完整画面来回经过主存 |
| 通过主存中转 CUDA 图像 | 宿主交付 CUDA 帧，插件用主存过渡 |
| 主存图像和 Vulkan 引擎 | 宿主交付普通主存图像，胶片引擎仍用显卡 |
| 尚无成功渲染记录 | 先让这个效果实际处理一帧 |

这三种方式共用相同的胶片与印相计算。无需为了加速改 CST、扫描目标或输出精度。输入检查只抽查 81 个像素，无法判断上游 CST 是否正确。

## 手动曝光与旧工程

0.25 移除了逐帧测光和测光锁定。胶片曝光默认 0 EV。前置曝光改变底片落在曲线上的位置，反差会随之变化。要调整成片亮度和影调，请在插件后、输出变换前调色。旧工程若用过自动或锁定曝光，请先备份工程，用副本核对画面。需要原效果时保留旧插件与原工程。

## 印相色彩

- 从 0.22 起，胶片型号下方显示**实际印相材料**。切换胶片或相纸时，这一行显示真实使用的相纸或正片。
- **相纸／正片型号**可选具体材料，或从 0.17 起选择**匹配胶片的印相材料**。
  匹配模式使用胶片配置中指定的材料。例如 Vision3 使用 Kodak 2383，
  Fujifilm Pro 400H 使用 Crystal Archive Type II。具体配对及色卡对照见
  [项目交接记录](PROJECT-HANDOFF.zh-CN.md#26-017-印相配对与色彩对照2026-12-08)。
- Yellow Filter：-1…1，对应相对于中性滤色包的 -40…40 CC。正值使负片印相更偏蓝/冷，负值更暖。
- Magenta Filter：同样为 ±40 CC。正值印相更绿，负值更洋红。

0 是已有默认。它们是放大机光路中的滤色偏移，可连带改变印相亮度；不是显示白平衡或 HSV 调色。
两者只重印已有负片；可配合 Print Exposure 调整。film/paper 的测量数据不变。

## Halation

| 控件 | 默认 / 范围 | 实际作用 |
|---|---|---|
| Halation | 开 | OFX 总开关；关闭时同时旁路本组高光增强 |
| Halo Area / Range | 1 / 0…4 | 引擎面积倍率，半径随平方根变化，能量也同时变化；不是独立半径 |
| Highlight Boost | 0 / 0…8 EV | halation 前的高光增强，可能改变高光核心；不是单独光晕透明度 |
| Emulsion Scatter Amount | 1 / 0…1 | 乳剂散射混合量，与背反射光晕分开 |

这些调整均使负片失效。判断效果时使用亮灯、逆光边缘或亮暗交界；普通均匀画面不能充分展示光晕。
默认参数保留原有画面。

## 色彩空间接线

只有实际节点信号为 DaVinci Wide Gamut / DaVinci Intermediate 时，才可选同名输入／输出空间直接接入。手动 YRGB 可用素材 CST → DWG/Intermediate → FilmWeave → 调色 → 输出 CST。由 RCM 管理输出时避免重复变换。Fusion 可能使用线性光，不能只看时间线名称。

「调色优先」跳过扫描末端的 CAM16 色域和亮度压缩。选择它或 DWG 都强制输出 32 位浮点。胶片和相纸曲线仍生效，已经饱和的细节无法还原。默认仍为 Rec.2020 Linear 和跟随工作空间。

### 手动 DaVinci YRGB

```text
素材真实原色 / gamma
→ CST：真实输入 → Rec.2020 / Linear
→ FilmWeave：Rec.2020 (Linear)
→ CST：Rec.2020 / Linear → 时间线或交付空间
```

输入变换应保留场景高光；不要在插件之前为了显示而压缩高光。是否启用 tone/gamut mapping
需按完整工作流决定，不能把某一 CST 预设当通用解码。输入不能误填为摄像机没有使用的 log 曲线。

### RCM

核对节点实际收到的信号。若为 DWG/Intermediate，可直接使用相同模式，后置调色后交给项目输出。若为线性信号，应匹配原色和 Linear，必要时通过 CST 来回转换。见[实测限制](OFX-025-GRADING.zh-CN.md)。

### ACES：例如 ACEScct 节点空间

```text
ACES 输入变换 → ACEScct / AP1
→ CST：实际 ACES 节点空间 → Rec.2020 / Linear
→ FilmWeave
→ CST：Rec.2020 / Linear → 实际 ACES 节点空间
→ ACES 输出变换
```

若节点实际为其他空间，应替换两端 CST 的对应设置。这里不是在插件内部重新运行 IDT/ODT。

Legacy 工作空间要求两端 **Rec.709 原色 / Linear**；选项中的 sRGB 指原色兼容，不代表 sRGB gamma。
不能把 sRGB 编码像素直接送入。负值或高于 1 的线性值本身不是接线错误。

**印相扫描**从 0.22 起单独设置。默认「跟随工作空间」沿用原先的扫描方式。
选择「匹配桌面版 sRGB」时，扫描和 CAM16 使用 sRGB 色域，再把线性结果转换回所选工作空间。
例如保留 Rec.2020 Linear 工作空间时，前后 CST 仍按 Rec.2020 Linear 接线。
桌面版成片的整体观感也取决于印相材料和最终显示变换。[原版对照与复跑](OFX-FILM-SWITCH.zh-CN.md)

- **对齐桌面版 SDR 的换片观感。** 保留 Rec.2020 Linear 的前后接线，先固定相纸，再选「匹配桌面版 sRGB」。实测从 Pro 400H 换到 Vision3 500T 时，饱和蓝区域的色相变化由 −0.95° 调整至 −0.29°，桌面版是 −0.33°。已有工程要沿用原画面，或项目需要按工作空间做宽色域扫描，保留「跟随工作空间」。
- **让印相材料随胶片切换。** 保持扫描目标，选择「匹配胶片的印相材料」，并查看胶片下方的实际材料。银杏素材中的 Vision3 500T 改用 Kodak 2383 后，叶片区域相对 Portra Endura 的变化约为 5.5–5.7 ΔE76。Portra 400 在这两种设置下都用 Portra Endura，三帧输出均逐像素一致。想专看胶片差别时可以继续固定同一相纸。[实际工程复测](OFX-FILM-SWITCH.zh-CN.md#2026-12-11-开发机实际工程复测)

面板内 **Check Input / CST Guide** 只检查 float RGBA、非空画面和 81 点有限值抽样，
并提示当前输入输出空间与精度。它不能读取 CST 节点设置，也不能从像素识别真实 gamma/gamut；
检查通过不代表颜色已被数值验证。抽样也不保证整帧没有 NaN。
取图遵守 [OpenFX 用户编辑回调的图像生命周期](https://openfx.readthedocs.io/en/latest/Reference/ofxImageClip.html)。

## 部署与验收

在仓库根目录按 [OFX 指南](../ofx/README.md) 完成构建。退出 Resolve 后，在
管理员 PowerShell 中从仓库根目录运行。执行策略只对该子进程生效。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File ".\ofx\deploy.ps1"
python ofx/tools/load_probe.py --bundle "C:\Program Files\Common Files\OFX\Plugins\SpektraLab.ofx.bundle"
```

构建与独立探针不能替代 Resolve 中按钮取图、Undo/Redo、项目保存重开和 RCM/ACES 的真机验收。
