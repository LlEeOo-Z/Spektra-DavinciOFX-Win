# 把 SpektraLab 的胶片链搬进 DaVinci Resolve（Windows）

> 本文保留 OFX 实现前的设计推演。插件的当前构建和使用方法见
> [OFX 指南](../ofx/README.md)，宿主实测见 [项目交接记录](PROJECT-HANDOFF.zh-CN.md)。

> **目标**：用这套光谱胶片模型给 log 视频调色，并把某一款胶片 + 相纸的 look **固定下来**，在 Resolve 里可重复、可交付。
> **读者**：决定要不要做、怎么做的人；以及真正动手的工程师。
> **结论先行**：不要一上来写 OFX + Vulkan。按 **LUT → DCTL → OFX** 三段走；如果"锁死一个胶片色彩"是核心诉求，第一阶段的 LUT 就能交付 80% 的价值。

---

## 0. 结论先行

1. **最稳的 MVP 是"烘一张 LUT"**：把 `log → 线性 → 胶片 + 相纸 → 输出` 整条链预烘焙成 3D LUT，在 Resolve 里用一个 LUT 节点应用。实时、稳定、可交付，代价是没有颗粒/光晕。
2. **第二阶段用 DCTL 做点运算**：曲线、矩阵、色域映射可以逐像素在 GPU 上跑，比 OFX 简单得多；仍然没有邻域效果。
3. **第三阶段才上 OFX**：为了颗粒、光晕、眩光这些空间/时间效果。这时最大的问题不是算法，是 **GPU API 不匹配**（Resolve 用 CUDA/OpenCL/Metal，引擎是 Vulkan）和 **色彩管理边界**。
4. **"锁死一个胶片"不是把滑块焊死**，而是：固定 film/paper/enlarger 参数 + 固定曝光锚 + 固定 grain/halation + 一张版本化的 LUT/PowerGrade。每镜头只允许在 LUT 之前做曝光/白平衡微调。
5. **最大的四个风险**：色彩管理双重转换、颗粒的时间稳定性、4K 实时性能、GPL/CC BY-SA 许可。

---

## 1. 先确认这 8 件事

没有这 8 个答案，计划只能写成分支。

| # | 问题 | 为什么决定架构 |
|---|---|---|
| 1 | 交付形态：LUT / PowerGrade / DCTL / OFX？ | 决定开发量和能否实时 |
| 2 | 相机与 log：S-Log3、V-Log、LogC3/4、C-Log3、N-Log、RWG/Log3G10？ | 每条 log 曲线的解码和色域都不同 |
| 3 | 分辨率/帧率：1080p、4K、6K？24/25/30/60？ | 决定性能预算 |
| 4 | SDR 还是 HDR 交付？ | 引擎的 EDR 不是 HDR，HDR 要另做 |
| 5 | 必须要有颗粒/光晕吗？ | 没有 → LUT 就够；有 → 必须 OFX |
| 6 | 商业发行还是自用/开源？ | GPL 和 CC BY-SA 的边界 |
| 7 | Resolve 版本（18/19/20）与 GPU（NVIDIA/AMD/Intel） | OFX 宿主行为、CUDA/OpenCL 选择 |
| 8 | "锁死"的目标：哪款胶片、哪款相纸、什么观看条件？ | 决定 LUT 的烘焙目标 |

**建议先按这组假设推进**（可改）：S-Log3 / V-Log 两种、4K 24p、SDR Rec.709 交付、颗粒和光晕都要、自用 + 开源、Resolve 19/20、NVIDIA。

---

## 2. 三种集成形态

| | 3D LUT | DCTL | OFX 插件 |
|---|---|---|---|
| 能做什么 | 固定变换 | 逐像素数学 | 任意，含邻域/时间 |
| 颗粒/光晕 | ❌ | ❌（不能读邻域） | ✅ |
| 实时性 | ✅ 最好 | ✅ 好 | 看实现 |
| 开发量 | 小（烘表 + 验证） | 中 | 大 |
| 主要风险 | 不能外推、不能加效果 | 受 DCTL 语言限制 | GPU 上下文、色彩管理、打包 |
| 适合 | 锁 look、交付 | 快速迭代色彩 | 完整胶片模拟 |

