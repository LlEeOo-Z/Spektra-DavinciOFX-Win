# SpektraLab 胶片模拟与色彩科学实现链路分析

> 分析对象：当前工作区中的 SpektraLab 源码。  
> 主线平台：macOS 应用、C++20 引擎、Metal 计算内核、SwiftUI／Metal 前端。  
> 分析方法：静态阅读当前检出的源码与项目内文档；本文不是功能宣传说明，而是按真实执行顺序整理的数据流与色彩科学说明。

---

## 1. 先给结论：它模拟的不是“颜色”，而是一条照相系统

SpektraLab 的核心不是给照片套一个胶片 LUT，也不是用几条任意曲线模仿胶片色调。它把数字照片重新送回一条虚拟照相链路：

1. 把场景线性 RGB 重建为胶片三层乳剂所感受到的曝光；
2. 用实测的 D-logE 曲线把曝光显影为染料密度；
3. 加入层间抑制、颗粒、光晕、镜头和片边等过程；
4. 让负片的光谱密度通过放大机光源和二向色滤色片，投射到相纸；
5. 用相纸自己的曲线显影；
6. 再用观察光源与 CIE 1931 配色函数“扫描”相纸，得到 XYZ；
7. 转换到工作 RGB，做感知色域压缩、扫描后处理和输出编码；
8. 最后才由应用层做类似扫描件调色的 Layer 2，并显示或导出。

因此，它的“胶片味”至少由五类因素共同形成：

- **光谱因素**：光源、乳剂感色灵敏度、染料光谱密度、相纸灵敏度、观察者配色函数；
- **非线性因素**：胶片与相纸各自的 D-logE 响应；
- **空间因素**：颗粒、DIR 扩散、镜头模糊、halation、扫描模糊和锐化；
- **观察与显示因素**：XYZ 到 RGB、色适应、CAM16-UCS 色域与明度压缩、CCTF；
- **后期审美因素**：Layer 2 的白平衡、曲线、局部蒙版、饱和度等。

最重要的一条工程原则是：**不要为了修显示或渲染问题去改写实测材料模型。** 场景 placement 在胶片之前，输出 headroom 在印相之后，最终 look 在 Layer 2；胶片／相纸 profile 描述的是材料能力，不是任意调色面板。

### 1.1 一句话理解

> SpektraLab 是“场景光 → 负片 → 暗房印相 → 扫描 → 数字调色”的可计算模型，而不是“输入 RGB → 胶片色 RGB”的单次颜色映射。

### 1.2 代码与职责边界

| 部分 | 职责 |
|---|---|
| `engine/src/core/` | profile、光谱、色彩空间、Hanatos、曲线、CAM16、印相等核心数学 |
| `engine/src/pipeline/` | 真实节点顺序、session、缓存、渲染调度 |
| `engine/src/shaders/` | Metal 每像素、滤波、光谱积分、颗粒、色域压缩等内核 |
| `modern_UI/.../Import/` | RAW／平面文件解码与输入色彩管理 |
| `modern_UI/.../Canvas/` | Layer 2、画布显示、输出变换 |
| `modern_UI/.../Export/` | 全尺寸导出、软打样、数字中间片与文件写入 |

运行时没有 Python 渲染进程，也没有 CPU 渲染后备路径。Swift 与 C++ 引擎通过手写 C ABI 和 JSON 参数通信，像素留在 Metal texture／buffer 中。

---

## 2. 端到端总图

```mermaid
flowchart TD
    A[RAW 或平面图像] --> B[解码为场景线性 ProPhoto RGB]
    B --> C[可选 CCTF 解码、几何变换、自动曝光]
    C --> D[Scene Latitude 标量增益]
    D --> E[Hanatos 2025 RGB 到胶片三层曝光]
    E --> F[曝光补偿、可选高光处理]
    F --> G[镜头、片边与日期曝光、halation]
    G --> H[log10 曝光]
    H --> I[胶片 D-logE 曲线]
    I --> J[DIR 同层与层间抑制]
    J --> K[泊松颗粒、染料云与微结构]
    K --> L[负片染料密度]

    L --> M{输出路线}
    M -->|正常印相| N[放大机光源与 CMY 滤色片光谱积分]
    N --> O[可选 contrast mask 与 preflash]
    O --> P[相纸显影曲线]
    P --> Q[观察光源乘 CIE 1931 CMF 光谱积分]
    Q --> R[XYZ 黑白点校正与可选 print glare]
    R --> S[XYZ 到 RGB 与 CAT02 色适应]
    S --> T[CAM16-UCS 色域和明度压缩]
    T --> U[扫描模糊、锐化、片边扫描光]
    U --> V[可选 EDR]
    V --> W[ProPhoto CCTF 编码]
    W --> X[应用 Layer 2 扫描后调色]
    X --> Y[ProPhoto 画布由 ColorSync 显示]
    X --> Z[目标空间输出变换后导出]

    M -->|直接扫描胶片| Q
    M -->|数字中间片| AA[去片基 printing-density 读取]
    AA --> AB[中性曲线反转、3x3 拟合、可选蓝色补偿]
    AB --> AC[Cineon log 编码]

    L --> AD[print LUT 快速预览或归一化密度表支路]
```

正常主链路中，图像的数据表示会多次改变，不能把所有阶段都称为“RGB 调色”：

