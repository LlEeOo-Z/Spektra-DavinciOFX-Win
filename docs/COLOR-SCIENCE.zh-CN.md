# 色彩科学实现链路

> **对象**：SpektraLab（macOS 产品）与它内置的 `spektrafilm` C++ 引擎。
> **依据**：[ARCHITECTURE.md](../ARCHITECTURE.md)（§1 物理模型、§7.5 色彩链、§8 引擎）、[AGENTS.md](../AGENTS.md)（陷阱与实测）、[API-SPEC-callable-render-service.md](../API-SPEC-callable-render-service.md)（§11–§16 的线上字段）、[README.zh-CN.md](../README.zh-CN.md)、[PRD/PRD-v1.4.0.md](../PRD/PRD-v1.4.0.md)、[engine/PORT_NOTES.md](../engine/PORT_NOTES.md)、[engine/WINDOWS.md](../engine/WINDOWS.md)、[engine/WINDOWS_FEATURE_COVERAGE.md](../engine/WINDOWS_FEATURE_COVERAGE.md)、[desktop/PARITY.md](../desktop/PARITY.md)、[modern_UI/Spektrafilm/README.md](../modern_UI/Spektrafilm/README.md)，以及 `engine/src/` 源码。
> **约定**：λ 为 380–780 nm、5 nm 步长的 **81 个采样**；D 为密度（胶片按 status-M、相纸按 status-A 测量）；"实测"指文档记录或本文从 profile JSON 计算出的数值，"设计"指代码表达的意图。行号指向本仓库当前快照。
> **范围**：以 macOS/Metal 链路为准；Windows/Vulkan 后端的差异单列 §11。
> **配套读物**：从零开始的入门版见 [COLOR-SCIENCE-PRIMER.zh-CN.md](COLOR-SCIENCE-PRIMER.zh-CN.md)。

**目录**：0 一页纸 · 1 全局图 · 2 设计公理 · 3 数据基座 · 4 入口 · 5 光谱上采样 · 6 特征曲线 · 7 负片显影（DIR/颗粒/光晕）· 8 印相（放大机/相纸/扫描/LUT）· 9 输出（XYZ/色域/EDR/CCTF）· 10 Layer 2 · 11 后端差异 · 12 常量速查 · 13 测量与坑 · 14 实验路径 · 15 文档地图 · 16 术语表 · 17 收尾

---

## 0. 一页纸

1. 这是一个**物理过程模拟器**，不是滤镜。颜色来自"场景光 → 胶片乳剂 → 负片染料密度 → 放大机 → 相纸染料 → 扫描"这条链，而不是某个创意 3D LUT。
2. 引擎内部**没有 RGB 工作空间**。入口是线性 ProPhoto，出口是编码 ProPhoto；中间只有光谱、log 曝光、密度。
3. 光谱是 **81 个波长**；胶片/相纸 profile 给出的是**每层的 spectral sensitivity、染料通道密度、片基密度、特征曲线**，不是色彩矩阵。
4. 每像素不保存光谱：81 个波长只在寄存器里活一趟（3 进 3 出），这是 45 MP 全图 0.87 s 的前提之一。
5. 一条链上有三个"色彩决策点"：**Hanatos 上采样**（RGB→胶片曝光）、**DIR 成色剂**（层间串扰）、**扫描 + CAM16 色域压缩**（密度→输出 RGB）。
6. 18% 中灰（linear 0.184）是整条链的锚：测光、胶片曲线、相纸探针都以它为基准。
7. 模拟（Layer 1）与调色（Layer 2）严格分层：调色在编码后的 ProPhoto 上做，一个 Metal pass，<1 ms。
8. 已知最反直觉的一处：相纸配平的探针灰是 **sRGB 灰**，不是输入空间的灰（§8.2）。
9. 色彩宽容度比色调宽容度窄：约 **4.2–4.4 stop** vs **5.66 stop**（§13.2）。
10. 做实验前必须关掉 glare（未播种）与 grain，否则测到的是随机场。

---

## 1. 全局图

```
 scene radiance（线性 ProPhoto float32，来自 Core Image 解码）
   │
   │  preprocess：input_cast · decode_input(休眠) · geometry · auto_exposure
   ▼
 [1] 场景置位（可选）           scene_latitude：把场景两端压进介质
 [2] 曝光补偿                  exposure_compensation_ev（胶片侧）
 [3] 光谱上采样                RGB → (tc,b) → 192×192×3 LUT × b
   │                           = 三层乳剂曝光 E_R, E_G, E_B
   │
   │  （可选，之后、log 之前：高光提升/headroom → 片边、日期 → 镜头模糊 → 光晕）
   ▼
 [4] log10(E)                  log_e_film
 [5] 特征曲线                  D = f(logE)           → 负片染料密度
 [6] DIR 成色剂                3×3 抑制 + 空间扩散，改写 logE 后再查曲线
 [7] 颗粒                      Poisson 粒子 / 染料云 / 微结构
   ▼
 [8] 放大机                    I_enl = SPD × 二向色滤色片
 [9] 相纸曝光                  E_p = ∫ T(λ)·I_enl(λ)·S_paper(λ)
 [10] 相纸曲线                 D_p = g(logE_p)       → 相纸染料密度
 [11] 扫描                    XYZ = ∫ T_p(λ)·I_view(λ)·CMF(λ) / norm
 [12] XYZ → RGB                CAT02 适应到观察光源 → 输出空间线性 RGB
 [13] 色域压缩                 CAM16-UCS：亮度肩 + 色度 knee
 [14] EDR（可选）              相纸 profile 的实测 Y 映射，仍是 SDR
 [15] CCTF                     ProPhoto γ1.8 → 输出编码值
   ▼
 Layer 2（App）：白平衡 · 曝光/对比/亮度 · 高光阴影 · 黑白点 · 饱和 · 色彩平衡 · 曲线 · 暗角
   ▼
 画布（ProPhoto 标记，ColorSync 转显示） / 导出（一次变换到目标空间）
```