**推荐路径**：LUT 先落地 → DCTL 做可交互版本 → OFX 补空间效果。不要反过来。

**注意**：引擎现有的 `export_di` 也会出 `.cube`，但它的定义域是**负片密度**（按 print LUT 的轴归一化到 0–1），不是 log 视频码值，不能直接套在 Resolve 的 log 素材上。视频用的 LUT 必须重新烘：定义域是 log code value，值域是交付色彩空间。

---

## 3. 色彩链路设计

### 3.1 数据流

```
Resolve clip（log 编码）
  │
  ├─ [A] 输入变换：log 解码 → 相机线性 → XYZ → 线性 ProPhoto (D50)
  │      曝光锚：把 18% 灰的 code value 映射到 0.184
  │
  ├─ [B] 胶片链：上采样 → 曲线 → DIR → 颗粒 → 光晕
  │
  ├─ [C] 印相链：放大机 → 相纸 → 扫描 → XYZ → RGB
  │
  └─ [D] 输出变换：ProPhoto → 时间线/交付空间（Rec.709 / P3 / HDR）
```

### 3.2 关键决策：插件做哪一段

三种切法：

1. **插件全包**（A+B+C+D）：用户只选"胶片 + 相纸 + 输入色彩空间 + 输出色彩空间"。最省心，但和 Resolve 的色彩管理最容易打架。
2. **插件只做 B+C**：前后各用一个 CST 节点。边界清楚，但要求用户会设 CST，且 CST 的中间空间必须和插件约定一致（建议线性 ProPhoto 或 ACES AP1）。
3. **LUT 全包**：把 A+B+C+D 烘进一张表，Resolve 只做 LUT。最简单，但没有空间效果。

**建议**：MVP 用 3；DCTL 用 1（点运算全包）；OFX 用 1，但提供"我已在线性空间"的开关。

### 3.3 输入变换的四个子问题

| 子问题 | 说明 | 建议 |
|---|---|---|
| log 解码 | 每条 log 曲线不同，且分全范围/合法范围 | 用官方曲线；先用 3 条主流（S-Log3、V-Log、LogC3） |
| 色域 | 相机 gamut → XYZ → ProPhoto | 用相机厂商矩阵；不要拿 Rec.709 矩阵凑 |
| 白点 | 相机 WB 已在解码里；引擎再适应到 D55 | 输入保持相机白点，引擎内部做 CAT；或先统一到 D50 |
| 曝光锚 | 18% 灰在 log 里的 code（如 S-Log3 约 41%）→ 0.184 | 必须固定，不能逐帧自动测光 |

### 3.4 输出变换

- 引擎输出是 **ProPhoto RGB、γ1.8 编码**；Resolve 时间线通常是 Rec.709 γ2.4，或 DaVinci Wide Gamut/Intermediate。
- 不要在插件里输出 ProPhoto 却让 Resolve 当 Rec.709 解释——这是最常见的"看起来灰/偏"的原因。
- 交付 SDR 时，LUT 直接烘到 Rec.709；交付 HDR 时，需要另做 tone mapping（引擎的 EDR 不是 HDR）。

### 3.5 节点位置（建议）

```
Log 素材 → CST（Log → 线性，相机色域） → [插件/LUT] → CST（线性 → Rec.709） → 调色/输出
```

或者：

```
Log 素材 → [插件：内部解码 + 胶片 + 输出] → 调色/输出
```

两种只能选一种，**绝不允许**插件前后各做一次 Log→Linear 或 Linear→Rec.709。

---

## 4. 疑难点清单

按"最可能让你返工"的顺序排。

### A. 色彩与输入

**A1. log 不是"一条曲线"，是一族曲线**
每条 log 有全范围/合法范围、有无 toe、厂商 LUT 的预期。解错一条，后面全错。对策：先做 3 条，逐条用灰卡和色卡验证。

**A2. 相机色域不是 Rec.709**
S-Gamut3.Cine、V-Gamut、AWG 各不相同。拿 Rec.709 矩阵去解，肤色会偏。对策：用厂商矩阵，或统一到 ACES AP0/AP1 再进插件。