| 阶段 | 主要数据表示 | 大致含义 |
|---|---|---|
| 输入至 Scene Latitude | 每像素 3 通道线性 RGB | 场景辐射的工作空间估计 |
| Hanatos 输出 | 每像素 3 通道 raw exposure | 胶片三层分别接收的曝光 |
| 显影后 | 每像素 3 通道染料量 | 不是显示 RGB，而是材料密度参数 |
| 光谱节点内部 | 寄存器中的 81 波长循环 | 光源、密度、灵敏度或 CMF 的积分 |
| 相纸扫描后 | 每像素 XYZ | 在规定观察光源下的三刺激值 |
| 输出编码前 | 线性工作 RGB | 默认 ProPhoto RGB 原色 |
| 引擎输出与 Layer 2 | CCTF 编码工作 RGB | 默认 ProPhoto／ROMM 编码值 |
| DI 输出 | Cineon code value | 不是显示空间，也不应套普通 ICC 解释 |

---

## 3. 色彩科学的“地基”：波长、材料数据与预计算

### 3.1 光谱离散方式

引擎使用 **380–780 nm、5 nm 步长，共 81 个波长**。胶片、相纸、光源、二向色滤色片和 CIE 1931 2° 配色函数都在这个网格上组合。

这里有一个关键的性能设计：主链路虽然进行真实光谱积分，但**不会为整幅图像分配 `宽 × 高 × 81` 的光谱数组**。

- Hanatos 的 81 波长光谱在 setup 时先与胶片感色灵敏度缩并成三维查找表；
- 印相和扫描时，每个像素只在寄存器中循环 81 个波长，输入三个通道、输出三个通道；
- 因而“物理上是光谱模型”不等于“内存中保存每像素完整光谱”。

相关源码：`engine/src/core/spectral.cpp`、`engine/src/core/hanatos.cpp`、`engine/src/shaders/nodes.metal`。

### 3.2 profile 中到底有什么

胶片／相纸 JSON 不是一张“颜色预设表”，主要字段包括：

| 数据 | 作用 |
|---|---|
| `log_sensitivity[81][3]` | 三层乳剂或相纸通道的光谱感色灵敏度；实际灵敏度为 `10^log_sensitivity` |
| `channel_density[81][3]` | 单位染料量在各波长产生的光谱密度 |
| `base_density[81]` | 片基、灰雾或材料基础密度 |
| `log_exposure[K]` | 实测曲线的对数曝光横轴 |
| `density_curves[K][3]` | 三通道 D-logE 响应 |
| `density_curves_layers[K][3][3]` | 可选的乳剂亚层曲线数据 |
| Hanatos 窗口／曲面参数 | 可选的光谱适应修正 |
| 相纸 `density_curves_model` | 用多组 CDF 拟合相纸显影曲线 |
| EDR 表 | 相纸原生 Y 到扩展 Y 的校准关系 |

曲线进入图像路径前会按通道减去最小密度，得到 `normalized_curves`。这样后续染料量和片基密度可以分别处理；但放大机的中灰探针故意使用原始曲线，避免 print balance 被 toe offset 移动。

源码：`engine/src/core/profile.cpp:49-175`、`engine/src/core/printing.cpp:110-147`。

### 3.3 实测数据中的 NaN 如何处理

部分实测 profile 在紫外或红外端没有数据，以 NaN 标记。引擎不是在每个像素循环里反复判断 NaN，而是在 setup 阶段把无效的照明×灵敏度项清零；`density_to_light` 也保持与参考实现一致的无效波长处理。

这既是性能选择，也是数值正确性选择：Metal 内核不能依赖 fast-math 下仍保留 NaN 检查。

源码：`engine/src/core/spectral.cpp:115-138`、`engine/src/core/printing.cpp:11-19`。

### 3.4 setup 阶段预先算什么

| 预计算内容 | 为什么提前做 |
|---|---|
| Hanatos `192 × 192 × 3` 的 `tc_lut` | 把 `192 × 192 × 81` 光谱表与当前胶片灵敏度缩并，像素阶段不再做 81 维重建 |
| 胶片曲线插值表与倒数步长 | 加速 D-logE 查值 |
| DIR 前的反解曲线 `curves0` | 让耦合校正后的 logE 能重新映射到正确密度 |
| 放大机合成光谱与 paper sensitivity | 固定光源、滤色片和相纸后，可复用每像素积分常量 |
| 中灰探针与归一化增益 | 让印相曝光以材料中灰为锚点 |
| 相纸 CDF 曲线 morph | 把用户参数折进曲线表 |
| 输出空间 `C_max(J′, h)` 表 | 避免每像素求色域边界 |
| 色彩矩阵与色适应矩阵 | 统一由引擎自己的色彩数据生成 |

默认胶片／相纸组合为 `kodak_portra_400`／`kodak_portra_endura`。资源目录既包括上游胶片和相纸 profile，也包括产品自己的黑白材料、Multigrade 相纸及其他 profile；不能把 profile 文件数量直接理解为“多少款胶片”。

---

## 4. 输入：先得到可信的场景线性光，再谈胶片

### 4.1 RAW 与平面文件

应用的 linear decode 会关闭自动亮度提升、阴影 boost、gamut mapping、local tone map 和 EDR，最终生成顶层行优先的 float32 RGBA，色彩空间为**线性 ProPhoto RGB**。用于“原图”对比的 display decode 不进入胶片引擎。

