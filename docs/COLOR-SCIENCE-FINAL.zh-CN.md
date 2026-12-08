# SpektraLab 色彩科学实现链路：合并校订版

> **对象**：SpektraLab macOS 产品及内置 `spektrafilm` C++／Metal 引擎。  
> **依据**：当前工作区源码、profile／资源元数据，以及 `ARCHITECTURE.md`、`AGENTS.md`、`API-SPEC-callable-render-service.md`、相关 PRD 和后端说明。  
> **范围**：正文以 macOS／Metal 主链路为准；Windows／Vulkan 差异单列。  
> **方法**：静态源码分析。节点顺序以当前 `Pipeline` 实现为准，文档与代码冲突时不沿用旧说法。  
> **证据约定**：“代码实现”指当前源码可直接确认的行为；“仓库记录”指项目文档中已有、但本次未重新运行的测量；“结构性限制”指模型本身的边界。

---

## 目录

1. 一页结论
2. 完整端到端链路
3. 设计原则与数据表示
4. 数据基座：波长、profile 与 setup
5. 输入、自动曝光与场景置位
6. Hanatos 2025：RGB 到胶片三层曝光
7. 胶片曝光与空间效应
8. 胶片显影：曲线、DIR 与颗粒
9. 暗房印相：放大机、蒙版与相纸
10. 扫描、色貌与输出编码
11. Layer 2：扫描后的数字调色
12. 画布、导出与软打样
13. print LUT、直接扫描与数字中间片
14. 参数归属、缓存与计算成本
15. Metal 与 Vulkan 的能力差异
16. 常量与量纲速查
17. 测量、不变量与已知陷阱
18. 推荐的实验方法
19. 设计评价与模型边界
20. 源码阅读路线
21. 术语表
22. 验证说明

---

## 1. 一页结论

1. **SpektraLab 是物理过程模拟器，不是单纯滤镜。** 颜色沿“场景光 → 胶片乳剂 → 染料密度 → 放大机 → 相纸 → 扫描”形成，而不是由一张创意 3D LUT 直接给出。
2. **材料模型内部不使用显示 RGB 表示颜色。** 但引擎并非“完全没有 RGB 工作空间”：输入是线性 ProPhoto，扫描后会转成线性输出 RGB，最终工作空间默认是编码 ProPhoto。
3. **光谱网格为 380–780 nm、5 nm 步长，共 81 点。** profile 提供光谱灵敏度、染料密度、片基密度和特征曲线，而不是一个“胶片颜色矩阵”。
4. **每像素不物化 81 通道光谱。** Hanatos 在 setup 时将光谱折进三维 LUT；印相和扫描在寄存器中完成 81 次积分循环，保持三进三出。
5. **真正的三个颜色枢纽**是 `tc_lut`（色度到乳剂曝光）、`density_curves`（log 曝光到染料密度）和 `spectral_epilogue`（密度经光谱积分到 XYZ）。DIR 与 CAM16-UCS 则分别改变显影串扰和最终色域映射。
6. **18% 中灰使用线性值 0.184。** 它用于测光、曝光标定和印相探针；印相探针故意以 sRGB 空间的中灰作为输入，这是参考链兼容性的一部分。
7. **曝光补偿在 Hanatos 之后。** 它放大的是胶片三层 raw exposure；默认印相配平会重新补偿整体亮度，因此它主要改变场景落在胶片曲线上的位置，而非简单改变成片亮度。
8. **Layer 1 与 Layer 2 分工明确。** 材料模拟在 C++ 引擎中完成；白平衡、曲线、饱和度、局部 masks 和暗角等扫描后调色在应用端编码 ProPhoto 上完成。
9. **画布、导出与 SoftProof 不完全相同。** 画布把 ProPhoto 纹理交给 ColorSync；导出执行一次目标空间变换；SoftProof 直接复用导出像素链。
10. **print LUT、归一化密度接口和 Cineon DI 是三条不同支路。** 它们都不是对主光谱链路的同义替代。
11. **A/B 测试必须先控制随机性。** print glare 含随机场，非 exact 颗粒也会改变重复渲染结果；逐像素比较应关闭随机效果或使用明确的确定性配置。
12. **RGB→光谱天然欠定。** 紫色和蓝紫区域是已知结构性难点，不能通过任意调整一个输出矩阵彻底修复。

---

## 2. 完整端到端链路

### 2.1 主链路图

```mermaid
flowchart TD
    A[RAW 或平面文件] --> B[解码为场景线性 ProPhoto RGB]
    B --> C[input cast、可选 CCTF decode]
    C --> D[引擎几何变换]
    D --> E[自动曝光]
    E --> F[Scene Latitude 标量增益]
    F --> G[Hanatos 2025 上采样]
    G --> H[胶片曝光补偿]
    H --> I[可选高光 boost 与 headroom]
    I --> J[可选片边、灰雾、日期等曝光]
    J --> K[镜头模糊]
    K --> L[halation]
    L --> M[log10 曝光]
    M --> N[胶片 D-logE 曲线]
    N --> O[DIR 同层与层间抑制]
    O --> P[颗粒、染料云、微结构]
    P --> Q[已显影负片染料密度]

    Q --> R{印相路线}
    R -->|正常印相| S[放大机光谱积分]
    S --> T[print exposure 与 preflash]
    T --> U[相纸 CDF 显影曲线]
    U --> V[观察光源乘 CIE 1931 CMF 光谱积分]
    V --> W[XYZ 黑白点校正]
    W --> X[可选 print glare]
    X --> Y[XYZ 到线性 RGB 与 CAT02]
    Y --> Z[CAM16-UCS 色域与明度压缩]
    Z --> AA[scanner blur 与 unsharp]
    AA --> AB[可选片孔和片边扫描光]
    AB --> AC[可选 EDR]
    AC --> AD[输出 CCTF]
    AD --> AE[应用 Layer 2]
    AE --> AF[画布 ColorSync 或导出目标变换]

    R -->|contrast mask| AM[低频分析和有界 stop 增益]
    AM --> T
    R -->|scan_film| V
    R -->|Digital Intermediate| AN[去片基 printing density]
    AN --> AO[中性曲线反转、3x3、可选蓝区补偿]
    AO --> AP[Cineon log]

    Q --> AQ[print LUT 快速预览]
    Q --> AR[归一化负片密度接口]
```

### 2.2 最容易画错的四处

- **曝光补偿在 Hanatos 之后**，不是之前。
- **片边和日期在镜头模糊、halation 与显影之前**作为曝光加入；片孔的扫描光则在 scanner blur／unsharp 之后加入。
- **EDR 在 scanner blur、unsharp 和片边扫描光之后，CCTF 之前。**
- **Layer 2 包含局部 masks**，并非只有全局调色和暗角。

源码主顺序：`engine/src/pipeline/pipeline.cpp:1846-2086`。

---

## 3. 设计原则与数据表示

### 3.1 五条设计原则