**A3. 曝光锚会"呼吸"**
如果插件里开了自动测光，镜头之间亮度会跳。对策：**固定曝光锚**，只允许在插件前做手动曝光 trim；自动测光只用于"建议"，不参与渲染。

**A4. 视频的高光余量比胶片大**
log 可能带 8–10 stop，胶片+相纸只有 5–6 stop。对策：决定"谁负责压高光"——场景置位（胶片前）还是输出 tone mapping（胶片后）。不要两头都压。

**A5. 双重色彩管理**
Resolve 的 CST + 插件的输入/输出变换 + 时间线色彩管理，任何一处重复都会偏。对策：画一张"唯一变换表"，每一段只允许一个 owner；在插件里加"Bypass"开关用于排查。

**A6. EDR ≠ HDR**
引擎的 EDR 是印相的可编辑性映射，不是 HDR 输出。对策：SDR 交付先用它；HDR 另立项目。

### B. 时间与运动

**B1. 颗粒必须逐帧变化，且可复现**
真实胶片颗粒每帧都不同；但同一帧重渲染必须一致。对策：seed = 帧号（+ 镜头 ID），不要用随机数。

**B2. glare 未播种会闪**
引擎的 glare 是未播种的 lognormal 场，静止图看不出来，视频会"沸腾"。对策：视频路径禁用 glare，或改成按帧号播种。

**B3. 自动曝光会"呼吸"**
逐帧测光会让亮度随画面内容变化。对策：固定 EV；或每镜头解一次，不逐帧。

**B4. 快门/运动模糊不是颗粒**
不要用运动模糊去"模拟胶片感"；它们是两件事。对策：运动模糊交给 Resolve/相机，颗粒只做颗粒。

**B5. 重渲染一致性**
Resolve 可能因为缓存、代理、后台渲染重复请求同一帧。对策：所有随机源都由帧号决定；不要依赖"上一帧的状态"。

### C. 空间与分辨率

**C1. 光晕是无界支撑，不能 tiling**
引擎的 halation 有很长的尾（指数尾 + 多次反射），OFX 的 tile 渲染会在边界出缝。对策：`supportsTiles = false`，整帧渲染；或做带 halo 的 tile（复杂）。

**C2. 颗粒的 µm 尺度 vs 分辨率**
颗粒按 µm 定义，像素尺寸随分辨率变。2K 和 4K 必须给对"画幅 + 帧宽"，否则 4K 的颗粒会变细。对策：把片门尺寸、帧宽作为参数，不要写死像素 σ。

**C3. 画幅不是传感器尺寸**
135 胶片 36×24 mm，Super35 24.9×18.7 mm，全画幅 36×24 mm。对策：给"胶片格式"一个明确枚举，不要用"分辨率"反推。

**C4. 代理/半分辨率**
Resolve 可能在代理上预览、全分辨率渲染。对策：所有空间效果按"整帧比例"缩放，而不是按像素常数。

**C5. 边界/裁切/ROI**
OFX 可能只请求画面的一部分（ROI）。对策：无界效果强制整帧；点运算可以支持 ROI。

### D. 性能