未标记的浮点或 16-bit 平面文件按线性 ProPhoto 处理。引擎入口丢弃 alpha，后续只有 RGB 三个材料／颜色通道。

默认：

```text
io.input_color_space   = ProPhoto RGB
io.input_cctf_decoding = false
io.output_color_space  = ProPhoto RGB
io.output_cctf_encoding = true
```

`input_cctf_decoding=false` 不是少做了一步，而是避免对已经线性的数据二次解码。若外部软件交付的是 gamma 编码 TIFF，就必须按真实编码正确处理；否则自动曝光、曝光补偿和光谱重建都会建立在错误的光量上。

源码：`modern_UI/Spektrafilm/Spektrafilm/Import/ImageDecoder.swift`、`engine/src/core/params.hpp:407-423`。

### 4.2 几何与自动曝光

自动曝光在几何处理后测量。中灰锚点为：

\[
G=0.184
\]

传统测光得到 `exposure = measured / G`，所需 EV 为：

\[
EV=-\log_2(exposure)
\]

实际乘到线性 RGB 上的增益为：

\[
g=2^{EV}
\]

支持的测光方式包括：

- `center_weighted`：中心高斯权重；
- `average`：平均亮度；
- `median`：中位数；
- `balanced`： trimming 后的对数平均；
- `center`：中心加权的对数平均；
- `protect_highlights`：在 balanced 基础上限制高光风险；
- `protect_shadows`：在 balanced 基础上限制阴影风险。

黑边等样本通过中灰以下 12 档的 floor 限制其对测光的支配。源码：`engine/src/pipeline/pipeline.cpp:51-62, 563-867`。

### 4.3 Scene Latitude：仍在场景侧调整 placement

Scene Latitude 位于自动曝光之后、光谱重建之前。它根据每个像素的亮度或范数计算**标量增益**，三通道一起乘，因此这里主要改变场景在胶片曲线上的位置，而不是直接改变染料颜色。

可选 norm 包括 power、Y、max；stop 坐标范围为 ±24。核心区间可保持恒等，阴影提升有界，避免无限抬黑。之后的曝光补偿仍然作用于 Hanatos 输出的胶片 raw exposure。

源码：`engine/src/pipeline/scene_latitude.cpp`、`engine/src/shaders/scene_latitude.metal`。

---

## 5. Hanatos 2025：从 RGB 到胶片三层曝光

这是整条链路最关键的入口，也是“数字 RGB 如何变成光谱曝光”的答案。

### 5.1 先做色适应和色度表示

输入 RGB 先转 XYZ，并用 **CAT16** 适配到胶片 profile 的 reference illuminant。随后计算：

\[
b=X+Y+Z
\]

\[
x=\frac{X}{b},\qquad y=\frac{Y}{b}
\]

`x、y` 描述色度，`b` 保留整体光量尺度。

再把 xy 色度三角形映射到方形查表坐标：

\[
t_c=\left((1-x)^2,\;\frac{y}{1-x}\right)
\]

### 5.2 光谱在 setup 时被“折进”胶片眼睛

资源中的 Hanatos 光谱表尺寸为 `192 × 192 × 81`。对当前胶片，引擎预先计算：

\[
T_c(u,v)=\sum_{\lambda}R(u,v,\lambda)\,S_c(\lambda)
\]

其中：

- `R(u,v,λ)` 是重建光谱；
- `S_c(λ)` 是胶片第 c 层的灵敏度；
- `T_c(u,v)` 就是该色度在三层乳剂上产生的相对响应。

所以运行时只需：

1. 对 `tc_lut` 做 Mitchell 双三次采样；
2. 得到三个乳剂响应；
3. 乘回 `b`，得到三个 raw exposure。

\[
E_c=b\cdot T_c(t_c)
\]

**输出直接是胶片三层曝光，不是先存一张 81 通道光谱图再转回 RGB。**

### 5.3 可选修正也在查表阶段折叠

- 输入 xy 色域压缩默认开启，把不可查表的输入坐标合理收进定义域；
- profile 可带适应窗口，限制 UV／IR 等波段；
- 可选适应曲面用于有界的光谱响应修正，默认不开启；
- 这些修正尽量在 setup 阶段折进 LUT，而不是增加每像素成本。

源码：`engine/src/core/hanatos.cpp`、`engine/src/shaders/nodes.metal:108-163`。

### 5.4 为什么它仍可能偏紫

RGB 到光谱是欠定问题：三个数不能唯一决定 81 个波长。平滑光谱先验对双峰或窄带光谱的表达能力有限，项目记录的往返误差在紫色／紫罗兰区域尤其明显，并伴随向蓝色偏移的倾向。

这不是简单把某个矩阵系数调大就能彻底解决的问题，而是重建方法的结构性边界。DI 中的 Oklab 蓝色扇区补偿是针对该链路的专门修正，不应被误认为整个光谱问题已经消失。

---

## 6. 胶片曝光：物理尺度、镜头、片边和 halation

### 6.1 曝光补偿

Hanatos 之后，曝光补偿为：

\[
E_c^\prime=E_c\cdot2^{EV_{comp}}
\]