| 原则 | 实际含义 |
|---|---|
| 不污染材料模型 | profile 描述实测材料能力；场景 placement、输出 headroom 和最终 look 各归其位 |
| 材料颜色由光谱积分产生 | 放大机和扫描不是简单 RGB gain／矩阵，而是光源、密度和响应函数的波长积分 |
| 不保存每像素完整光谱 | 能在 setup 缩并的提前缩并；必须逐像素计算的只在寄存器中循环 |
| 工作空间明确，目的地只转换一次 | 默认 ProPhoto；画布交给 ColorSync，导出执行一次目标空间变换 |
| 数值精度属于正确性 | 图像工作精度 float32，setup 多用 double，Metal 使用安全数学模式，不依赖 fast-math 下的 NaN 检查 |

### 3.2 各阶段到底保存什么

| 阶段 | 数据表示 | 不能误解为 |
|---|---|---|
| 输入至 Scene Latitude | 三通道场景线性 RGB | 已编码 sRGB |
| Hanatos 输出 | 三通道胶片 raw exposure | 最终 RGB，也不是完整光谱 |
| logE 与显影 | 对数曝光、三通道染料密度 | 普通对比度曲线或屏幕 RGB |
| 印相／扫描内部 | 81 波长的寄存器积分 | `宽 × 高 × 81` 的持久图像 |
| 相纸扫描后 | XYZ | 线性 sRGB |
| 色域压缩前后 | 线性工作 RGB、CAM16-UCS | 编码 ProPhoto |
| 引擎输出与 Layer 2 | CCTF 编码工作 RGB，默认 ProPhoto | 线性光或 Display P3 |
| print LUT 输出 | Display P3、已编码 | 主引擎当前工作空间的同义输出 |
| 当前 DI 输出 | ProPhoto 原色的 Cineon code value | 显示 RGB 或普通 ICC 图像 |

### 3.3 代码职责

| 位置 | 职责 |
|---|---|
| `engine/src/core/` | profile、光谱、颜色矩阵、Hanatos、曲线、CAM16、印相和 DI 数学 |
| `engine/src/pipeline/` | 节点顺序、session、缓存、渲染调度与 C ABI |
| `engine/src/shaders/` | Metal 每像素、滤波、光谱积分、颗粒和色域内核 |
| `modern_UI/.../Import/` | RAW／平面文件解码与输入色彩管理 |
| `modern_UI/.../Canvas/` | Layer 2、画布显示、输出变换 |
| `modern_UI/.../Export/` | 全尺寸导出、SoftProof、DI 和文件写入 |

运行时没有 Python 渲染进程，也没有 CPU 渲染后备路径。Swift 与引擎通过手写 C ABI 和 JSON 参数交互，像素通过 Metal texture／buffer 传递。

---

## 4. 数据基座：波长、profile 与 setup

### 4.1 两条采样轴

| 轴 | 当前实现 |
|---|---|
| 波长 | 固定 81 点，380–780 nm，5 nm 步长；profile 不符合该形状会被拒绝 |
| log 曝光 | profile 自带 `log_exposure[K]`，代码要求有效的单调采样和对应 `(K,3)` 曲线 |

常见上游彩色 profile 使用 256 点、logE −3…+4；但代码的数据结构是通用 K 点，不应把 256 误写成所有 profile 的硬性条件。

源码：`engine/src/core/profile.cpp`、`engine/src/core/profile.hpp:48-80`。

### 4.2 profile 中的材料数据

| 字段 | 形状 | 含义 |
|---|---|---|
| `wavelengths` | 81 | 光谱采样位置 |
| `log_sensitivity` | 81×3 | 三层乳剂或相纸通道的 log10 光谱灵敏度 |
| `channel_density` | 81×3 | 单位染料量在各波长的光谱密度 |
| `base_density` | 81 | 片基与灰雾；彩色负片橙色 mask 的光谱基础 |
| `midscale_neutral_density` | 81 | 可选的中灰中性轴密度 |
| `log_exposure` | K | 特征曲线横轴 |
| `density_curves` | K×3 | 原始三通道 D-logE 响应 |
| `density_curves_layers` | K×3×3 | 可选亚层曲线，供颗粒模型使用 |
| `density_curves_model` | 通道×乳剂层 | 相纸 CDF 拟合的 centers、amplitudes、sigmas |
| Hanatos window／surface | 4 或 8；3×15 | 可选带通窗和适应曲面 |
| `edr_tone_map` | 可变 | 仅相纸，普通线性 Y 到可选 SDR EDR Y 的实测映射 |

`ProfileInfo` 还描述 negative／positive、抗光晕能力、参考光源、观察光源和默认配对等信息。

加载后，曲线按通道执行：

\[
D_{norm}=D-\operatorname{nanmin}(D)
\]

得到 `normalized_curves`、`density_min` 和 `density_max`。图像显影使用归一化曲线；放大机中灰探针故意使用原始曲线，避免 toe offset 改变 print balance。

### 4.3 NaN 的处理

实测数据在 UV／IR 端可能缺失，以 NaN 标记。引擎在 setup 阶段将无效的照明×灵敏度项清零，`density_to_light` 也保持参考实现的无效波长语义。

不能指望在 `fast-math` 内核里用 `isnan` 分支补救；这里通过提前清理常量同时保证性能和正确性。

源码：`engine/src/core/spectral.cpp:115-138`、`engine/src/core/printing.cpp:11-19`。

### 4.4 setup 预计算

| 预计算 | 目的 |
|---|---|
| Hanatos `192×192×3 tc_lut` | 将 `192×192×81` 光谱与当前胶片灵敏度缩并 |
| 曲线插值表和步长倒数 | 加速逐像素 D-logE 查值 |
| DIR 前的反解曲线 `curves0` | 对耦合校正后的 logE 重新显影 |
| 放大机合成光谱和 paper sensitivity | 复用每像素积分常量 |
| 中灰探针与归一化增益 | 将印相曝光锚定到材料中灰 |
| 相纸 CDF morph | 将用户参数折进曲线表 |
| CAM16 `C_max(J′,h)` | 避免每像素求目标色域边界 |
| 色彩空间与色适应矩阵 | 让引擎和前端共享同一份权威色彩数据 |

默认胶片／相纸为 `kodak_portra_400`／`kodak_portra_endura`。资源同时包含上游胶片和相纸 profile、产品自有黑白材料及其他 profile；profile 文件数量不等于胶片款数。

---

## 5. 输入、自动曝光与场景置位

### 5.1 解码与输入契约

macOS 的 linear decode 关闭自动亮度提升、阴影 boost、gamut mapping、local tone map 和 EDR，产出顶层行优先 float32 RGBA，色彩空间为**线性 ProPhoto RGB**。display decode 只用于原图对比，不进入胶片引擎。

未标记浮点或 16-bit 平面文件按线性 ProPhoto 处理。引擎入口丢弃 alpha。

```text
io.input_color_space    = ProPhoto RGB
io.input_cctf_decoding  = false
io.output_color_space   = ProPhoto RGB
io.output_cctf_encoding = true
```

`input_cctf_decoding=false` 是避免二次解码，而不是省略色彩管理。如果输入实际是编码 TIFF，就必须在门口按其真实 CCTF 解码；把解码放到自动曝光之后，会把曝光增益错误地乘进 gamma 编码数据。