图中省略的旁路：`scanning.glare`（在 **XYZ** 上加一层观察光源色的雾，未播种）、`scanner_blur` / `unsharp`（扫描仪镜头与锐化）、黑白校正、对比度蒙版（替代 `enlarger_spectral` 的另一种印相曝光）。

同一张图见 [ARCHITECTURE.md:71](../ARCHITECTURE.md#L71) 与 [ARCHITECTURE.md:345](../ARCHITECTURE.md#L345)。

---

## 2. 设计公理

这五条决定了后面所有实现细节，违背它们会被视为 bug 而不是风格问题。

| # | 公理 | 后果 |
|---|---|---|
| A1 | **不要为了修渲染问题去污染材料模型** | profile 只描述"介质能做什么"；场景置位在胶片前，输出余量在印相后，最终 look 在 Layer 2 |
| A2 | **颜色是光谱的积分，不是 RGB 的矩阵** | 引擎内部无 RGB 工作空间；81 λ 是唯一的色彩表示 |
| A3 | **每个像素不物化光谱** | 光谱轴只在寄存器；LUT 在 setup 阶段把 81 λ 折叠掉 |
| A4 | **一个工作空间，每个目的地只转换一次** | 进 ProPhoto、出 ProPhoto；显示交给 ColorSync，导出做一次 CAM16 |
| A5 | **数值精度是产品的一部分** | float32 工作精度、禁 fast-math、`spk_math_probe` 拒绝启动 |

A5 的机制：`engine/build.sh` 用 `-fmetal-math-mode=safe -fmetal-math-fp32-functions=precise` 编译 kernel，不让 Xcode 的 `MTL_FAST_MATH` 污染；`spk_math_probe` 计算 `a*b − a*b`，在 fast-math 下会是 0，引擎据此拒绝启动（[ARCHITECTURE.md:572](../ARCHITECTURE.md#L572)）。

---

## 3. 数据基座

### 3.1 两条轴

| 轴 | 范围 | 采样 | 用途 |
|---|---|---|---|
| 波长 λ | 380–780 nm | 81（5 nm） | 光谱灵敏度、染料密度、光源 SPD、CMF |
| log 曝光 | −3 … +4 | 256 | 胶片/相纸特征曲线 |

波长轴被写死：`profile.cpp` 拒绝任何不是 81 点的 profile（[profile.cpp:75](../engine/src/core/profile.cpp#L75)）。曲线轴由 profile 自带（`log_exposure`），引擎只要求 ≥2 点、形状 `(K,3)`。

### 3.2 一个 profile 里有什么

`ProfileData`（[profile.hpp:48](../engine/src/core/profile.hpp#L48)）：

| 字段 | 形状 | 含义 |
|---|---|---|
| `wavelengths` | 81 | 380…780 |
| `log_sensitivity` | 81×3 | 每层乳剂的光谱灵敏度，**log10**；这就是"相机" |
| `channel_density` | 81×3 | 每层染料在每波长的单位密度（胶片 status-M，相纸 status-A） |
| `base_density` | 81 | 片基 + 灰雾（负片的橙 mask 就在这里） |
| `midscale_neutral_density` | 81 | 中灰中性轴的密度（可选） |
| `log_exposure` | 256 | 曲线横轴 |
| `density_curves` | 256×3 | 特征曲线（原始测量） |
| `density_curves_layers` | 256×3×3 | 每个 sub-layer 的曲线（颗粒模型用） |
| `density_curves_model` | 3 通道 × 3 层 | CDF 拟合：centers / amplitudes / sigmas |
| `hanatos2025_adaptation_window_params` | 4 或 8 | 胶片自己的光谱带通窗（erf4 / logiflex8） |
| `hanatos2025_adaptation_surface_params` | 3×15 | 四次多项式修正曲面（±2 stop，p[0] 未用） |
| `edr_tone_map` | 可变 | 仅相纸：常规 Y → EDR Y 的实测映射 |

`info` 里还有 `type`（negative/positive）、`antihalation`（strong/weak/no）、`reference_illuminant`（负片通常 D55）、`viewing_illuminant`（相纸 D50）、`target_print` 等。

### 3.3 Portra 400 的实测数字（本机从 JSON 计算）

| 项 | R | G | B |
|---|---|---|---|
| 灵敏度峰值波长 | 645 nm | 545 nm | 400 nm（蓝层吃紫外） |
| 峰值 log 灵敏度 | −0.237 | −0.388 | −0.421 |
| Dmax（logE=+4） | 1.990 | 1.798 | 2.162 |
| D(logE=0，18% 灰的约定位置) | 0.687 | 0.704 | 0.864 |

片基密度：480 nm 处 **0.764**、550 nm **0.602**、650 nm **0.194** —— 蓝端吸收强，这就是负片的橙色 mask，也是扫描时蓝通道噪声高的物理原因。

通道染料密度（每单位密度）：650 nm 时 R=1.068、G=0.004；550 nm 时 G=1.261、R=−0.038；480 nm 时 B=0.802、G=0.170。**负值**是真实的：染料在非主吸收区会有轻微"负密度"（测量/拟合的结果），所以代码里没有任何 `max(0, ·)` 夹紧。

曲线在 logE=−3 处的密度约为 −0.001（以 Portra 400 为例），在 setup 阶段会被 `D − min(D)` 归一化到 0（[profile.hpp:70](../engine/src/core/profile.hpp#L70)）。

### 3.4 烘焙常量

`engine/resources/spektrafilm_constants.bin`（约 9.4 MB）里是 CIE 1931 2° CMF、LMS、CAT 矩阵、各色彩空间的 RGB↔XYZ、标准光源 SPD、Hanatos 光谱表、各相纸的 print LUT、`C_max` 表等。生成脚本是 [engine/tools/bake_resources.py](../engine/tools/bake_resources.py)；读取器是 `core/blob.cpp`。

> 研究提示：`engine/tests/dump_setup.cpp` 会把引擎推导出的每个 setup 量导出成 `.dat + .idx`，比直接读 bin 方便。

---

## 4. 入口：解码、白平衡、测光

### 4.1 解码在引擎之外

macOS 用 Core Image 的 `CIRAWFilter` 解码（`boost 0`、不做色域映射、白平衡来自 sidecar），产出**线性 ProPhoto float32**；`ServiceIntegrationTests` 断言 `detected_input.input_color_space == "ProPhoto RGB"`、`input_cctf_decoding == false`（[modern_UI/Spektrafilm/README.md:181](../modern_UI/Spektrafilm/README.md#L181)）。

因此：

- 相机的白平衡、镜头校正属于**解码**，不属于引擎；改它们要重新解码再渲染。
- 引擎的 `preprocess.decode_input` 是休眠的，但代码保留：输入若是编码值（sRGB/ProPhoto TIFF），CCTF 必须在**门口**解掉（[nodes.metal:279](../engine/src/shaders/nodes.metal#L279)）。
- 门口解码不是洁癖：若把解码放到 auto-exposure 之后，增益会被乘进 gamma 编码的数据，ProPhoto 的等效增益变成 `g^1.8`，整张片静默错曝光（[AGENTS.md](../AGENTS.md) trap 11/12）。

### 4.2 自动曝光

中心加权测光（默认 `center_weighted`），在输入空间里用 `RGB→XYZ` 的 Y 行求亮度，得到 EV，再 `gain = 2^EV`。增益先窄化成 float32 再乘，保证与参考实现逐位一致（[pipeline.cpp:850](../engine/src/pipeline/pipeline.cpp#L850)）。

### 4.3 场景置位（Scene Latitude，RFC-023）

在 auto-exposure 之后、上采样之前，按"相对测光中灰的 stop"定义一条分段曲线：中灰附近恒等，两端各有 knee 和 room，roll-off 阶数 `m`，阴影抬升有 `max_lift` 上界。

- 轴上的标量可以是 `power`（默认，广义幂平均）、`y`（亮度）、`max`（最大通道）。
- **0 room = 该侧完全关闭**，节点不派发，渲染逐位不变。
- 提交的是**解算后的曲线**，不是 UI 的拉回量：换相纸不应让旧编辑重渲染（[API-SPEC:628](../API-SPEC-callable-render-service.md#L628)）。

它解决的是"场景动态范围 > 介质动态范围"的问题，而不是"调亮度"。

### 4.4 曝光补偿

`camera.exposure_compensation_ev` 是胶片侧的 gain（`node_exposure`）。**它不改变印相亮度**：放大机用同一个 EV 重新配平（§8.2），所以它改变的是"场景落在特性曲线的哪一段"——对比度、趾部与肩部的参与程度（[AGENTS.md](../AGENTS.md) trap 30）。想改亮度用 `enlarger.print_exposure`。

---

## 5. RGB → 胶片曝光：Hanatos 2025 上采样

代码：[hanatos.cpp:237](../engine/src/core/hanatos.cpp#L237)（构建 `tc_lut`）、[nodes.metal:109](../engine/src/shaders/nodes.metal#L109)（前端）、[nodes.metal:133](../engine/src/shaders/nodes.metal#L133)（查表）。

### 5.1 每像素做什么

```
XYZ = M_CAT16(ProPhoto → 胶片参考光源 D55) · RGB
b   = X + Y + Z
xy  = (X, Y) / b
tc  = triangle→square(xy)          # tx = (1−x)², ty = y/(1−x)
raw = Mitchell_bicubic(tc_lut, tc) · b
```

`triangle→square` 把光谱轨迹围成的三角形映射进单位方格，让 LUT 的采样网格与"可见色度"对齐；`tx=(1−x)²` 在 x 大的一侧导数更小，采样更密。

### 5.2 `tc_lut` 是怎么来的（setup 阶段，一次）

```
spectra_lut: 192 × 192 × 81        # 每个 (tc) 格子一条光滑光谱，烘焙常量
window(λ)                          # 胶片自带的光谱带通（可选）
tc_lut[i,j,m] = Σ_λ spectra[i,j,λ] · S_m(λ) · window_m(λ) / η_m
S_m(λ) = 10^(log_sensitivity[λ,m])          # NaN → 0
```

也就是说，**"相机"就是胶片本身**：profile 的 81×3 光谱灵敏度直接充当三层乳剂的响应。没有相机矩阵，没有"胶片模拟色彩矩阵"。

setup 阶段还会做两件可选修正：

1. **带通窗**（`adaptation_window_params`）：4 参数是两条 erf 边，8 参数是 logiflex 边（每通道中心可不同）；按通道归一化，保持白平衡。
2. **四次多项式曲面**（`adaptation_surface_params`）：在 (tc0−centre, tc1−centre) 上做 14 项多项式（无常数项），经 Hanika sigmoid 限到 ±2 stop，乘 `2^correction`。它补偿"三刺激值→光谱"的不唯一性。

若开了 `io.input_gamut_compress`，`tc_lut` 的索引还会被重映射（压缩的是**输入**色域），这样每像素路径保持与压缩无关。

**镜头上的彩色滤镜**（`camera.filter`，Wratten 8/11/12/15/21/25/47/58）也乘在这里：滤镜透过率乘以胶片灵敏度，再构建 `tc_lut`。滤镜因数按绿层在胶片参考光源下的比值给出，所以 18% 灰的曝光不变、彩色片保留滤镜的偏色；片边、雾、日期不经过镜头，用**不带滤镜**的灵敏度（`film_sensitivity_edge_`）。相机的 UV/IR 截止（`camera.filter_uv` / `filter_ir`）同理，按参考白逐通道归一化，避免截止改变白平衡。

### 5.3 为什么这很重要（也是它的误差来源）

- 三刺激值只有 3 个数，光谱有 81 维，重建必然欠定。`RGB→光谱→XYZ→RGB` 的往返在**每个色相**都有 1.7–3.8 dE 误差，紫/蓝紫最差（均值 3.07，色相往蓝偏约 6°）。这是结构性的，不是 bug（[AGENTS.md](../AGENTS.md) trap 13）。
- 这解释了一个反直觉事实：**带相机 profile 的 LUT 在紫色上可能比光谱重建更准**，因为它根本不建光谱。
- 胶片自己的带通窗和四次多项式曲面就是为压这个误差而存在的；两者都是可关的，关掉后 `parity_setup` 会看到差异。

---

## 6. 曝光 → 密度：特征曲线

```
logE = log10(max(E, 0) + 1e-10)          # spk_log10_guarded
x    = logE / density_curve_gamma        # 默认 1.0，范围 0.2–4.0
D    = interp_channel(x, curve_x, curve_y)
```

- 曲线是 256 点**线性插值**（`fast_interp` 语义），不是三次样条；`curve_inv` 是预先算好的斜率倒数，省一次除法（[nodes.metal:79](../engine/src/shaders/nodes.metal#L79)）。
- `density_curve_gamma` 整体拉伸/压缩曝光轴，是"片速/显影"的代理控制。
- 曲线在 setup 时做了 `D − min(D)` 归一化，所以 0 是"片基 + 灰雾之上"。
- 曝光轴有它自己的零点，不是 `log10(0.184)`：这套 profile 的约定是 **18% 灰 → raw ≈ 1**，也就是 `logE ≈ 0`（黑白 profile 的 metadata 写得很明确，Tri-X 写作 "grey 0.184 -> raw 1"；彩色 profile 沿用上游同一套标定）。Portra 400 在 `logE = 0` 的密度约为 0.687 / 0.704 / 0.864，这才是中灰在负片上的位置。

正片（`type: positive`）在 DIR 和颗粒里都会把密度取反（`dmax − D`），因为那些效应作用在**银**上，而正片的银密度与染料密度反相关。

---

## 7. 负片显影：DIR、颗粒、光晕

### 7.1 DIR 成色剂（interimage effect）

代码：[curves.cpp:114](../engine/src/core/curves.cpp#L114)（矩阵）、[curves.cpp:128](../engine/src/core/curves.cpp#L128)（改写曝光）、[pipeline.cpp:1278](../engine/src/pipeline/pipeline.cpp#L1278)（节点）。

```
D_k         = 曲线输出（负片）或 dmax_k − D_k（正片）
logE'_m     = logE_m − Σ_k (D_k ⊛ G)(x) · M[k,m]
D'_m        = f_m(logE'_m)            # 用"反解过的曲线"再插一次
```

`M` 由这些参数组成（[params.hpp:110](../engine/src/core/params.hpp#L110)）：

- 同层：`gamma_samelayer_rgb[3]`（默认 0.336 / 0.319 / 0.273）
- 层间：R→G/B、G→R/B、B→R/G 各一对
- `inhibition_samelayer`、`inhibition_interlayer`、`amount`

再乘一个**空间扩散**：20 µm 高斯核 + 200 µm 指数尾（权重 0.06），单位是 µm，按像素尺寸换算。

物理意义：一层显影释放的抑制剂会抑制本层与邻层的银显影，于是高光去饱和、颜色向相邻通道"渗"。这是胶片颜色最不像"矩阵"的地方，也是为什么它同时是逐像素 3×3 和空间卷积。

正片的 gamma 参数会整体调低（约 0.06–0.12），因为正片是反转显影，interimage 作用在银上。

### 7.2 颗粒

代码：[pipeline.cpp:1328](../engine/src/pipeline/pipeline.cpp#L1328)。

子层模型（`sublayers_active = true`，彩色片默认）：

```
每 (sub-layer, channel):
  n_particles = pixel_area / (particle_area_um2 · particle_scale[ch] · particle_scale_layers[sl])
  od          = dmax_layer / n_particles
  sigma_dye   = blur_dye_clouds_um · sqrt(od)        # 染料云模糊
  Poisson 抽样 → 密度场 → 按 dmax 比例累加三层
  × lognormal 微结构场（micro_structure = 0.2 px / 30 nm）
  + density_min
  → 整体 blur
```

为什么这么麻烦：只匹配 RMS 的模型会把**偏度（skewness）压成 0**，而真实胶片的颗粒偏度是 `1/sqrt(mu)`，随密度上升而下降——阴影颗粒更"正偏"、高光更对称。RMS 一样、看感不一样，就是这个原因（[AGENTS.md](../AGENTS.md) trap 8）。`parity_grain.py` 在 9 个密度上同时校验 mean/std/**skew**。

颗粒也是"物理尺度"的：`particle_area_um2` 是 µm²，除的是像素面积，而像素尺寸由画幅决定。

### 7.3 光晕

代码：[pipeline.cpp:1020](../engine/src/pipeline/pipeline.cpp#L1020)（sigma 算术）、[pipeline.cpp:1199](../engine/src/pipeline/pipeline.cpp#L1199)（节点）。

两种模型：

| 模型 | 适用 | 结构 |
|---|---|---|
| 散射 + 底片反射 | 有抗光晕层的胶片（默认） | 高斯核 + 指数尾；N 次背面反射，每次更宽，几何衰减 |
| 背面反射（back-reflection） | `antihalation: no` 的胶片（CineStill 800T） | 乳液散进片基的光在背面全反射，环半径 `r_c = 2d·tanθc = 1.83d`，cos⁴ 尾；按层再过 `exp(−τ(1/cosθ−1))` |

- 所有 σ 以 µm 给出，除以 `pixel_size_um`；画幅越大，同样 µm 占的像素越少，光晕相对越细。
- `halation_amount` 是**面积倍率**：所有 σ 乘 `sqrt(amount)`，所以 2 是"两倍面积"，不是"两倍半径"（RFC-034）。
- `boost_ev`（高光提升）与 `headroom_ev`（把数字端裁掉的高光还给底片）都在光晕之前；`headroom` 只对背面反射胶片有效，且 Vulkan 后端拒绝该 kernel。

---

## 8. 印相：放大机、相纸、扫描

### 8.1 放大机光源与滤色片

`print_constants`（[printing.cpp:75](../engine/src/core/printing.cpp#L75)）：

```
I_enl(λ) = SPD(TH-KG3) · Π_k dichroic_k(λ, CC_k)
```

- 默认光源 `TH-KG3`：3400 K 黑体 × KG3 滤热玻璃。
- 二向色滤色片是四条 erf 边：516 / 500 / 610 / 607 nm，宽度 12/8/8/8；C/M/Y 三列，其中 M 在 550 nm 处分段。
- **100 CC = 1.0 密度**。引擎默认包是 C=0 / M=65 / Y=55；接上数据库后按"相纸 → 光源 → 胶片"逐组覆盖——例如 Portra 400 + Portra Endura + TH-KG3 实际是 **0 / 51.6 / 52.5**（`neutral_print_filters.json`）。
- `filter_shift_scale` 决定一个 shift 单位是多少 CC：默认 1 时整个 −1…1 只有 1 CC（0.014 stop，看不见）；macOS App 固定发 40，滑块两端是 ±40 CC（[API-SPEC:977](../API-SPEC-callable-render-service.md#L977)）。
- 负片上"加黄印出来更蓝、加品红更绿"——方向与直觉相反，App 的滑块轨道按印相颜色着色。

### 8.2 中灰探针：印相曝光的配平

这是全链最容易被忽略、也最"设计选择"的一步（[printing.cpp:110](../engine/src/core/printing.cpp#L110)）：

```
取 grey = 0.184
  → RGB→XYZ→tc→tc_lut→log10→胶片曲线→光谱密度 D(λ)
  → light = 10^(−D) · I_enl
  → raw_m = Σ_λ light(λ) · S_paper,m(λ)
  → geomean = exp(mean(ln raw_m))
  → gain_m = 1 / geomean
```

- 用**几何平均**而不是算术平均：这样配平只移动亮度，不改变滤色包的颜色。
- `print_exposure_compensation`（默认 true）会用 `0.184 · 2^EV` 再做一次探针，把"胶片曝光补偿"翻译成"放大机曝光补偿"；`normalize_print_exposure`（默认 true）决定用哪一组因子。二者都不在线上，只有 `debug.lut_mode` 会清掉。
- **探针的灰是 sRGB 灰**（`kMidgrayProbeColourSpace`），不是 `io.input_color_space`。这看起来像 bug，但它是刻意保留的：改成输入空间会让 93% 的画面移动 2 个码值，parity 会红（[AGENTS.md](../AGENTS.md) trap 21）。动它之前先想清楚哪边才是"对的"。

### 8.3 相纸曝光与曲线

```
logE_p = log10( raw_m · print_exposure_gain_m )     # spk_print_exposure
D_p    = paper_curve(logE_p)                        # 3 通道 × 3 层 CDF
```

相纸曲线不是查表，是**参数化模型**（`density_curves_model`）：每通道 3 个 CDF 层，每层有 center / amplitude / sigma。可以整体缩放 gamma、单独缩放快/慢层、加显影疲劳：

- `gamma_factor*` 缩放每层的 sigma 与 center（sigma 有 0.05 下限）；
- `developer_exhaustion` 把每层混入 Gumbel CDF 并平移 center，解一个偏移把 `D(0)` 拉回原位（Brent 求根），所以"显影疲劳"不会让中灰漂移；
- 层的快/慢按 **center 排序**（感光速度），不是按数组位置。

相纸也有黑/白点校正（`scanner.black_correction / white_correction`）：把实测的黑白端线性映射到请求的 0.01 / 0.98，校正量由 `print_exposure_bw_gain` 回写到印相曝光。

### 8.4 扫描：密度 → XYZ

```
T(λ)  = 10^(−(Σ_k c_k·D_k(λ) + D_base(λ)))
XYZ   = Σ_λ T(λ) · I_view(λ) · CMF_1931(λ) / Σ_λ I_view(λ)·ȳ(λ)
```

- `I_view` 是相纸 profile 的观察光源（D50）；`CMF` 是 CIE 1931 2°。
- 归一化用 `Σ I·ȳ`，所以输出是"相对完美漫反射白"的 XYZ，量级接近 0–1。
- 这一步的 kernel 是 `spk_spectral_epilogue`（[nodes.metal:187](../engine/src/shaders/nodes.metal#L187)）：3 进 3 出，81 次循环里做 `exp2(−D·log2(10))`，**光谱轴从不落到内存**。
- `scan_film = true`（反转片）时跳过相纸，直接用胶片自己的 `channel_density` 和 `viewing_illuminant` 扫描。

### 8.5 另一条路径：预烘焙的 print LUT 与 DI

- 每张相纸有一份 **33³** 的 print LUT（`print_luts.json` + `spektrafilm_constants.bin`）：输入是**负片的 CMY 密度**（按 LUT 自己的轴归一化到 0…1），输出是 **Display P3、已编码**的印相 RGB。
- 它把"放大机 + 相纸 + 扫描"这一整段**逐像素**链预烘焙成表；颗粒、光晕、眩光、蒙版不在表里（它们不是点乘）。
- 用途有两个：`preview_stock_lut`（快速预览某胶片 + 相纸组合）和 `export_di`（16-bit 密度 TIFF + 33³ `.cube`，red fastest，定义域 0…1）。
- 它**不是色彩定义**：真正的定义在 §8.1–§8.4 的代码里；LUT 是派生数据，改了印相参数不会自动重烘。
- DI（RFC-028）是另一条**绕过相纸**的路径：负片的 printing density（去掉片基）→ 按胶片中性曲线反转 → 色彩步进与可选的蓝区补偿 → Cineon log 编码。它的输出是密度/编码，不是显示 RGB；`PrintLUTTests` 断言 DI TIFF 不带 ICC profile。

---

## 9. 输出：XYZ → RGB → 色域 → 编码

### 9.1 XYZ → 线性 RGB

```
M = XYZ_to_RGB(output_color_space, xy(I_view), "CAT02")
RGB_lin = M · XYZ
```

- 观察光源的 xy 由扫描光源的 XYZ 算出，CAT02 把它适应到输出色彩空间的白点。
- 矩阵方向是坑：`spk_matmul3` 要**转置**存（`out = x @ M`），`spk_tc_b` 要**行主序**存。搞混会让红通道均值偏 +0.14、蓝偏 −0.08，看起来像调色决策（[AGENTS.md](../AGENTS.md) trap 20）。

### 9.2 色域压缩（CAM16-UCS）

代码：[gamut.metal:27](../engine/src/shaders/gamut.metal#L27)。

```
RGB → XYZ → CAM16 (J, C, h) → (J', M')
  亮度：J' 的 Reinhard 肩（可选，默认在 J' < 70 以下恒等）
  色度：d = M' / C_max(J', h')，超过 threshold 后做 knee
  逆变换 → XYZ → RGB
```

- `C_max(J', h')` 是目标色彩空间在每个亮度/色相上能容纳的最大色度，靠 ~83 万次 CAM16 反解得到，按输出空间缓存（[ARCHITECTURE.md:581](../ARCHITECTURE.md#L581)）。
- 默认 knee 是 `threshold 0, limit 1, power 6`：任何有彩度的像素都会走分支，所以"被压缩像素比例"在默认下恒为 ~1.0——要看"这个目标装不下多少"，应看 `outsideFraction`（压缩前就超界的比例），不是 `movedFraction`。
- 色相保持不变；只有亮度肩会动真实高光。**亮度肩默认在引擎里做一次，导出时不再做第二次**（`ColourManagement.gamutCompressionWithoutLightness`），否则导出会比画布更平。

### 9.3 EDR 不是 HDR

`node_edr` 是**可编辑性**曲线，不是 HDR：每张相纸有一条 256 点实测表，把常规印相的线性 Y 映射到"扩展 Y"（趾/肩接点由 profile 的 `toe_y` / `shoulder_y` 给出），上限 1.0 reference white，放在 CCTF 之前。它默认关闭，且对 `scan_film`、DI、黑白相纸拒绝。

PRD 明确写了它不改变文件、不是 HDR 输出；相纸的实测天花板是 2.10–2.60×（约 1.07–1.38 stop），"是限制，不是亮度目标"（[PRD-v1.4.0.md:270](../PRD/PRD-v1.4.0.md#L270)）。

### 9.4 CCTF 与输出空间

- 输出是 **ProPhoto RGB + γ1.8 编码**（`io.output_color_space` 默认 `"ProPhoto RGB"`，`output_cctf_encoding` 默认 true）。
- 编码前还会乘一个"同空间 RGB→RGB"的**近恒等矩阵**（`RGB_to_RGB(cs, cs)` 的 CAT02 往返），它不是单位阵；换成单位阵会让输出差 3.8e-4（[nodes.metal:288](../engine/src/shaders/nodes.metal#L288)）。
- 传递函数支持 sRGB / Display P3（同曲线）、ProPhoto、Adobe RGB (1998)、BT.709/2020、ACES（恒等），断点用参考实现的精确值，不是 spec 的印刷舍入（例如 sRGB 解码在编码值 0.040449936 处转折）。
- **画布**：layer 标记为 ProPhoto，`wantsExtendedDynamicRangeContent = false`，由 ColorSync 转到显示器；宽色域显示器上超出显示色域的部分会被裁掉（约 0.0012% 的中性画面）。
- **导出**：只做一次变换到 recipe 的目标空间（CAM16 色度 knee，不重复亮度肩），ImageIO 写文件并打标。TIFF 默认 Display P3，会不可逆地损失约 11% 色度；要再调色就选 ProPhoto。

---

## 10. Layer 2：模拟之后的调色

代码：[Adjustments.swift:1](../modern_UI/Spektrafilm/Spektrafilm/Model/Adjustments.swift#L1)，shader 在 `Shaders.metal` 的 `layer2`。

```
白平衡 → 曝光/对比/亮度 → 高光/阴影 → 黑点/白点 → 饱和度 → 色彩平衡 → 曲线 → 暗角
```

- 输入是**编码后的 ProPhoto**，所以中灰枢轴是 ROMM 的编码中灰（不是 sRGB 的），`Layer2Uniforms.proPhotoMidGrey` 就是这个常数。
- 全部零 = 纯模拟；`enabled = false` 整层旁路。
- 它是"对一张印相扫描件的后期"，不是"对场景的调色"：这也是产品把 Layer 2 放在引擎之外的原因——模拟归模拟，look 归 look。
- 几何（裁剪、旋转、翻转）也在这一层之后，绘制时应用；导出时 `Exporter` 对返回的 print 应用同一几何。

---

## 11. 后端差异（Metal vs Vulkan）

| 能力 | Metal（macOS 产品） | Vulkan（Windows/Linux 移植） |
|---|---|---|
| 光谱/曲线/DIR/CAM16 主链 | 是 | 是（后端共 34 个 kernel） |
| 颗粒（子层/简单）、微结构 | 是 | 是；不保证逐位等于 Metal |
| 眩光、boost、黑白校正 | 是 | 是 |
| EDR | 是 | 像素 API 有；SDR TIFF/host 不可达 |
| 场景置位**测量** | 是 | 是（`scene_latitude` 分析） |
| 场景置位**应用** | 是 | **拒绝** |
| 对比度蒙版、Cineon DI、片边、日期后背、半格 | 是 | **拒绝**（`capabilities.backend.unsupported_features`） |
| 背面反射光晕 | 是 | **拒绝**（kernel 仅 Metal） |
| 输出 | ProPhoto + ColorSync | 画布走 sRGB（无显示 profile 感知），TIFF16 打 sRGB ICC |

依据：[PORT_NOTES.md:16](../engine/PORT_NOTES.md#L16)、[WINDOWS_FEATURE_COVERAGE.md:43](../engine/WINDOWS_FEATURE_COVERAGE.md#L43)、[API-SPEC:1051](../API-SPEC-callable-render-service.md#L1051)、[desktop/PARITY.md:55](../desktop/PARITY.md#L55)。

Windows 上的精度门槛是本地 gate，不是整图 Metal parity：IIR 1.49e-8、重采样 3.15e-7、几何 8.17e-7、LUT/DI 6.97e-7（[WINDOWS_FEATURE_COVERAGE.md:47](../engine/WINDOWS_FEATURE_COVERAGE.md#L47)）。

---

## 12. 常量与量纲速查

| 量 | 值 | 位置 |
|---|---|---|
| 波长 | 380–780 nm，5 nm，81 点 | `core/spectral.*` |
| 曲线 | 256 点，logE −3…+4 | profile |
| 上采样 LUT | 192×192×3（源 192×192×81） | `hanatos/spectra_lut` |
| 中灰 | 0.184（三处定义） | `pipeline.cpp:51`、`printing.cpp:9`、`latitude_fit.hpp:25` |
| 印相中灰探针 | sRGB 灰 0.184 | `kMidgrayProbeColourSpace` |
| 二向色边 | 516 / 500 / 610 / 607 nm，宽 12/8/8/8 | `spectral.cpp:70` |
| CC 定义 | 100 CC = 1.0 密度 | `color_enlarger` |
| 中性包 | 默认 C0/M65/Y55；Portra 400+Endura 为 0/51.6/52.5 | `EnlargerParams` / `neutral_print_filters.json` |
| 放大机默认光源 | TH-KG3（3400 K + KG3） | `EnlargerParams` |
| 观察光源 | 相纸 D50（负片通常 D55） | profile `info` |
| DIR 扩散 | 20 µm 核 + 200 µm 尾 | `DirCouplersParams` |
| 颗粒粒子面积 | 0.2 µm²（通道倍率 1.6/1.6/3.2） | `GrainParams` |
| 光晕首反射 σ | 65 µm × 3 通道 | `HalationParams` |
| 背面反射片基 | 120 µm | `HalationParams` |
| 默认色域 knee | threshold 0 / limit 1 / power 6 | `GamutCompressSpec::output_default` |
| 工作精度 | float32（float64 是验证基线） | `build.sh` / RFC-006 |

---

## 13. 不变量、测量与"已知的坑"

### 13.1 可验证的数字

| 检查 | 量 | 结果 |
|---|---|---|
| `parity_setup.py` | 227 个 setup 量 | 0 失败，86 个逐位一致 |
| `parity_schema.py` | 线上字段表（含 native-only）+ 6 组 stock | 一致（1 个记录的 KNOWN） |
| `parity_render.py` | 27 个配置，1 MP | 0 失败，最大 2.3e-5 |
| `parity_session.py` | 一个会话上逐字段 | 0 失败 |
| `parity_grain.py` | 9 个密度的 mean/std/skew | 0 失败 |
| `parity_lut.py` | 8 张相纸表 + LUT apply + DI | 表逐位一致，最大 8.0e-6 |

门槛 3e-5 是**实测**出来的（Python Metal 核在同一帧上是 1.9e-5），不要收到 float32 eps，也不要无理由放宽（[ARCHITECTURE.md:592](../ARCHITECTURE.md#L592)）。

### 13.2 色彩相关的坑（按影响排序）

1. **默认不确定**：glare 是未播种的 lognormal 场，两次渲染差最多 0.042。A/B 必须 `debug.deactivate_stochastic_effects = true`（同时关 grain 与 glare）。
2. **profile 里有 NaN**：Portra 400 的 `channel_density` 22 个、`base_density` 20 个，标在 UV/IR 无测量处。setup 阶段整行清零，别在 kernel 里加 `isnan` 分支（fast-math 会删）。
3. **色彩 bug 是静默的**：2026-08-26 同时有三个色彩 bug 在 750 个测试全绿的情况下存活（输入 CCTF、服务硬编码、AE 乘进编码数据）。原因是**所有测试输入都是线性的**——套件不是弱，是输入单一。测**不变量**（同义不同表示 → 同一渲染），不要只测参考图。
4. **输入契约是产品真正的边界**：外部 RAW 开发者的一次曝光编辑不是 gain（有 tone curve 在后面）；外部解码不可逆；两家开发者给两个场景估计，就有两个胶片 look。不要在引擎里加"适配层"。
5. **紫色盲区**：光谱上采样的结构误差，1.7–3.8 dE，别把它当 bug 修。
6. **矩阵方向**：`spk_tc_b` 行主序、`spk_matmul3` 转置。错了像"调色"，不像错误。
7. **相纸探针用 sRGB 灰**：动它整条印相移动。
8. **Exp. Comp. 不改变印相亮度**：放大机会重新配平；拿它当亮度控制做对比实验，等于什么都没测。
9. **彩色宽容度 ≠ 色调宽容度**：−3.5 EV 以下一切印成灰（C\*ab ≈ 1.7），彩色窗口约 4.2–4.4 stop，ISO-6846 的色调窗口是 5.66 stop。
10. **一个绿灯的单元不是正确的画面**：navigator 曾在全绿时显示未裁剪的图；直方图至今数的是未裁剪的 print（`XCTExpectFailure(strict: true)` 钉住）。凡是"显示画面"的面，都要和画布对。

---

## 14. 做实验的最小路径

### 14.1 先让渲染确定

```
debug.deactivate_stochastic_effects = true   # 同时关 grain / glare
camera.auto_exposure = false                 # 固定增益
camera.exposure_compensation_ev = 0
enlarger.print_exposure_compensation = false # 只看胶片，不看放大机
enlarger.normalize_print_exposure = false
```

（这些是引擎内部参数路径，不是线上字段名；线上字段见 `params.cpp` 的 schema 表。`deactivate_stochastic_effects` 只在 debug 参数里。）

### 14.2 三条最有信息量的探针

1. **中性灰 ramp**：输入 0.18 附近 ±6 stop 的灰阶，读输出 XYZ/Y，得到"场景 EV → 印相 Y"的传递曲线。可同时得到色调窗口与趾/肩形状。
2. **单色度 ramp**：固定色度（如肤色 xy），只改场景 EV，读 C\*ab，得到"彩色宽容度"（§13.2 第 9 条）。
3. **光谱往返**：RGB → `tc_lut` 采样的光谱 → XYZ → RGB，量每个色相的 dE 与色相旋转，复现 trap 13 的图。

### 14.3 工具

| 工具 | 用途 |
|---|---|
| `engine/tests/dump_setup.cpp` | 导出所有 setup 量（光源、滤色片、tc_lut、曲线、矩阵）到 `.dat/.idx` |
| `engine/tests/bw_checks.py` / `cinestill_checks.py` | 不需要 Python oracle 的最小探针范例 |
| `engine/tests/halation_psf_fit.py` | 背面反射 PSF 的积分与四高斯拟合 |
| `engine/tests/parity_*.py` | 与上游 Python oracle 对比（需要 `PYTHONPATH=<fork>/src`） |
| `spk_raw_render.exe`（Windows） | 直接出 TIFF，适合快速看光谱/曲线改动 |
| `SPEKTRAFILM_NODE_TIMINGS=1` | 逐节点计时（默认空，因为 dispatch 是批量编码） |

### 14.4 Windows 构建

```powershell
$build = Join-Path (Get-Location) 'build/windows'
$deps  = Join-Path (Split-Path (Get-Location) -Parent) 'deps'
& .\engine\setup-libraw.ps1 -DependencyDirectory $deps
& .\engine\build-windows.ps1 -BuildDirectory $build `
    -LibRawSourceDirectory (Join-Path $deps 'LibRaw-0.22.2')
```

需要 MinGW GCC 15.2、CMake 3.25、Vulkan（头文件 + `glslangValidator` + 驱动）。`-Desktop:$false` 只建 CLI 与引擎。

---

## 15. 文档地图与已知漂移

| 文档 | 它给了什么 | 注意 |
|---|---|---|
| [ARCHITECTURE.md](../ARCHITECTURE.md) | §0 地图、§1 物理模型、§7.5 色彩链、§8 引擎细节 | **当前权威**；§7.5 已按 RFC-018 改为 ProPhoto 画布 |
| [AGENTS.md](../AGENTS.md) | 35 条实测陷阱、构建/测试门 | 陷阱 1/2/7/8/11/13/20/21/30/31 与色彩直接相关 |
| [API-SPEC](../API-SPEC-callable-render-service.md) | §11 对比度蒙版、§12 场景置位、§14 filter_shift_scale、§15 camera_filter、§16 CineStill | §1–§10 是 service 时代的历史记录，读字段即可，不要当现行架构 |
| [README.zh-CN.md](../README.zh-CN.md) | 产品定位、许可、平台分支 | 色彩描述（"全程 ProPhoto RGB"）与 ARCHITECTURE 一致；画布 P3 的旧说法在 `modern_UI` README 里 |
| [PRD-v1.4.0.md](../PRD/PRD-v1.4.0.md) | EDR 不是 HDR、HDR 计划、显示余量 | §2.1 明确 `node_edr` 是可编辑性曲线 |
| [engine/PORT_NOTES.md](../engine/PORT_NOTES.md) | Vulkan 移植现状、精度修复 | Phase 3 取消，若干特性仍拒绝 |
| [engine/WINDOWS*.md](../engine/WINDOWS.md) | Windows 构建、覆盖表、RAW/TIFF 契约 | 覆盖表列了"哪些没验" |
| [desktop/PARITY.md](../desktop/PARITY.md) | Tauri/TS 前端与 macOS 的逐项对照 | 画布走 sRGB，无显示 profile |
| [modern_UI/Spektrafilm/README.md](../modern_UI/Spektrafilm/README.md) | 数据路径、Layer 2、导出 | §3 的色彩规则同样停留在 P3 时代 |
| `engine/src/**` | 唯一的事实来源 | 文档冲突时以代码 + `parity_*` 为准 |

---

## 16. 术语表

| 术语 | 含义 |
|---|---|
| **spectral upsampling** | 从 3 个刺激值重建一条光谱；本项目用 Hanatos 2025（LUT + 四次多项式修正） |
| **tc / triangle→square** | 色度三角形到单位方格的映射，LUT 的索引坐标 |
| **characteristic curve** | 密度 vs log 曝光的 S 形曲线 |
| **DIR coupler** | 显影抑制剂释放化合物；造成层间/本层抑制（interimage） |
| **interimage effect** | 一层显影对邻层显影的抑制，颜色串扰的物理来源 |
| **halation** | 光在片基/背面反射后再次曝光乳剂形成的光晕 |
| **dye cloud** | 显影后染料在银颗粒周围的云状分布；颗粒模糊的来源 |
| **status-M density** | 密度计 M 状态（视觉响应）测得的密度 |
| **CC** | 色补偿单位，100 CC = 1.0 密度 |
| **CAT02 / CAT16** | 色适应变换；前者用于 XYZ→RGB，后者用于 RGB→XYZ |
| **CAM16-UCS** | 现代色貌模型；色域压缩在 (J', M', h') 里做 |
| **CCTF** | 色彩空间的传递函数（编码/解码曲线） |
| **EDR** | 扩展动态范围（本项目指印相的可编辑性映射，不是 HDR） |
| **DI** | Digital Intermediate：负片密度 → Cineon log 的中间片编码（RFC-028） |
| **parity** | 与上游 Python 实现逐量对比的测试 |

---

## 17. 一句话收尾

SpektraLab 的色彩科学可以概括为：**用 81 个波长把"光"带过整个暗房流程，只在入口和出口各做一次 RGB 变换；所有看起来像"调色"的东西，要么是介质的物理响应，要么被明确推到 Layer 2。** 读代码时抓住三条线就不会迷路——`tc_lut`（光→曝光）、`density_curves`（曝光→密度）、`spectral_epilogue`（密度→光→XYZ）。