它仍在线性曝光域，不是对 gamma 编码照片乘一个亮度数。

### 6.2 从微米到像素

胶片格式和图像长边共同定义：

\[
pixel\_size_{\mu m}=\frac{film\_format_{mm}\times1000}{source\_long\_edge}
\]

颗粒尺寸、DIR 扩散、镜头模糊和 halation 半径都借此从真实胶片尺度换算到当前图像分辨率。这样同一胶片在不同输出分辨率下不会简单获得同样“几个像素”的颗粒。

### 6.3 可选高光与光学节点

主链路在显影前还可以执行：

- 高光 boost；
- 对无防光晕层胶片的高光 headroom 恢复；
- 镜头模糊；
- 片边、灰雾、日期等 overscan／imprint 曝光；
- halation。

片边文字和日期不是显影完成后贴在 RGB 图片上的图层，而是在胶片显影前作为曝光加入，因此会随胶片曲线、光谱和印相一起响应。

### 6.4 halation 不只是红色发光滤镜

引擎把 halation 分成乳剂散射和片基背面反射：

- 乳剂散射使用高斯核心与指数尾；
- 普通胶片使用多次高斯 bounce 模拟片基反射；
- `antihalation=no` 的 profile 使用基于片基厚度的四高斯拟合 PSF；
- `halation_amount` 同时改变强度和作用面积，半径按平方根缩放。

它发生在对数曝光和 D-logE 显影之前，因此高光能量会真实影响邻近区域的显影，而不是最后给亮部加一层屏幕混合红光。

源码：`engine/src/pipeline/pipeline.cpp:1020-1243` 及相关 halation 节点。

---

## 7. 胶片显影：logE、D-logE、DIR 与颗粒

### 7.1 对数曝光与曲线

所有胶片 raw exposure 统一进入：

\[
\log E_c=\log_{10}\left(\max(E_c,0)+10^{-10}\right)
\]

胶片曲线的实际横轴为：

\[
x_c=\frac{\log E_c}{density\_curve\_gamma_c}
\]

对 `normalized_curves` 插值，得到三个染料密度通道。`density_curve_gamma` 改变的是曝光轴缩放，不能简单理解为最终屏幕 gamma。

源码：`engine/src/core/curves.cpp:98-112`、`engine/src/pipeline/pipeline.cpp:1245-1275`。

### 7.2 DIR couplers：显影不是三张独立曲线

DIR（Development Inhibitor Release）耦合剂模拟同层和层间的显影抑制。矩阵由以下参数组成：

- 同层 RGB gamma 与 `inhibition_samelayer`；
- R→G/B、G→R/B、B→R/G 的层间 gamma；
- `inhibition_interlayer`；
- 总 `amount`。

对目标层 m，校正量可概括为：

\[
corr_m=\sum_k silver_k\,M_{km}
\]

\[
\log E_{0,m}=\log E_m-corr_m
\]

空间扩散使用高斯核心加指数尾。最后不是从已经显影的染料密度里随便减一点，而是用预先反解的 `curves0` 对校正后的 logE **重新显影**。

负片的 silver density 使用曲线密度；正片使用 `dmax-density`。这就是为什么 DIR 节点同时需要当前曲线输出和保留的 `log_e_film`。

源码：`engine/src/core/curves.cpp:114-165`、`engine/src/pipeline/pipeline.cpp:1278-1307`。

### 7.3 颗粒：密度相关的泊松过程

颗粒不是与亮度无关的高斯白噪声。核心shader中的关系为：

\[
p=clamp\left(\frac{d}{d_{max}},10^{-6},1-10^{-6}\right)
\]

\[
sat=1-p\,u\,(1-10^{-6})
\]

\[
rate=\frac{n}{sat}\,p
\]

\[
grain=Poisson(rate)\cdot\frac{d_{max}}{n}\cdot sat
\]

这套形式同时控制：

- 密度越高，颗粒事件率如何变化；
- 染料饱和如何限制波动；
- 均值、方差与偏斜如何随密度改变。

引擎支持三通道×三亚层、染料云模糊、对数正态微结构和整体 blur，最后减去 `density_min`。`grain_amount` 是在**密度域**混合原始与颗粒化结果，不是把噪声叠到最终 sRGB 上。

sampler 有 stochastic 和 exact 等路线；需要可复现对比时使用确定性配置。Philox 以像素、stream 和 seed 为键。评价颗粒模型不能只看 RMS：泊松变薄分布的三阶矩决定阴影与高光的颗粒性格。

源码：`engine/src/shaders/spk_common.h:184-190` 及 grain 相关节点。

---

## 8. 暗房印相：负片光谱如何变成相纸曝光

### 8.1 放大机光源和二向色滤色片

默认放大机光源为 `TH-KG3`。C／M／Y 二向色滤色片改变的是**实际照明光谱**，不是最后对 RGB 做三个 gain。

滤色片 pack 为：

```text
C = c_filter_neutral
M = m_filter_neutral + m_filter_shift × filter_shift_scale
Y = y_filter_neutral + y_filter_shift × filter_shift_scale
```

neutral pack 来自 `neutral_print_filters.json`。应用的 shift scale 为 40，引擎参数默认值为 1；分析参数时必须看应用最终下发的值，不能只看结构体默认值。

### 8.2 通用光谱积分

印相第 m 个相纸通道接收的曝光可写成：