源码：`modern_UI/Spektrafilm/Spektrafilm/Import/ImageDecoder.swift`、`engine/src/core/params.hpp:407-423`。

### 5.2 引擎几何与自动曝光

当前 film prefix 的顺序为：

```text
input_cast → decode_input → geometry → auto_exposure
```

中灰锚点为：

\[
G=0.184
\]

传统测光下：

\[
exposure=\frac{measured}{G},\qquad EV=-\log_2(exposure),\qquad gain=2^{EV}
\]

支持七种测光意图：

- `center_weighted`：中心高斯权重；
- `average`：平均亮度；
- `median`：中位数；
- `balanced`：trimming 后的对数平均；
- `center`：中心加权对数平均；
- `protect_highlights`：在 balanced 基础上约束高光；
- `protect_shadows`：在 balanced 基础上约束阴影。

亮度样本使用 `0.184×2^-12` 的 floor，避免黑边极端支配测光。部分统计在 double 中计算，最终增益按参考链要求窄化后应用。

源码：`engine/src/pipeline/pipeline.cpp:51-62, 563-867, 1846-1853`。

### 5.3 Scene Latitude

Scene Latitude 在自动曝光之后、Hanatos 之前，根据每像素标量计算增益。它解决的是“场景动态范围如何放到介质上”，不是简单的亮度滑块。

- `norm` 可选 `power`、`y`、`max`；
- stop 轴相对测光中灰；
- 中灰核心区间可以严格恒等；
- 高光和阴影分别具有 knee、room 和 roll-off；
- 阴影提升由 `max_lift` 限制；
- 某一侧 `room=0` 时该侧严格关闭；两侧都无可作用区间时节点不派发。

提交给引擎的是解算后的曲线参数，而不是 UI 的拉回量，因此更换相纸不会意外重新求解旧编辑。

源码：`engine/src/core/params.hpp:290-314`、`engine/src/pipeline/scene_latitude.cpp`、`engine/src/shaders/scene_latitude.metal`。

### 5.4 曝光补偿的真实位置与作用

代码顺序是：

```text
scene_latitude → node_upsample → node_exposure
```

因此：

\[
E_c^\prime=E_c\cdot2^{EV_{comp}}
\]

作用于 Hanatos 输出的三层 raw exposure。

默认 `print_exposure_compensation=true` 时，放大机使用同一 EV 重新配平，所以曝光补偿的主要视觉意义是改变胶片 toe／shoulder 的参与程度、反差和颜色，而不是等比例改变最终印相亮度。想直接改变印相亮度，应使用 `enlarger.print_exposure`。

---

## 6. Hanatos 2025：RGB 到胶片三层曝光

### 6.1 每像素计算

输入 RGB 先转 XYZ，并以 **CAT16** 适配到胶片 reference illuminant：

\[
b=X+Y+Z,\qquad x=\frac{X}{b},\qquad y=\frac{Y}{b}
\]

再将 xy 色度三角形映射到方形查表坐标：

\[
t_c=\left((1-x)^2,\frac{y}{1-x}\right)
\]

对 `tc_lut` 做 Mitchell 双三次采样并乘回光量尺度：

\[
E_c=b\cdot T_c(t_c)
\]

输出直接是三层乳剂 raw exposure，不生成每像素 81 通道光谱图。

源码：`engine/src/core/hanatos.cpp:203-210`、`engine/src/shaders/nodes.metal:108-163`。

### 6.2 `tc_lut` 的构建

资源中的 `spectra_lut` 为 `192×192×81`。setup 对当前胶片计算：

\[
T_c(u,v)=\sum_\lambda R(u,v,\lambda)\,W_c(\lambda)
\]

其中 `R` 是重建光谱，`W` 是经过可选窗口、镜头滤镜和 UV／IR 截止处理的胶片灵敏度。实际灵敏度为：

\[
S_c(\lambda)=10^{log\_sensitivity_c(\lambda)}
\]

因此，“相机”就是胶片自己的三层光谱响应，而不是额外的胶片 RGB 矩阵。

### 6.3 可选适应窗口与曲面

- **适应窗口**：4 参数 erf 边或 8 参数 logiflex 边，按通道归一化以保持参考白；
- **适应曲面**：在相对参考白的 tc 坐标上使用无常数项的四次多项式，经有界 sigmoid 限制到 ±2 stop，再乘 `2^correction`；
- **输入 xy 色域压缩**：通过重映射 LUT 索引折进表内，每像素路径无需额外分支；
- **可选光谱高斯模糊**：沿波长轴处理资源光谱后再缩并。

源码：`engine/src/core/hanatos.cpp:212-341`。

### 6.4 镜头彩色滤镜与 UV／IR 截止

`camera.filter` 的透过率可乘进胶片灵敏度，滤镜因数按参考光源归一化，使 18% 灰的曝光保持不变，同时保留彩色滤镜的偏色作用。

UV／IR 截止同样折进灵敏度，并逐通道除以它对参考白的影响，避免截止本身移动白平衡。片边、灰雾和日期后背不经过镜头，因此使用不带镜头滤镜的灵敏度。

源码：`engine/src/core/hanatos.cpp:180-200`、`engine/src/core/params.hpp:319-337`。

### 6.5 结构性误差

三个 RGB 数不能唯一决定 81 个波长。平滑光谱先验对双峰、窄带或高饱和光谱的表达能力有限。仓库记录的光谱往返误差在各色相均存在，紫色／蓝紫区域最明显，并伴随向蓝色旋转的倾向。

这解释了为什么经过相机标定的 LUT 在某些紫色上可能比光谱重建更准确：它根本不尝试恢复光谱。DI 的 Oklab 蓝区补偿只修正特定链路，不等于消除整个欠定问题。

---

## 7. 胶片曝光与空间效应

### 7.1 从物理尺寸到像素

\[
pixel\_size_{\mu m}=\frac{film\_format_{mm}\times1000}{source\_long\_edge}
\]

颗粒面积、DIR 扩散、镜头模糊和 halation 的 µm 参数借此换算为像素。开启 overscan 时，片幅 gate 本身决定物理长边，而不是继续使用普通画面长边假设。

### 7.2 高光 boost 与 headroom

可选 boost 是整帧统计操作，需要知道当前帧最大值，不能按 stripe 各自归一化。

背面反射胶片还可使用 `headroom_ev`，估计数字输入被裁掉的高光能量，在片边布局之前恢复部分曝光，使胶片肩部与光晕看到更高的有效光源能量。它不是对最终 RGB 高光做简单拉伸。

源码：`engine/src/core/params.hpp:90-107`、`engine/src/pipeline/pipeline.cpp:1910-1937`。

### 7.3 片边、灰雾与日期后背

这些效果在显影前作为胶片曝光加入，因此会经过：

```text
胶片曲线 → DIR／颗粒 → 染料光谱 → 印相／扫描
```

而不是显影完成后贴一张 RGB 文字图层。片孔和片边之外的扫描光则属于扫描端，在 scanner blur／unsharp 后加入，避免锐化在孔边制造不自然的纯黑 undershoot。