**D1. 4K 24p 的预算是 41.7 ms/帧**
早期规划参考了上游 M3 Max 上 45 MP 的 Metal 单图耗时。Resolve 的 4K 帧率
取决于插件所在显卡、节点设置、帧传输和宿主编解码，需要用固定素材实测。
[历史 Metal 测量条件](../ARCHITECTURE.md#87-speed-and-size-measured)

**D2. 81 波长 × 2 次积分 + 多 pass 带宽**
每像素约 500 flops，4K24 约 100 GFLOP/s，现代 GPU 能算；真正的瓶颈是十几个 pass 的显存带宽和每帧的 setup 开销。

**D3. setup cache 是救命稻草**
`tc_lut`、`C_max`、曲线表都很贵，必须按（film, paper, 参数）缓存；视频里每帧都重建会直接卡死。

**D4. Resolve 的 GPU 上下文不是 Vulkan**
Resolve 的图像后端是 CUDA/OpenCL/Metal；OFX 插件通常也在这三者里选。Vulkan 引擎要么 CPU 跑，要么做 Vulkan↔CUDA/OpenCL 的外部内存互操作（复杂、易碎），要么把 kernel 重写到 CUDA/OpenCL。**这是 OFX 阶段最大的工程量。**

### E. Resolve / OFX 集成

**E1. OFX host 传给你的色彩空间是不透明的**
不同 Resolve 版本、不同色彩管理设置下，插件拿到的可能是时间线空间、线性、或 log。对策：先写一个 passthrough OFX，把像素值和已知色卡对比，**实测**出宿主行为，再定架构。

**E2. GPU API 不匹配**
同上 D4。对策：MVP 用 CPU（float32），只求正确；性能阶段再选 CUDA 或 OpenCL。

**E3. tiling / ROI 契约**
OFX 会问插件能不能分块。无界效果必须拒绝。对策：`kOfxImageEffectPropSupportsTiles = 0`；接受整帧的内存代价。

**E4. 32-bit float、alpha、premult**
视频帧可能是 10/12 bit 整数、带 alpha、premultiplied。对策：统一转 float32，明确 alpha 处理（胶片链不产生 alpha，直接透传）。

**E5. 安装路径与版本**
Windows 常见路径是 `C:\Program Files\Common Files\OFX\Plugins`，Resolve 也会扫自己的 Support 目录；不同版本对 OFX API 版本要求不同。对策：提供安装器，写明支持的 Resolve 版本，做启动自检。

**E6. 参数、预设、Undo/Redo、多实例**
OFX 的参数系统要正确声明（范围、默认、可动画）；多实例不能共享可变全局状态。对策：每个实例一个 session；参数变更走 OFX 的 set/get。

### F. 工程与许可

**F1. GPL 传染**
引擎是 GPL-3.0-or-later。把引擎链接进 OFX 插件，插件通常也要 GPL，并随二进制提供源码。**闭源商业插件不可行**，除非拿到版权方另行授权。

**F2. CC BY-SA 数据**
28 个 profile 和 print LUT 是 CC BY-SA 4.0；改过的数据要同样许可，署名要保留。烘出来的 LUT 是否算衍生作品，需要法务确认。

**F3. 商标**
"SpektraLab" 名称和图标不能用于第三方发行版（README 有明确说明）。对策：换名、换图标，注明"基于"。

**F4. Windows 构建链**
引擎当前用 MinGW 构建；OFX SDK 通常配 MSVC。对策：插件外壳用 MSVC，引擎编成 C ABI 的 DLL（`extern "C"`），两边只通过 C ABI 交互；或者统一到 MSVC 重编引擎。

### G. 产品与工作流

**G1. "锁死"与"每镜头微调"的边界**
锁死的是 look，不是曝光。对策：LUT 之前允许曝光/白平衡 trim；LUT 之后只允许整体强度。

**G2. 和 Dehancer / FilmConvert / Resolve 内置胶片 LUT 的差异**
差异在"光谱 + 负片/相纸两次成像 + 物理颗粒/光晕"，不在"更多滑块"。对策：用同一段素材做 A/B，用色卡和肤色说话，不靠营销词。

**G3. 版本管理**
LUT、参数、Resolve 版本、输入变换任何一项变了，look 就变了。对策：look bible（版本号 + 参数 JSON + 参考帧 + 校验和）。

### 风险 Top 8

| 风险 | 可能性 | 影响 | 缓解 |
|---|---|---|---|
| 双重色彩管理 | 高 | 高 | 唯一变换表 + bypass + 先实测宿主空间 |
| GPU API 不匹配（Vulkan vs CUDA/OpenCL） | 高 | 高 | 先 CPU/DCTL；Vulkan 互操作只做 spike，不写进主计划 |
| 4K 实时达不到 | 高 | 中 | 预览降分辨率；最终渲染离线；LUT 路径兜底 |
| 颗粒闪烁 | 中 | 高 | seed = 帧号；禁用未播种的 glare |
| 光晕 tiling 出缝 | 中 | 中 | `supportsTiles = false`，整帧渲染 |
| 许可不可行 | 中 | 高 | 先定开源/授权，再写代码 |
| log/色域解错 | 中 | 高 | 三条 log 逐条用灰卡/色卡验证 |
| LUT 不能表达颗粒 | 确定 | 中 | 接受（锁色）或上 OFX（完整） |

---

## 5. 总体计划

按"先证明色彩，再证明实时，最后证明产品"排。

### M0 · 需求与基线（1 周）

- 确认 §1 的 8 个问题。
- 选 2 款胶片 + 1 款相纸作为"锁死"目标。
- 准备 3 段 log 素材：灰卡、色卡、真实场景（肤色/天空/高光）。
- 产出：一页需求 + 验收标准（ΔE、帧率、支持格式）。

**出门条件**：知道要交付什么、给谁、在什么机器上跑。

### M1 · LUT 生成器（2–3 周）

- 写一个离线工具：生成 33³/65³ 的 **log 网格图像**（每个格子一个 code value）→ 解码到线性 ProPhoto → 用 `spk_open` / `spk_reprint` 跑完整印相 → 读回像素 → 写 `.cube`。
- 复用引擎的 C ABI，不重复实现色彩；LUT 的每一格都是一次真实的引擎渲染，所以颗粒/光晕要么关掉，要么固定在某个 seed（LUT 不能表达随机效果）。
- 支持 S-Log3 / V-Log / LogC3 三条输入，Rec.709 / P3 两个输出。
- 产出：每个（胶片, 相纸, 输入, 输出）一张 LUT + 一张验证图。

**出门条件**：LUT 在 Resolve 里应用后，灰卡/色卡的 ΔE 在可接受范围（建议 ≤3，肤色 ≤2.5），无 banding。

### M2 · Look 锁定与验证（2 周）

- 用 LUT 跑完整段素材，确认：高光滚降、肤色、天空、混合光。
- 定"曝光锚"和"每镜头 trim"规则。
- 产出：look bible v1 + PowerGrade + 对比片。

**出门条件**：三位不同的人看同一段素材，能指出"这是同一款胶片"。

### M3 · DCTL 原型（2–3 周，可选）

- 把点运算（解码、曲线、矩阵、色域映射）写成 DCTL，验证 GPU 实时性。
- 不支持颗粒/光晕；用于快速迭代色彩。
- 产出：一个可调的 DCTL 版本 + 性能数字（1080p/4K 每帧毫秒）。

**出门条件**：4K 预览 ≥ 24 fps，或明确知道差多少。

### M4 · OFX MVP（4–6 周）

- CPU float32 实现，先求正确：输入变换 + 胶片 + 印相 + 输出变换。
- `supportsTiles = false`；单实例；参数走 OFX。
- 产出：Windows OFX 插件 + 安装脚本 + 已知问题清单。

**出门条件**：4K 单帧渲染 ≤ 2 s；与 LUT 版本逐像素接近（ΔE ≤ 1）。

### M5 · 空间/时间效果与性能（6–10 周）

- 颗粒（帧号 seed）、光晕（整帧）、眩光（可选，播种）。
- 性能：CPU → CUDA/OpenCL 移植，或 Vulkan 互操作（先做 spike 评估）。
- 产出：可 real-time 预览的版本（目标 1080p ≥ 24 fps，4K ≥ 12 fps 预览）。

**出门条件**：静止镜头无闪烁；颗粒在 2K/4K 下尺度一致；4K 渲染可接受。

### M6 · 打包、许可、QA（3–4 周）

- 安装器、签名、版本检查、日志。
- GPL 源码包 / CC BY-SA 署名 / 商标替换。
- 回归测试矩阵（Resolve 版本 × GPU × 格式）。

**出门条件**：干净机器一键安装；许可文件齐全；崩溃有日志。

**总量级**：M0–M2 约 5–6 周（能交付 LUT）；M0–M4 约 12–16 周（能交付点运算插件）；M0–M6 约 20–28 周（完整胶片模拟）。

---

## 6. 参考架构

```
┌─ ofx plugin (MSVC DLL) ──────────────────────────────┐
│  OfxPlugin entry points                              │
│  ├─ ParamModel      胶片/相纸/曝光/颗粒/输入输出空间   │
│  ├─ InputTransform  log decode + gamut → linear       │
│  ├─ FilmSession     engine C ABI (spk_*)              │
│  │    ├─ setup cache (per film/paper/params)          │
│  │    └─ render (full frame, float32)                 │
│  ├─ OutputTransform linear → target space             │
│  └─ FrameSeed       frame number → grain/glare seed   │
└──────────────────────────────────────────────────────┘
        │ C ABI (extern "C", no exceptions)
┌─ engine (GPL) ───────────────────────────────────────┐
│  core/ pipeline/ gpu/ shaders/  (Vulkan or CPU)      │
└──────────────────────────────────────────────────────┘
```

**参数表（建议）**：

| 参数 | 类型 | 说明 |
|---|---|---|
| film_stock | enum | 胶片 |
| print_stock | enum | 相纸（或 No Print） |
| input_space | enum | S-Log3 / V-Log / LogC3 / Linear |
| input_gamut | enum | S-Gamut3.Cine / V-Gamut / AWG / Rec.709 |
| exposure_trim | float | LUT 前的曝光微调（stop） |
| output_space | enum | Rec.709 / P3-D65 / ProPhoto |
| grain_amount | float | 0–1 |
| halation_amount | float | 0–4 |
| quality | enum | draft / preview / final |

---

## 7. 验证方案

### 7.1 客观

- 灰卡：18% / 90% / 2% 的 Y 与目标偏差。
- 色卡：24 色 ΔE2000，报告 mean / p95 / max。
- 渐变：0–100% 灰阶，查 banding。
- 饱和扫：色相 0–360，查色相旋转和裁剪。
- 时间：静止画面连续 100 帧，帧间差应只有颗粒（seed 决定），无低频闪烁。

### 7.2 主观

- 肤色（三种光源）、天空、高光（灯/窗）、混合光。
- 与参考胶片扫描并排；与 Dehancer/FilmConvert 并排（只作 sanity，不作目标）。

### 7.3 性能

- 1080p / 4K / 6K，draft / preview / final 各测一次。
- 记录 CPU/GPU 占用、显存峰值、首帧 vs 稳态。

---

## 8. 许可与商业

| 资产 | 许可 | 影响 |
|---|---|---|
| 引擎代码 | GPL-3.0-or-later | 链接即传染；二进制需附源码 |
| 28 个 profile / print LUT | CC BY-SA 4.0 | 署名 + 相同方式共享；烘出的 LUT 是否衍生需法务确认 |
| 产品数据（黑白 profile） | 产品自有 | 需授权 |
| 名称/图标 | 商标 | 第三方发行需换名换标 |

**三条路**：

1. **开源插件**（GPL）：最省事，和项目许可一致；商业化靠服务/支持。
2. **闭源商业插件**：需要版权方另行授权（引擎 + 数据 + 商标），否则不可行。
3. **净室重写**：不复制代码，只参考论文/公开数据；工作量大，且 profile 数据仍有 CC BY-SA 约束。

---

## 9. 未来两周能做的三件事

1. **烘一张 LUT**：用现有引擎把 S-Log3 → Rec.709 的 33³ LUT 跑出来，在 Resolve 里套一段素材，先看"像不像"。
2. **测宿主色彩空间**：写一个 passthrough OFX（或找一个现成插件），在 Resolve 里确认插件拿到的像素是线性还是时间线空间。
3. **定 look bible v0**：选一款胶片 + 一款相纸，拍/找 3 段素材，定曝光锚和验收标准。

---

## 10. 决策记录（每改一次填一行）

| 日期 | 决策 | 理由 | 影响 |
|---|---|---|---|
| 2026-11-04 | 输入定为 V-Log，交付 SDR Rec.709，自用 + 开源，暂不做商业许可 | 用户确认 | 砍掉 HDR、多相机矩阵、闭源授权三条线 |

---

## 11. 已确认范围与 v1 修订（2026-11-04）

### 11.1 范围

| 项 | 决定 | 影响 |
|---|---|---|
| 输入 | **V-Log**（待确认是 V-Log 还是 V-Log L） | 只需一条 log 曲线 + V-Gamut 一套矩阵 |
| 输出 | **SDR Rec.709**（建议 BT.1886，γ2.4） | 不做 HDR、不做 EDR 交付 |
| 用途 | 自用优先，之后开源 | 可以先跳过安装器/签名/多版本兼容 |
| 许可 | 暂不考虑商业方案 | 仍需遵守 GPL 与 CC BY-SA 的基本义务（开源即满足大部分） |

### 11.2 这带来的简化

- 不需要多相机输入矩阵，也不需要 HDR tone mapping；
- 不需要闭源授权谈判；
- 不需要为 Resolve 多版本做完整兼容矩阵，先锁定你机器上的版本；
- LUT 路径的性价比最高：**先不写插件也能交付 80% 的效果**。

### 11.3 仍然待确认的三件事

1. **V-Log 还是 V-Log L？** GH / Lumix 常见的是 V-Log L，Varicam / Box 是完整 V-Log；两者的灰阶映射和高光余量不同，LUT 必须按实际的那条烘。**这条错了，曝光和对比会整体偏。**
2. **分辨率/帧率**：4K 24/25/30？决定 OFX 阶段的性能目标（LUT 阶段不受影响）。
3. **颗粒/光晕**：必须用引擎的物理模型，还是 ResolveFX 的 Film Grain / Halation 也能接受？如果是后者，可以完全不写 OFX。

### 11.4 v1 修订计划

| 阶段 | 时间 | 交付 | 说明 |
|---|---|---|---|
| A · LUT | 2 周 | V-Log → Rec.709 的 33³/65³ `.cube` | 一张表对应一组（胶片, 相纸） |
| B · Look 锁定 | 1 周 | look bible v1 + PowerGrade + 对比片 | 定曝光锚、trim 规则 |
| C · 可选 OFX | 视需求 | 只在需要引擎颗粒/光晕时做 | 否则用 ResolveFX 补 |

### 11.5 v1 的 LUT 规格

- **定义域**：**ACEScct**（推荐），不是线性——线性的高光会超过 1.0，被 LUT 的 0–1 定义域裁掉，胶片肩部就没了；
- **值域**：Rec.709，BT.1886 γ2.4 编码；
- **网格**：33³ 起步，验证后升 65³；
- **烘焙设置**：grain / halation / glare 全关（LUT 不能表达随机与邻域效果）；
- **胶片/相纸**：先试两组——
  - `kodak_portra_400` + `kodak_portra_endura`（静态照片感，肤色柔）；
  - `kodak_vision3_250d` + `kodak_2383`（电影负片 + 放映拷贝，视频更常见）。

烘焙的每一步（每个格子）：

```
ACEScct code
  → ACEScct 解码 → 线性 ACEScg
  → 引擎（io.input_color_space = "ACEScg", input_cctf_decoding = false）
  → 引擎输出 ProPhoto encoded
  → 转 Rec.709 / BT.1886
  → 写进 .cube
```

这样 V-Log 的解码完全交给 Resolve 的 CST，我们不用手抄 Panasonic 曲线，也不会在 LUT 里丢高光。

### 11.6 Resolve 里的接法（v1）

```
Clip（V-Log / V-Gamut，Clip Attributes 设对）
  → CST：V-Log / V-Gamut → ACEScg / ACEScct
      Tone Mapping = None，Gamut Mapping = None
  → LUT 节点（v1 的 .cube，定义域 ACEScct）
  → 调色
  → 输出 Rec.709
```

- 项目用 **DaVinci YRGB**（关闭自动色彩管理）时最可控；
- **只允许一次 Log→Linear**：CST 做解码，LUT 里不要再解一次；
- 不要用"线性 ACEScg"直接进 LUT——超过 1.0 的高光会被裁，除非你的 LUT 工具支持 0–4 的定义域（多数 .cube 工作流不支持）。

### 11.7 开源时的最小合规

- 引擎 GPL-3.0-or-later：如果分发插件二进制，附上对应源码；
- profile CC BY-SA 4.0：保留署名与许可文本；改过的数据要同样许可；
- 不要用 "SpektraLab" 名称/图标发行第三方版本；
- 产品自有的 4 个黑白 profile 不在 CC BY-SA 里，开源版先不用它们。