\[
A_m=\sum_{\lambda}
I(\lambda)\,S_m(\lambda)\,
10^{-\left[D_{base}(\lambda)+\sum_k c_kD_k(\lambda)\right]}
\]

其中：

- `I(λ)`：经过滤色片后的放大机光谱；
- `S_m(λ)`：相纸第 m 通道灵敏度；
- `D_base(λ)`：负片片基密度；
- `c_k`：第 k 种染料的显影密度；
- `D_k(λ)`：该染料的光谱密度。

同一个思想也用于扫描，只是此时 `I` 换成观察光源，`S` 换成 CIE 1931 XYZ 配色函数，被测材料换成相纸或直接扫描的胶片。

主引擎明确拒绝 `use_enlarger_lut` 和 `use_scanner_lut` 近似：正常渲染始终计算这个光谱积分。源码：`engine/src/pipeline/pipeline.cpp:128-151`。

### 8.3 中灰锚定与 print exposure

引擎让一个 0.184 中灰探针通过胶片与放大机，计算三通道归一化 gain。三通道几何平均只调整总体亮度，不会把用户滤色片的颜色重新抵消掉。

之后还可以应用：

- `print_exposure`；
- 曝光补偿归一化；
- preflash offset。

这些参数作用在相纸曝光或相纸显影之前，和 Layer 2 的“曝光”不是同一个物理位置。

源码：`engine/src/core/printing.cpp:75-253`。

### 8.4 contrast mask：在相纸曝光域控制反差

可选 contrast mask 从负片产生的相纸曝光出发，计算类似：

\[
x=\operatorname{mean}_c\log_2\frac{A_c}{A_{ref,c}}
\]

然后降到规范网格，用高斯分离低频 base，生成有界 stop 增益 `δ(x,y)`。带 print exposure `P` 和 preflash `F` 时，其位置可概括为：

\[
A_{masked}=P\left[2^{\delta(x,y)}A+F\right]
\]

它替代普通 enlarger epilogue，再进入相纸曲线。它不是对已经完成的 RGB 照片做普通 unsharp mask，也不是 Layer 2 的局部蒙版。

源码：`engine/src/pipeline/contrast_mask.cpp`、`engine/src/shaders/contrast_mask.metal`、`API-SPEC-callable-render-service.md:600-604`。

### 8.5 相纸显影曲线

相纸 profile 使用 CDF 拟合模型描述一个或多个快慢乳剂层。可 morph 的量包括：

- 全局 gamma factor；
- 快层、慢层 gamma；
- R／G／B 通道 gamma；
- developer exhaustion。

实现按乳剂速度排序，调整 `centers` 和 `sigmas`；developer exhaustion 还会求一个共同水平 offset，使中灰 `D(0)` 不被无意移动。

这一步是相纸自己的材料响应，不能与前面的负片曲线合并成“总对比度曲线”。源码：`engine/src/core/curves.cpp:167-257`。

---

## 9. 扫描、观察与输出色域：材料密度如何变成屏幕颜色

### 9.1 相纸或胶片被“扫描”为 XYZ

正常路线中，相纸染料密度在观察光源下与 CIE 1931 2° CMF 积分，输出 XYZ。若 `io.scan_film=true`，则跳过相纸印相，直接扫描胶片材料。

从这一步开始，数据才从材料密度变成标准色度学三刺激值。

### 9.2 黑白点校正

黑白点校正根据 **Y** 求比例，然后等比例缩放 XYZ：

\[
(X,Y,Z)\leftarrow s\,(X,Y,Z)
\]

因此它是保持色度的亮度伸缩，而不是分别拉 R、G、B 导致色偏。直接扫描正片时，原生引擎不实现这一校正组合，会明确拒绝，而不是静默生成不同结果。

源码：`engine/src/pipeline/pipeline.cpp:1683-1701`。

### 9.3 print glare

可选 print glare 在 XYZ 域执行：

\[
XYZ_{out}=XYZ+\frac{field}{100}\,IlluminantXYZ
\]

veiling field 使用对数正态随机场，并带观察光源颜色。直接扫胶片和 DI 路线跳过该节点。

源码：`engine/src/pipeline/pipeline.cpp:1703-1743`、`engine/src/shaders/util.metal:47-58`。

### 9.4 XYZ → 工作 RGB

XYZ 经矩阵转换到输出 RGB，使用 **CAT02** 适配到输出空间白点。默认工作空间为 ProPhoto RGB。

这里有两个容易忽略的点：

1. 输入侧 Hanatos 使用 CAT16，输出侧工作空间转换使用 CAT02，它们不是写错，而是跟随各自参考链路；
2. 同空间 ProPhoto 转换仍保留参考实现中的近单位 CAT02 往返矩阵，不能随意换成纯单位矩阵或只套传递函数，否则会产生小但真实的颜色差异。

### 9.5 CAM16-UCS：不是简单 clip 超色域颜色

引擎先把 RGB 转入 CAM16-UCS，得到 `J′、a′、b′`，再求：

\[
M^\prime=\sqrt{a^{\prime2}+b^{\prime2}},\qquad h=atan2(b^\prime,a^\prime)
\]

目标色域边界由预计算的 `C_max(J′,h)` 表给出。表为 **64 × 720**：J′ 从 1 到 110，hue 覆盖全圆；每个格点通过二分搜索求色度边界，上界 150。