### 7.4 halation

引擎区分两类模型：

| 模型 | 结构 |
|---|---|
| 乳剂散射＋片基反射 | 高斯核心、指数尾和多次高斯 bounce；每次反射更宽并衰减 |
| 无防光晕层的背面反射 | 依据片基厚度、临界角和余弦衰减拟合 PSF，当前用四高斯近似 |

`halation_amount` 是面积与强度的联合控制：σ 随 `sqrt(amount)` 改变，强度也相应缩放，不应只解释为“半径倍率”。

halation 位于 logE 和 D-logE 之前，所以光晕能量会改变邻近区域的实际显影，而非最后叠一层红色辉光。

源码：`engine/src/pipeline/pipeline.cpp:1020-1243, 1951-1958`。

---

## 8. 胶片显影：曲线、DIR 与颗粒

### 8.1 logE 与 D-logE

\[
\log E_c=\log_{10}\left(\max(E_c,0)+10^{-10}\right)
\]

曲线插值横轴为：

\[
x_c=\frac{\log E_c}{density\_curve\_gamma_c}
\]

曲线使用分段线性插值，预先保存相邻采样点的倒数步长。`density_curve_gamma` 是曝光轴缩放，可看作片速／显影响应的代理控制，不是最终显示 gamma。

曲线标定约定中，18% 灰经过 Hanatos 后约为 raw 1，即 logE 0；这与 `log10(0.184)` 是两个不同概念。

源码：`engine/src/core/curves.cpp:98-112`、`engine/src/pipeline/pipeline.cpp:1963-1973`。

### 8.2 DIR couplers

DIR 模拟显影抑制剂在同层和层间的作用。矩阵由以下参数组成：

- 同层 RGB gamma 与 `inhibition_samelayer`；
- R→G/B、G→R/B、B→R/G 的层间 gamma；
- `inhibition_interlayer`；
- 总 `amount`。

对目标层 m：

\[
corr_m=\sum_k(silver_k\circledast G)\,M_{km}
\]

\[
\log E_{0,m}=\log E_m-corr_m
\]

然后使用预先反解的 `curves0` 对校正后的 logE **重新显影**，而不是从最终 RGB 或已经完成的染料图中任意减颜色。

负片的 silver density 使用曲线密度；正片使用 `dmax-density`，因为相关作用发生在银显影阶段。空间扩散默认为 20 µm 高斯核心＋200 µm 指数尾，尾部权重 0.06。

当前结构体同层 gamma 默认值是 **0.341／0.324／0.273**；阅读旧文档时应注意数值漂移。

源码：`engine/src/core/params.hpp:110-122`、`engine/src/core/curves.cpp:114-165`。

### 8.3 颗粒模型

颗粒不是与亮度无关的高斯白噪声。核心 shader 关系为：

\[
p=clamp\left(\frac{d}{d_{max}},10^{-6},1-10^{-6}\right)
\]

\[
sat=1-p\,u\,(1-10^{-6})
\]

\[
rate=\frac{n}{sat}p
\]

\[
grain=Poisson(rate)\cdot\frac{d_{max}}{n}\cdot sat
\]

它使颗粒事件率、均值、方差和偏斜随密度变化。模型支持：

- 三通道×三亚层；
- 由像素面积和粒子面积决定事件数；
- 染料云模糊；
- 对数正态微结构；
- 整体 blur；
- 在密度域混合 `grain_amount`，并处理 `density_min`。

只匹配 RMS 会把偏度抹平；真实颗粒的偏度随密度改变，决定了阴影和高光颗粒的不同性格。因此校验需要同时看 mean、std 和 skew。

sampler 包括 stochastic 与 exact 等路线。Philox 以像素、stream 和 seed 为键；非 exact 路线的渲染 seed 需要纳入 A/B 控制。

源码：`engine/src/shaders/spk_common.h:184-190`、grain 相关 pipeline 节点。

---

## 9. 暗房印相：放大机、蒙版与相纸

### 9.1 放大机光源与二向色滤色片

默认光源为 `TH-KG3`，可理解为 3400 K 黑体与 KG3 滤热玻璃的组合。C／M／Y 二向色滤色片改变实际照明光谱，而非最后对 RGB 做三个 gain。

```text
C = c_filter_neutral
M = m_filter_neutral + m_filter_shift × filter_shift_scale
Y = y_filter_neutral + y_filter_shift × filter_shift_scale
```

neutral pack 来自 `neutral_print_filters.json`。结构体默认 C0／M65／Y55，数据库可按相纸、光源和胶片组合覆盖。

`filter_shift_scale` 的引擎默认值为 1，macOS App 固定发送 40；因此滑块端点的实际 CC 数必须看应用最终下发值。负片印相中，增加黄滤色片会使成片向蓝移动，增加品红会向绿移动。

源码：`engine/src/core/printing.cpp:75-108`、`engine/src/core/params.hpp:339-355`。

### 9.2 通用光谱积分

印相第 m 个相纸通道接收的曝光为：

\[
A_m=\sum_\lambda I(\lambda)S_m(\lambda)
10^{-\left[D_{base}(\lambda)+\sum_k c_kD_k(\lambda)\right]}
\]

其中：

- `I`：经过滤色片后的放大机光谱；
- `S_m`：相纸第 m 通道灵敏度；
- `D_base`：负片片基密度；
- `c_k`：第 k 种染料量；
- `D_k`：该染料的光谱密度。

扫描使用同一思想，只是将 `I` 换成观察光源，将响应函数换成 CIE 1931 XYZ CMF，被测材料换成相纸或直接扫描的胶片。

主引擎明确拒绝 `use_enlarger_lut`／`use_scanner_lut` 近似，正常渲染始终计算光谱积分。

### 9.3 中灰探针与配平

引擎让 0.184 中灰通过胶片与放大机：

```text
grey
→ RGB→XYZ→tc→tc_lut
→ logE→原始胶片曲线
→ 光谱密度
→ 放大机和相纸积分
→ 三通道 raw exposure
```

随后以三通道几何平均求共同亮度尺度。几何平均只移动总体亮度，不会把用户滤色片的颜色重新抵消。

两个容易忽略的设计：

- 探针输入空间是 **sRGB**，不是 `io.input_color_space`，用于保持参考链的 print balance；
- `print_exposure_compensation` 用带 EV 的第二个探针，将胶片曝光变化翻译成放大机曝光补偿。

源码：`engine/src/core/printing.cpp:75-253`。

### 9.4 contrast mask

可选 contrast mask 从负片形成的相纸曝光出发：

\[
x=\operatorname{mean}_c\log_2\frac{A_c}{A_{ref,c}}
\]

在规范网格上用高斯提取低频 base，生成有界 stop 增益 `δ(x,y)`。带 print exposure `P` 和 preflash `F` 时，可概括为：

\[
A_{masked}=P\left[2^{\delta(x,y)}A+F\right]
\]

它替代普通 enlarger epilogue，再进入相纸曲线。高光／阴影参数以**最终印相**命名，不是负片密度的高低。

它不是对完成 RGB 照片做普通 unsharp，也不是 Layer 2 的局部 mask。

源码：`engine/src/core/params.hpp:251-277`、`engine/src/pipeline/contrast_mask.cpp`、`engine/src/shaders/contrast_mask.metal`。

### 9.5 相纸 CDF 曲线

相纸 profile 使用一个或多个 CDF 乳剂层描述显影响应。可 morph：

- 全局 gamma；
- 快层、慢层 gamma；
- R／G／B 通道 gamma；
- developer exhaustion。

实现按 `centers` 排序确定乳剂速度，调整 `centers` 与 `sigmas`。developer exhaustion 改变各层混合后，还会用求根方法寻找共同水平 offset，使 `D(0)` 回到原位置，避免中灰无意漂移。

这层曲线不能与负片曲线合并成一条“总对比度曲线”：两者对应不同材料和不同密度。

源码：`engine/src/core/curves.cpp:167-257`。

---

## 10. 扫描、色貌与输出编码

### 10.1 材料密度到 XYZ

正常路线中，相纸染料在观察光源下与 CIE 1931 2° CMF 积分：

\[
T(\lambda)=10^{-\left[D_{base}(\lambda)+\sum_kc_kD_k(\lambda)\right]}
\]

\[
XYZ=\frac{\sum_\lambda T(\lambda)I_{view}(\lambda)CMF(\lambda)}
{\sum_\lambda I_{view}(\lambda)\bar y(\lambda)}
\]

归一化使输出接近“相对完美漫反射白”的 XYZ 量级。

`spk_spectral_epilogue` 在寄存器中完成 81 次循环，三通道输入、三通道输出。`scan_film=true` 时跳过相纸，直接用胶片的染料和 viewing illuminant 扫描。

### 10.2 黑白点校正

校正根据 Y 求比例，再等比例缩放 XYZ：

\[
(X,Y,Z)\leftarrow s(X,Y,Z)
\]

因此保持色度，而不是分别拉三个 RGB 通道。请求的默认目标黑／白水平为 0.01／0.98。直接扫描正片时，原生引擎不实现这一校正组合，启用后会明确拒绝。

源码：`engine/src/pipeline/pipeline.cpp:1683-1701`、`engine/src/core/params.hpp:357-370`。

### 10.3 print glare

\[
XYZ_{out}=XYZ+\frac{field}{100}IlluminantXYZ
\]

veiling field 是对数正态随机场，并带观察光源颜色。`amount` 同时影响 veil 强度和覆盖面积，blur 按面积关系取平方根。

直接扫胶片和 DI 路线跳过 print glare。

源码：`engine/src/pipeline/pipeline.cpp:1703-1743`、`engine/src/shaders/util.metal:47-58`。

### 10.4 XYZ → 线性输出 RGB

使用输出空间矩阵，并以 **CAT02** 从观察光源白点适配到输出空间白点：

\[
RGB_{lin}=M_{XYZ\rightarrow RGB}\,XYZ
\]

输入侧 Hanatos 使用 CAT16、输出侧使用 CAT02 是跟随各自参考链，不是笔误。

同空间 ProPhoto 转换仍保留参考实现中的近单位 CAT02 往返矩阵，不能擅自换成纯单位矩阵或只执行 CCTF，否则会产生小但真实的输出差异。

### 10.5 CAM16-UCS 色域与明度压缩

RGB 转到 CAM16-UCS 后，使用 `J′、M′、h`。目标色域边界由 `C_max(J′,h)` 表给出：

- 表尺寸 64×720；
- J′ 从 1 到 110；
- hue 覆盖全圆；
- 每格通过二分搜索求色度边界，上界 150；
- 按输出空间缓存。

定义：

\[
d=\frac{M^\prime}{C_{max}}
\]

超过 knee threshold 后：

\[
x=\frac{d-T}{L-T},\qquad
y=\frac{x}{(1+x^p)^{1/p}}
\]

\[
d^\prime=T+(L-T)y
\]

最后保持 hue 重建颜色。

默认 chroma knee 为 `(T,L,p)=(0,1,6)`。threshold 为 0 意味着有彩度像素都会进入平滑 roll-off，因此“被 knee 触碰的像素比例”不等于“原图超色域比例”；后者应看压缩前的 outside 统计。

默认 lightness knee 为 `(0.7,1.0,2.2)`，以白点 J′ 归一化。它会改变高光明度，所以这一步既是色域映射，也是输出 look 的一部分。

源码：`engine/src/core/cam16.cpp:216-234`、`engine/src/shaders/gamut.metal:35-123`。

### 10.6 扫描空间处理、EDR 与 CCTF

真实顺序为：

```text
XYZ→RGB
→ CAM16-UCS
→ scanner blur
→ unsharp
→ 可选片孔／片边扫描光
→ 可选 EDR
→ CCTF
```

EDR 是相纸 profile 提供的可选 SDR 可编辑性映射，不是 HDR 输出。它将常规印相线性 Y 映射到扩展 Y，默认关闭；没有对应相纸校准表时不能伪造，直接扫胶片和 DI 不使用它。

默认输出为 ProPhoto RGB、CCTF encoded。ProPhoto／ROMM 使用 γ1.8 主体和 `1/512` 线性 toe，不是 sRGB 曲线。

源码：`engine/src/pipeline/pipeline.cpp:2025-2064`、`engine/src/core/profile.hpp:61-64`。

---

## 11. Layer 2：扫描后的数字调色

Layer 2 在 Swift／Metal 应用端运行，不进入 C++ 材料引擎。输入是 CCTF 编码后的 ProPhoto，真实顺序为：

1. 白平衡；
2. 曝光、对比度、亮度；
3. 高光、阴影；
4. 黑白点；
5. 饱和度；
6. 色彩平衡；
7. 曲线；
8. 最多 8 个局部 masks；
9. 暗角；
10. saturate 到纹理范围。

曝光使用 γ2.2 伪线性域：

\[
c\leftarrow\left(c^{2.2}\cdot exposureGain\right)^{1/2.2}
\]

对比度和色调区域围绕 ProPhoto 编码中灰 pivot（约 0.3857），而不是固定 0.5。

曲线顺序为 luma → RGB master → 单通道。局部 mask 复用同一套 `layer2Tone`，保证全局与局部“+1 档”等含义一致；mask 覆盖范围在全局调整前的图像上计算，因此移动全局曝光不会重新定义高光选区。

**边界**：白平衡、局部蒙版和暗角不是乳剂或相纸的实测属性，不应写进胶片 profile。

引擎几何和导出几何也要按代码位置理解：引擎 film prefix 在自动曝光前执行几何；导出在 Layer 2 后通过 `printGeometry` 完成输出 framing、旋转和重采样，两者不能混写成同一个任意位置的“后期裁剪”。

源码：`modern_UI/Spektrafilm/Spektrafilm/Model/Adjustments.swift`、`modern_UI/Spektrafilm/Spektrafilm/Canvas/Shaders.metal:261-404`。

---

## 12. 画布、导出与软打样

### 12.1 主画布