定义：

\[
d=\frac{M^\prime}{C_{max}}
\]

超过 knee threshold 后使用广义 Reinhard 压缩：

\[
x=\frac{d-T}{L-T},\qquad
y=\frac{x}{(1+x^p)^{1/p}}
\]

\[
d^\prime=T+(L-T)y
\]

最后按原 hue 重建颜色。默认 chroma knee 为 `(T,L,p)=(0,1,6)`，threshold 为 0 意味着有色像素都会受到不同程度的平滑 roll-off，而非只有已经超色域的像素才变化。

默认 lightness knee 为 `(0.7,1.0,2.2)`，以白点 J′ 归一化。它会影响高光明度与动态范围，所以这一步既是色域映射，也是输出 look 的一部分。

源码：`engine/src/core/cam16.cpp:216-234`、`engine/src/shaders/gamut.metal:35-123`、`engine/src/core/params.hpp:384-403`。

### 9.6 扫描空间处理、EDR 与 CCTF 的真实顺序

以 `pipeline.cpp` 的实际节点表为准：

1. 印相，或直接 `scan_film`；
2. 光谱扫描到 XYZ；
3. 黑白点校正；
4. 可选 print glare；
5. XYZ → RGB；
6. CAM16-UCS 色域与明度压缩；
7. scanner blur；
8. unsharp；
9. 可选片孔／片边扫描光；
10. 可选 EDR；
11. 输出 CCTF。

EDR 放在扫描空间校正之后、CCTF 之前，避免 blur／unsharp 改变校准曲线的连接与尾部分离。没有相纸 profile 或没有校准表时不能伪造 EDR。

源码：`engine/src/pipeline/pipeline.cpp:1993-2086`。

### 9.7 ProPhoto 输出编码

默认输出为 ProPhoto RGB、CCTF encoded。ProPhoto／ROMM 使用 γ1.8 主体和 `1/512` 线性 toe，不是 sRGB 曲线。

因此引擎输出 texture 中的 `0.5` 不能直接按 sRGB 的 0.5 理解；Layer 2 之所以明确在“编码后的 ProPhoto”工作，就是因为输入数值已经经过这一步。

---

## 10. Layer 2：扫描后的数字调色，不属于胶片材料模型

Layer 2 在 Swift／Metal 应用端运行，不进入 C++ 胶片引擎。它处理的是 CCTF 编码后的 ProPhoto 值，顺序为：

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

对比度和区域分割围绕 ProPhoto 编码中灰 pivot（约 0.3857），而不是固定 0.5。局部 mask 复用同一套 `layer2Tone`，所以全局和局部“+1 档”具有一致定义；mask 的覆盖范围在全局调整前的图像上计算，移动全局曝光不会重新定义“高光选区”。

曲线顺序是 luma → RGB master → 单通道；局部 mask 在全局曲线之后，暗角最后。

**边界很重要：** 白平衡滑块、局部蒙版、暗角不是乳剂、放大机或相纸的实测属性。把它们写进胶片 profile 会破坏“材料能力”和“最终 look”的分离。

源码：`modern_UI/Spektrafilm/Spektrafilm/Model/Adjustments.swift`、`modern_UI/Spektrafilm/Spektrafilm/Canvas/Shaders.metal:261-404`。

---

## 11. 画布、导出和软打样：三个相似但不相同的终点

### 11.1 主画布

当前真实实现是：

```text
引擎输出 ProPhoto 编码纹理
→ Layer 2
→ 带 ProPhoto／ROMM tag 的 CAMetalLayer
→ ColorSync 转到当前显示器
```

画布**不执行**自定义 `outputTransform`。原图预览也转到同一工作空间，保证 before／after 比较的是渲染结果，不是两个色彩空间。

`Canvas/Shaders.metal` 文件头仍有“canvas runs it with Display P3”的旧注释，与当前 `Renderer.swift` 和 `MetalCanvasView.swift` 冲突；应以实际调用为准。

源码：`modern_UI/Spektrafilm/Spektrafilm/Canvas/Renderer.swift:1-28, 618-681`。

### 11.2 普通文件导出

`Exporter.filePixels` 的实际顺序为：

```text
全尺寸引擎渲染
→ Layer 2
→ 几何裁切、拉直、旋转、翻转
→ 输出尺寸重采样
→ 一次目标空间 output transform
→ ImageIO 写文件并标记目标色彩空间
```

目标变换的 shader 顺序为：

1. 源空间 CCTF decode；
2. 经 CAT02 色适应的线性 RGB→RGB 矩阵；
3. 目标空间 CAM16-UCS 色域压缩；
4. 目标空间 CCTF encode。

导出时关闭第二次 lightness compression，因为引擎输出阶段已经做过；保留目标色域 chroma knee。文件写入器只负责位深、容器、EXIF 和色彩空间 tag，不再让 Core Graphics 做第二次隐式颜色转换。

源码：`modern_UI/Spektrafilm/Spektrafilm/Export/Exporter.swift:344-450, 517-579`、`Canvas/Shaders.metal:806-848`、`Canvas/ColourManagement.swift:156-194`。

### 11.3 SoftProof

软打样不是另写一条“看起来相同”的预览管线，而是直接复用 `Exporter.filePixels`。因此：