```text
引擎输出 ProPhoto 编码纹理
→ Layer 2
→ 带 ProPhoto／ROMM tag 的 CAMetalLayer
→ ColorSync 转到显示器
```

当前画布**不执行**自定义 `outputTransform`。原图预览也进入同一工作空间，保证 before／after 比较的是渲染结果而非两个色彩空间。

`Canvas/Shaders.metal` 文件头仍有画布转 Display P3 的旧注释，与当前 `Renderer.swift` 和 `MetalCanvasView.swift` 不一致，应以实际调用为准。

源码：`modern_UI/Spektrafilm/Spektrafilm/Canvas/Renderer.swift:1-28, 618-681`。

### 12.2 普通文件导出

`Exporter.filePixels` 的顺序为：

```text
全尺寸引擎渲染
→ Layer 2
→ 输出几何
→ 输出尺寸重采样
→ 一次目标空间 output transform
→ ImageIO 写文件并标记目标色彩空间
```

目标变换为：

1. 源空间 CCTF decode；
2. CAT02 色适应的线性 RGB→RGB 矩阵；
3. 目标空间 CAM16-UCS 色域压缩；
4. 目标空间 CCTF encode。

导出关闭第二次 lightness compression，因为引擎输出阶段已经做过；保留目标色域 chroma knee。写入器只负责位深、容器、EXIF 和 tag，不再让 Core Graphics 隐式进行第二次颜色转换。

当前内置 recipe 列表包含 **TIFF 16-bit—ProPhoto**；通用 recipe 的默认／回退空间又可能是 Display P3。因此讨论“默认导出空间”时必须指明具体 recipe，不能只沿用旧架构文档中的一句“TIFF 默认 Display P3”。

源码：`Exporter.swift:344-450, 517-579`、`ExportRecipe.swift:696-702`、`Canvas/Shaders.metal:806-848`。

### 12.3 SoftProof

SoftProof 直接复用 `Exporter.filePixels`：

- 全尺寸像素与文件路线相同；
- 目标空间和 output transform 相同；
- 页面显示只对同一结果做一次降采样；
- 色域统计来自全尺寸输出，不来自缩略图。

这使“proof is the file”成为代码结构上的性质，而不是两套步骤碰巧一致。

源码：`modern_UI/Spektrafilm/Spektrafilm/Export/SoftProof.swift:20-45, 176-218`。

---

## 13. print LUT、直接扫描与数字中间片

### 13.1 print LUT 快速预览

每张已提供 LUT 的相纸具有 33³ 表：

- 输入：按 LUT 自己的密度轴归一化的负片 CMY 密度；
- 输出：**Display P3、已编码**的印相 RGB；
- 应用：三线性插值；
- 资源：`print_luts.json` 和烘焙常量。

它烘焙的是“已显影负片 → 放大机＋相纸＋扫描”的逐像素部分，不表示整个主引擎都使用 LUT。

**颗粒和 halation 已经在输入负片中，会继续经过 LUT。** LUT 只是不负责生成它们。print glare、contrast mask 等空间性或独立印相过程则不能被这张点表完整表达。

LUT 与配对胶片的染料光谱耦合；换用其他胶片属于误差未同等保证的近似，接口会返回 pairing 信息和 warning。修改印相参数也不会自动重烘资源 LUT。

源码：`engine/resources/print_luts.json`、`engine/src/core/print_lut.hpp`、`engine/src/pipeline/engine.cpp:1482-1558`。

### 13.2 `spk_export_di`：历史命名的归一化密度接口

\[
D_{norm}=clip\left(\frac{D-lo}{hi-lo},0,1\right)
\]

输出按 print LUT 各通道密度轴归一化的负片，可配合 `.cube` 的 `[0,1]` domain 使用。它是材料密度数据，不是普通颜色图像。

应用曾用其制作“DI package”，该应用路线已经退役；接口仍用于引擎探针、parity 和 LUT 相关工作。Layer 2 不应烘焙进去，因为它按定义是 pre-print 数据。

源码：`engine/include/spektrafilm/spk_engine.h:294-309`、`engine/src/pipeline/engine.cpp:1560-1618`。

### 13.3 当前产品的 Digital Intermediate

当前 DI 使用 `spk_render_digital_intermediate`：

1. 复用当前 session 的全尺寸负片，不改变画布相纸；
2. 以相纸灵敏度定义 printing density，逐波长去除片基；
3. 让中性灰阶通过当前胶片，建立材料自己的中性响应；
4. 反转中性曲线，保持中灰、灰阶中性和胶片反差；
5. 在 Pointer 色域内的重建光谱上拟合带中性约束的 3×3，将 film RGB 转到工作 RGB；
6. 可选在 Oklab 蓝—紫扇区应用有窗 hue rotation 和 chroma scale；
7. 使用 Kodak Cineon log 编码。

\[
code=\frac{685+300\log_{10}\left[L(1-b)+b\right]}{1023}
\]

\[
b=10^{(95-685)/300}
\]

片基对应 code 95。输出为 ProPhoto 原色、16-bit、无 ICC tag 的 TIFF，EXIF `ColorSpace` 标为 Uncalibrated。第二页是可观看的 DI view，旁边提供到 ProPhoto RGB 和 Rec.709 的 view LUT。

Post-Dev／Layer 2 不烘焙进 DI。DI 是后续调色的起点，不是最终成片；正片没有负片橙色 mask 和反转过程，因此该接口拒绝 slide film。

源码：`engine/src/core/digital_intermediate.cpp`、`engine/src/shaders/nodes.metal:403-460`、`engine/src/pipeline/engine.cpp:1620-1690`、`Exporter.swift:482-515`。

### 13.4 直接扫描胶片

`io.scan_film=true` 跳过放大机和相纸显影，直接扫描胶片染料。它回答“胶片本身在扫描观察条件下是什么样”，不是“负片印到相纸上是什么样”。

### 13.5 三条路线对照

| 路线 | 输入 | 输出语义 | 主要用途 |
|---|---|---|---|
| print LUT | 已显影负片密度 | 编码 Display P3 | 快速相纸预览 |
| `spk_export_di` | 已显影负片密度 | 归一化材料密度 | LUT、探针、历史密度包 |
| 当前 Cineon DI | 已显影负片密度 | ProPhoto 原色 Cineon code | 后续数字调色 |

---

## 14. 参数归属、缓存与计算成本

引擎将参数分为 shoot 与 print 两类。核心收益是修改相纸或印相参数时可以重用负片。

| 类别 | 例子 | 影响位置 | 典型重算 |
|---|---|---|---|
| 输入／shoot | 输入空间、几何、自动曝光 | 场景光与构图 | 负片及之后 |
| 场景 placement | Scene Latitude、曝光补偿 | 落在胶片曲线的位置 | 负片及之后 |
| 胶片材料 | film stock、曲线 gamma、DIR | 染料密度 | 负片及之后 |
| 胶片空间效应 | 颗粒、镜头、halation、片边 | 负片密度与空间结构 | 负片及之后 |
| 印相／print | print stock、光源、M／Y shift | 相纸曝光与颜色 | 重用负片，重印 |
| 相纸显影 | CDF morph、developer exhaustion | 相纸响应 | 重用负片，重印 |
| 扫描／输出 | 黑白点、glare、scanner blur、EDR | XYZ／工作 RGB | 印相后段或重印 |
| Layer 2 | 白平衡、曲线、mask、暗角 | 扫描后 look | 应用端纹理 pass |
| 导出 | 目标空间、尺寸、格式 | 文件像素与容器 | 应用端输出链 |

主要缓存：

- 各 tier 的已显影负片；
- 已生成的 print；
- 按胶片与灵敏度缓存的 `tc_lut`；
- 按输出空间缓存的 CAM16 `C_max`；
- 按源／目标空间与压缩参数缓存的 output-transform setup。

仓库记录过 45 MP 全渲染和 LUT 预览的性能数字，但这些数字依赖硬件、帧、资源温度与当时代码，不应写成当前环境的普遍保证。

---

## 15. Metal 与 Vulkan 的能力差异

以下为当前项目覆盖文档所描述的总体边界；运行时仍应以 `capabilities.backend.unsupported_features` 为准。

| 能力 | Metal／macOS | Vulkan／Windows／Linux |
|---|---|---|
| 光谱、曲线、DIR、CAM16 主链 | 支持 | 支持 |
| 颗粒、亚层和微结构 | 支持 | 支持；不保证逐位等于 Metal |
| glare、boost、黑白校正 | 支持 | 支持 |
| Scene Latitude 测量 | 支持 | 支持 |
| Scene Latitude 应用 | 支持 | 当前拒绝 |
| contrast mask、Cineon DI、片边、日期后背 | 支持 | 当前拒绝 |
| 背面反射 halation | 支持 | 当前拒绝相关 kernel |
| EDR | 支持具备校准表的相纸 | 像素 API 有，普通 host／SDR TIFF 不一定可达 |
| 显示与文件色彩管理 | ProPhoto＋ColorSync／目标空间导出 | 当前桌面链更偏向 sRGB，显示 profile 能力不同 |

参考：`engine/PORT_NOTES.md`、`engine/WINDOWS_FEATURE_COVERAGE.md`、`desktop/PARITY.md`。

这些差异不改变本文的色彩科学主线，但意味着“同一个参数名存在”不等于“每个后端都能执行同一物理过程”。不支持的路径应明确拒绝，而不是静默退回另一种结果。

---

## 16. 常量与量纲速查

| 量 | 当前值或约定 | 位置 |
|---|---|---|
| 波长 | 380–780 nm，5 nm，81 点 | `core/spectral.*` |
| 常见上游曲线 | 256 点，logE −3…+4；代码允许通用 K | profile |
| 上采样 LUT | 192×192×3；源光谱 192×192×81 | `hanatos/spectra_lut` |
| 中灰 | 线性 0.184 | `pipeline.cpp:51`、`printing.cpp:9` |
| 印相探针 | sRGB 灰 0.184 | `kMidgrayProbeColourSpace` |
| 默认放大机光源 | TH-KG3 | `EnlargerParams` |
| 默认 neutral pack | C0／M65／Y55，可由数据库覆盖 | `EnlargerParams` |
| App filter shift scale | 40；引擎结构体默认 1 | App 参数下发／`EnlargerParams` |
| DIR 同层 gamma | 0.341／0.324／0.273 | `DirCouplersParams` |
| DIR 扩散 | 20 µm 核＋200 µm 尾，尾权重 0.06 | `DirCouplersParams` |
| 背面反射片基厚度 | 默认 120 µm | `HalationParams` |
| 扫描黑白目标 | 黑 0.01，白 0.98 | `ScannerParams` |
| CAM16 C_max | 64×720，J′ 1…110，色度二分上界 150 | `cam16.cpp` |
| 默认 chroma knee | 0／1／6 | `GamutCompressSpec` |
| 默认 lightness knee | 0.7／1.0／2.2 | `GamutCompressSpec` |
| print LUT | 33³，编码 Display P3 | `print_luts.json` |
| 工作精度 | 图像 float32；setup 多用 double | engine／build 配置 |
| Cineon | 685＋300 log10，code 归一化到 1023 | DI kernel |

---

## 17. 测量、不变量与已知陷阱

### 17.1 仓库记录的 parity 结果

以下是**仓库记录**，不是本次在 Windows 上重新运行的结果：

| 检查 | 覆盖 | 仓库记录 |
|---|---|---|
| `parity_setup.py` | setup 常量 | 0 失败，部分逐位一致 |
| `parity_schema.py` | wire 字段和 stock | 一致，含记录的已知项 |
| `parity_render.py` | 27 个配置、1 MP | 0 失败，最大约 2.3e-5 |
| `parity_session.py` | 同一会话逐字段 | 0 失败 |
| `parity_grain.py` | 多密度 mean／std／skew | 0 失败 |
| `parity_lut.py` | print LUT、LUT apply、DI | 表逐位一致，其他误差在既定门槛内 |

这些数字用于说明项目如何验证，不应替代当前变更后的重新测试。

### 17.2 色彩相关的高风险点

1. **随机会伪装成渲染差异**：glare 和非 exact 颗粒必须先控制。
2. **profile 含 NaN**：在 setup 清理，不依赖 fast-math kernel 分支。
3. **输入单一会让测试集体失明**：只测线性输入无法发现编码文件问题，应测试“同义不同表示得到同一渲染”的不变量。
4. **外部 RAW 开发者不一定交付场景线性**：tone curve 后的“+1 EV”不再等于线性 gain。
5. **紫色误差是结构性的**：不要把它当作单个矩阵 bug 任意修。
6. **矩阵存储方向很重要**：错误通常表现为合理但偏色的照片，而不是 crash。
7. **印相探针用 sRGB 灰**：改动会移动整条 print balance。
8. **胶片曝光补偿不是成片亮度滑块**：默认放大机会重新配平。
9. **色彩宽容度不等于色调宽容度**：仓库对同一胶片／相纸组合的测量表明，以特定色度峰值 50% 为界时，色彩窗口小于 ISO 色调窗口；引用数字必须保留材料与判定条件。
10. **全绿测试不等于画布正确**：实际显示、裁切、直方图和导出都要分别验证。

---

## 18. 推荐的实验方法

### 18.1 先固定确定性条件

研究用内部参数可设置为：

```text
debug.deactivate_stochastic_effects = true
camera.auto_exposure = false
camera.exposure_compensation_ev = 0
enlarger.print_exposure_compensation = false
enlarger.normalize_print_exposure = false
```

其中部分是引擎内部路径，不一定是公开 wire 字段；线上字段以 `params.cpp` schema 为准。若实验对象就是颗粒或 glare，不应机械关闭它们，而应固定 seed、sampler 和 tier，并单独报告随机性。

### 18.2 三组高信息量探针