- 全尺寸像素与文件路线相同；
- 目标色彩空间和变换相同；
- 页面显示只对同一结果做一次降采样；
- 色域统计来自全尺寸输出，不来自缩略图。

源码：`modern_UI/Spektrafilm/Spektrafilm/Export/SoftProof.swift:20-45, 176-218`。

---

## 12. LUT、直接扫描与数字中间片：不要混为一条路线

### 12.1 print LUT 快速预览

`spk_preview_stock_lut` 使用已显影负片和预先烘焙的三线性 print LUT，快速预览某种相纸。它近似的是“负片→印相扫描”部分，不是整个主引擎都用 LUT。

LUT 与负片染料光谱和相纸耦合；换用未配对胶片时误差没有同等保证，接口会返回配对信息或 warning。

### 12.2 `spk_export_di`：归一化负片密度接口

这个历史名称容易误导。它输出的是按 print LUT 各通道密度轴归一化到 `[0,1]` 的负片：

\[
D_{norm}=clip\left(\frac{D-lo}{hi-lo},0,1\right)
\]

它可配合 `.cube` 的 domain 使用，是材料密度数据，不是普通颜色图像。应用曾经使用它的“DI package”已退役，该接口仍用于引擎探针、校验和 LUT 相关工作。

源码：`engine/include/spektrafilm/spk_engine.h:294-309`、`engine/src/pipeline/engine.cpp:1560-1618`。

### 12.3 当前产品的 Digital Intermediate

真正的产品 DI 使用 `spk_render_digital_intermediate`，路线为：

1. 复用当前 session 的全尺寸负片，不改变画布当前相纸；
2. 以相纸灵敏度定义 printing density，逐波长去除片基；
3. 用中性灰阶通过当前胶片，建立胶片自己的中性响应；
4. 反转该曲线，使中灰和中性灰阶保持一致，并保留胶片反差；
5. 在 Pointer 色域内的重建光谱上拟合中性约束的 3×3，将 film RGB 转到工作 RGB；
6. 可选在 Oklab 蓝—紫扇区做有窗的 hue rotation 和 chroma scale；
7. 用 Kodak Cineon log 编码。

Cineon 编码为：

\[
code=\frac{685+300\log_{10}\left[L(1-b)+b\right]}{1023}
\]

\[
b=10^{(95-685)/300}
\]

片基对应 code 95。输出为 ProPhoto 原色、16-bit、无 ICC tag 的 TIFF；EXIF `ColorSpace` 标为 Uncalibrated。第二页才是可观看的 DI view，旁边提供到 ProPhoto RGB 和 Rec.709 的两个 view LUT。

**Post-Dev／Layer 2 不烘焙进 DI。** DI 是后续调色的起点，不是最终成片；正片没有橙色片基和负片反转过程，因此该接口拒绝 slide film。

源码：`engine/src/core/digital_intermediate.cpp`、`engine/src/shaders/nodes.metal:403-460`、`engine/src/pipeline/engine.cpp:1620-1690`、`Exporter.swift:482-515`。

### 12.4 直接扫描胶片

`io.scan_film=true` 时跳过放大机和相纸显影，直接把胶片染料放到观察光源与 CMF 下扫描。它回答的是“这张胶片本身在扫描仪里是什么样”，不是“这张负片印到相纸上是什么样”。

---

## 13. 参数归属与重算成本

引擎把参数分为 shoot 和 print 两类，核心收益是：改相纸或印相参数时不必重做整张负片。

| 参数类别 | 例子 | 主要影响 | 典型重算 |
|---|---|---|---|
| 输入／shoot | 输入空间、几何、自动曝光 | 场景光与构图 | 负片及之后 |
| 场景 placement | Scene Latitude、曝光补偿 | 落在胶片曲线的位置 | 负片及之后 |
| 胶片材料 | film stock、曲线 gamma、DIR | 三层染料密度 | 负片及之后 |
| 胶片空间效果 | 颗粒、镜头、halation、片边 | 负片密度与空间结构 | 负片及之后 |
| 印相／print | print stock、放大机光源、M／Y shift | 相纸曝光与颜色 | 重用负片，重印 |
| 相纸显影 | CDF morph、developer exhaustion | 相纸响应 | 重用负片，重印 |
| 扫描／输出 | 黑白点、glare、scanner blur、EDR | XYZ／工作 RGB 与输出 | 印相后段或重印 |
| Layer 2 | 白平衡、曲线、饱和度、mask | 扫描后最终 look | 应用端纹理 pass，不重显影 |
| 导出 | 目标空间、尺寸、格式 | 文件像素与容器 | 应用端输出链 |

主要缓存包括：

- 各 tier 的已显影负片；
- 已生成的 print；
- 按胶片与灵敏度缓存的 `tc_lut`；
- 按输出空间缓存的 CAM16 `C_max`；
- 应用端按源／目标空间与压缩参数缓存的 output-transform setup。

---

## 14. 这套实现值得学习的设计

### 14.1 材料模型与渲染决策分离

胶片和相纸 profile 保持实测含义；场景 placement、输出 headroom 和 Layer 2 各归其位。这样调显示问题不会意外“重新测量”Portra。

### 14.2 光谱准确性与图像性能同时成立

它没有把“光谱模型”实现成昂贵的每像素 81 通道图像，而是：

- 能在 setup 缩并的提前缩并；
- 必须逐像素积分的使用三通道寄存器循环；
- 查表、缓存和分层重算降低交互成本。

### 14.3 关键效果发生在正确物理域

- 曝光在线性光域；
- D-logE 在对数曝光域；
- DIR 在显影过程中；
- 颗粒在染料密度域；
- 放大机校色在照明光谱域；
- glare 在 XYZ 观察域；
- Layer 2 在编码后的扫描工作空间。

很多“胶片模拟看起来像滤镜”的根源，就是所有效果都堆在最终 RGB 域。这个项目避免了这一点。

### 14.4 输出颜色只有一份权威数学

输出矩阵、CCTF、CAM16 参数和 C_max 都由引擎生成，Swift 不再引入第二套色彩库。导出与软打样复用同一像素函数，也减少了两条实现逐渐不一致的风险。

---

## 15. 边界、风险与复现注意事项

### 15.1 输入必须是真正的场景线性

外部 RAW 开发者如果带有 tone curve，界面中的“+1 EV”导出后不一定等价于线性光乘 2。不同相机 profile 和 RAW 解码器也会给出不同的场景估计，胶片模型无法凭空恢复唯一原始辐射。

### 15.2 RGB→光谱天然欠定

紫色、紫罗兰和窄带颜色是结构性难点。DI 蓝色补偿只修正特定链路，不代表任意输入光谱都能从 RGB 唯一恢复。

### 15.3 默认随机会影响 A/B

print glare 含未固定随机场；颗粒根据 sampler 和 seed 配置也可能产生不同实现。做逐像素对比时，应关闭随机效果或使用明确的确定性配置，并先验证同配置重复渲染是否一致。

### 15.4 float32 是有意选择

对数曝光中的 `1e-10`、光谱积分和曲线 toe 都不适合贸然改成 float16。项目的 setup 多使用 double，图像工作精度为 float32，Metal shader 禁止 fast-math，以保住 NaN 语义和数值稳定性。

### 15.5 色域压缩本身也是 look

CAM16-UCS 的 chroma 与 lightness knee 会改变颜色和高光，不是“无损色彩管理”。分析两个输出空间或画布与文件差异时，必须说明是否经过目标空间 output transform。

### 15.6 主链路、LUT 和 DI 不能互相替代验证

- 主链路验证真实光谱印相；
- print LUT 验证缓存负片上的快速近似；
- 归一化密度接口验证材料数据；
- Cineon DI 验证独立中间片编码。

它们输出不同语义的数据，不能只用“看起来差不多”判断正确性。

---

## 16. 源码阅读路线图

若要按执行顺序继续深入，建议依次阅读：

1. **参数与数据模型**  
   `engine/src/core/params.hpp`  
   `engine/src/core/profile.cpp`

2. **输入与预处理**  
   `modern_UI/Spektrafilm/Spektrafilm/Import/ImageDecoder.swift`  
   `engine/src/pipeline/pipeline.cpp:563-867`

3. **RGB→胶片曝光**  
   `engine/src/core/hanatos.cpp`  
   `engine/src/shaders/nodes.metal:108-163`

4. **胶片显影**  
   `engine/src/core/curves.cpp:98-165`  
   `engine/src/pipeline/pipeline.cpp:1020-1307`  
   `engine/src/shaders/spk_common.h:184-190`

5. **印相**  
   `engine/src/core/printing.cpp`  
   `engine/src/pipeline/contrast_mask.cpp`  
   `engine/src/core/curves.cpp:167-257`

6. **扫描与输出**  
   `engine/src/pipeline/pipeline.cpp:1683-1765, 1993-2086`  
   `engine/src/core/cam16.cpp`  
   `engine/src/shaders/gamut.metal`

7. **应用 Layer 2 与显示**  
   `modern_UI/Spektrafilm/Spektrafilm/Canvas/Shaders.metal:261-404`  
   `modern_UI/Spektrafilm/Spektrafilm/Canvas/Renderer.swift`

8. **导出、软打样与 DI**  
   `modern_UI/Spektrafilm/Spektrafilm/Export/Exporter.swift`  
   `modern_UI/Spektrafilm/Spektrafilm/Export/SoftProof.swift`  
   `engine/src/core/digital_intermediate.cpp`  
   `engine/src/pipeline/engine.cpp:1560-1690`

9. **架构背景与项目约束**  
   `ARCHITECTURE.md`  
   `API-SPEC-callable-render-service.md`  
   `AGENTS.md`

---

## 17. 验证说明

本文依据当前工作区的实际源码静态整理，主节点顺序以 `Pipeline::kFilmStages`、`Pipeline::kPrintStages` 和对应实现为准，而不是仅依赖架构概览。

本次环境为 Windows，未运行 macOS／Metal 构建、应用测试或上游 Python parity harness，因此：

- 文中描述的是代码所实现的模型与链路；
- 项目文档中已有的 parity 数值没有被当作本次实测结果；
- 未声称当前检出在本机通过渲染或色彩一致性测试。

若要把这份分析进一步变成开发规范，下一步最有价值的是给每个阶段补一张“输入空间—运算—输出空间—参数—测试”的验收矩阵，并用固定 RAW、固定 profile、关闭随机效果的配置做跨阶段基准。