1. **中性灰 ramp**：输入中灰附近 ±6 stop 灰阶，读取输出 XYZ／Y，观察场景 EV 到印相 Y 的传递曲线、toe 和 shoulder。
2. **单色度 ramp**：固定色度，仅改变场景 EV，观察彩度随曝光的变化；必须记录色度、材料组合和彩度边界定义。
3. **光谱往返**：RGB→重建光谱→XYZ→RGB，按色相报告 dE 和 hue rotation，重点观察蓝紫区域。

### 18.3 分层验证，而非只看最终照片

| 层级 | 应检查的内容 |
|---|---|
| setup | 光源、滤色片、灵敏度、`tc_lut`、曲线和矩阵 |
| 负片 | raw exposure、logE、染料密度、DIR 和颗粒统计 |
| 印相 | 相纸曝光、preflash、相纸密度 |
| 扫描 | XYZ、黑白点、glare 和线性 RGB |
| 输出 | CAM16、EDR、CCTF、目标空间变换 |
| 应用 | Layer 2、几何、画布、文件与 SoftProof 一致性 |

### 18.4 可用工具

- `engine/tests/dump_setup.cpp`：导出 setup 量；
- `engine/tests/bw_checks.py` 等最小探针；
- `engine/tests/parity_*.py`：与上游 Python oracle 对比，需要对应参考树；
- `SPEKTRAFILM_NODE_TIMINGS=1`：逐节点计时；
- 实时画布日志与真实窗口捕获：验证 GPU 渲染确实到达屏幕。

---

## 19. 设计评价与模型边界

### 19.1 值得学习的设计

**材料、渲染和 look 分离。** 调显示问题不会意外改写 Portra 的实测响应。

**光谱准确性与图像性能同时成立。** setup 缩并、寄存器积分、分层缓存避免了每像素 81 通道图像的成本。

**效果位于正确物理域。** 曝光在线性光域，D-logE 在对数曝光域，DIR 在显影中，颗粒在染料密度域，放大机校色在照明光谱域，glare 在 XYZ 域，Layer 2 在编码扫描空间。

**输出数学只有一份权威来源。** 矩阵、CCTF、CAM16 和 C_max 由引擎提供，前端不另起一套色彩库；SoftProof 与导出复用同一像素函数。

### 19.2 不能忽略的边界

- 输入相机 profile 和外部 RAW decode 本身已经是一种场景估计，无法恢复唯一原始辐射；
- RGB→光谱欠定，紫色和窄带颜色尤其困难；
- 色域压缩本身会改变 look，不是无损色彩管理；
- print LUT 是派生近似，与配对负片和相纸耦合；
- Cineon DI、归一化密度 TIFF 和普通成片具有不同语义；
- float16 不适合直接替换当前 log／光谱计算；
- 性能与 parity 数字必须附测量环境，不能脱离上下文引用。

---

## 20. 源码阅读路线

1. **参数与材料**  
   `engine/src/core/params.hpp`  
   `engine/src/core/profile.hpp`  
   `engine/src/core/profile.cpp`

2. **输入与预处理**  
   `modern_UI/Spektrafilm/Spektrafilm/Import/ImageDecoder.swift`  
   `engine/src/pipeline/pipeline.cpp:563-867, 1846-1907`

3. **RGB→胶片曝光**  
   `engine/src/core/hanatos.cpp`  
   `engine/src/shaders/nodes.metal:108-163`

4. **胶片显影与空间效应**  
   `engine/src/core/curves.cpp:98-165`  
   `engine/src/pipeline/pipeline.cpp:1020-1307, 1910-1990`  
   `engine/src/shaders/spk_common.h`

5. **印相**  
   `engine/src/core/printing.cpp`  
   `engine/src/pipeline/contrast_mask.cpp`  
   `engine/src/core/curves.cpp:167-257`

6. **扫描与输出**  
   `engine/src/pipeline/pipeline.cpp:1683-1765, 1993-2086`  
   `engine/src/core/cam16.cpp`  
   `engine/src/shaders/gamut.metal`

7. **Layer 2 与显示**  
   `modern_UI/Spektrafilm/Spektrafilm/Canvas/Shaders.metal:261-404`  
   `modern_UI/Spektrafilm/Spektrafilm/Canvas/Renderer.swift`

8. **导出、SoftProof 与 DI**  
   `modern_UI/Spektrafilm/Spektrafilm/Export/Exporter.swift`  
   `modern_UI/Spektrafilm/Spektrafilm/Export/SoftProof.swift`  
   `engine/src/core/digital_intermediate.cpp`  
   `engine/src/pipeline/engine.cpp:1482-1690`

9. **背景与约束**  
   `ARCHITECTURE.md`  
   `AGENTS.md`  
   `API-SPEC-callable-render-service.md`  
   `engine/PORT_NOTES.md`  
   `engine/WINDOWS_FEATURE_COVERAGE.md`

---

## 21. 术语表

| 术语 | 含义 |
|---|---|
| spectral upsampling | 从三个刺激值重建光谱；本项目使用 Hanatos 2025 LUT 与可选修正 |
| tc／triangle→square | 色度三角形到方形 LUT 坐标的映射 |
| raw exposure | 三层乳剂分别接收的线性曝光，不是显示 RGB |
| characteristic curve | 密度相对 log 曝光的响应曲线 |
| DIR coupler | 显影抑制剂释放化合物，形成同层和层间抑制 |
| interimage effect | 一层显影影响其他层显影的现象 |
| halation | 光经乳剂、片基和背面反射后再次曝光形成的光晕 |
| dye cloud | 银颗粒周围形成的染料云，影响颗粒空间形态 |
| print glare | 印相观察阶段的 XYZ veiling field，不是负片 halation |
| CAT02／CAT16 | 色适应变换；当前输出 RGB 用 CAT02，Hanatos 输入用 CAT16 |
| CAM16-UCS | 色貌模型的一致颜色空间，用于明度与色度压缩 |
| CCTF | 色彩空间传递函数，负责编码／解码，不负责改变原色 |
| EDR | 本项目中相纸的可选 SDR 可编辑性映射，不是 HDR 输出 |
| DI | Digital Intermediate；当前产品指负片经独立反转后得到的 Cineon log |
| SoftProof | 使用实际导出像素链生成的目标文件软打样 |
| parity | 与上游参考实现逐量或逐像素对比的验证方式 |

---

## 22. 验证说明

本文是两份已有分析的合并校订版，依据当前工作区源码静态整理。重点修正了：

- 曝光补偿与 Hanatos 的顺序；
- “引擎内部没有 RGB 工作空间”的绝对化表述；
- print LUT 与颗粒／halation 的关系；
- 旧密度 DI 与当前 Cineon DI 的边界；
- Layer 2 局部 masks；
- EDR、扫描空间校正和 CCTF 的顺序；
- 当前 DIR 默认值与内置 TIFF recipe 的表述。

本次环境为 Windows，未运行 macOS／Metal 构建、应用测试或上游 Python parity harness。文中的仓库测量仅作为项目记录引用，不构成本次实测声明。

如果继续将其发展为正式开发规范，建议下一步为每个阶段补充“输入空间—运算—输出空间—参数—测试”的验收矩阵，并用固定 RAW、固定 profile、受控随机性的配置建立跨阶段基准。
