# FilmWeave OFX / Windows 引擎项目交接文档

**FilmWeave 0.27**　[项目主页](https://github.com/LlEeOo-Z/FilmWeave)。在 Resolve 中搜索 FilmWeave。改名后插件 SHA-256 以 `EBBD6C79` 开头。保留 `com.spektralab.ofx.film`、`SpektraLab.ofx.bundle` 和原环境变量。下文的历史散列对应改名前的构建。

> 2026-12-31 工作区为 0.28 本地测试版，新增[高光延展](OFX-CONTROLS.zh-CN.md#高光延展)。需整包更新，含 `spk_print_highlights.spv`。系统仍安装 0.27，已核对 Resolve 加载路径。0.28 仅完成独立验收。
>
> 2026-12-28 记录为 [0.27 本机候选](OFX-027-PERFORMANCE.zh-CN.md)，见 §35。独立回归时系统安装的是 12 月 25 日的 [0.25 手动曝光与 DWG 候选版](OFX-025-GRADING.zh-CN.md)，见 §33。12 月 26 日的 0.25 优化基线见 §34。
> [0.24 本机回归、散列及复跑方法](OFX-024-PERFORMANCE.zh-CN.md) · [下一步](../ofx/PLAN.md#下一步验收)
> 交接范围：`engine/` Windows Vulkan 引擎、`ofx/` DaVinci Resolve OFX 插件、相关测试、部署与性能路线  
> 0.24、0.25 的 Resolve 实测均采用隔离 ID。标准 ID 安装后的旧工程复测待完成。印相与扫描复测见 §26、§31，显存与 4K 独立对照见 §27–30。
> 插件 ID：`com.spektralab.ofx.film`  
> 目标宿主：DaVinci Resolve（Windows，x64，float RGBA）  
> 许可：引擎及插件按 GPL-3.0；引擎材料数据另含 CC BY-SA，分发时必须保留对应署名和许可文本

---

## 1. 一句话状态

项目已实现 Windows 版 OpenFX 1.4 胶片插件。Resolve 的 float RGBA 帧进入进程内 Vulkan 引擎，经过胶片与相纸链路，再输出 float RGBA。0.22 在开发机完成独立扫描目标的色卡、肖像、实际工程三帧和兼容性复测。目标 Windows 电脑的色卡、实片与实际色彩管理仍待采集。独立 resample 检查此前被卡巴斯基拦截。

0.12 批量提交的实片开关对照见 §21，0.13 浮点出口与中文界面的宿主验证见 §22。5.1K、60 fps、40 秒少于 5 分钟的目标仍待验收。

---

## 2. 项目目标与业务背景

### 2.1 要解决的问题

把 SpektraLab 的测量型光谱胶片 / 相纸模型带进 DaVinci Resolve，让用户在时间线上：

- 选择胶片 stock 和相纸 stock；
- 使用自动曝光或手动 Camera EV；
- 调整 print exposure；
- 开启或关闭 halation；
- 在默认 Rec.2020 Linear 工作空间下渲染。

交互预览使用降低分辨率的 `live` tier；最终渲染使用原分辨率 `full` tier。当前产品决策是**不做胶片颗粒**，grain 和 glare 均固定关闭。

### 2.2 最终性能目标

按 5.1K、60 fps、40 秒估算：

- 共 2400 帧；
- 冷导出少于 300 秒；
- 即全链路平均每帧少于 125 ms；
- 插件预算应为 `125 ms - T_other`，其中 `T_other` 是 Resolve 图像获取、输出转换、编码和磁盘成本；
- 不能通过降低 full 分辨率、关闭 halation、改变测光模型或材料模型制造达标数字。

### 2.3 当前结论

固定 CPU 数据面优化已经完成一轮，5.1K 合成帧适配层中位：

| 阶段 | 当前中位数 |
|---|---:|
| 输入翻转 + 内容散列 | 8.40 ms |
| 桥接：open/replace + 引擎 + 读回 | 239.29 ms |
| 输出 RGBA16→RGBA32F + alpha | 11.99 ms |
| 三项合计 | 251.20 ms |

这些数字来自 `ofx/build/Release/spektralab_ofx_performance.exe` 的合成帧探针，**不是** Resolve 导出时间。按它机械外推 2400 帧约为 603 秒，已经说明当前单路配置距离 300 秒目标很远；但下一步仍必须取得 Resolve 的真实 `T_other` 和回调重叠数据后再决定路线。

---

## 3. 当前已实现范围

### 3.1 用户控件

0.25 的主要控件见[控件说明](OFX-CONTROLS.zh-CN.md)。

- 工作空间默认 Rec.2020 Linear，可选旧版 Rec.709 / sRGB Linear 或 DWG/Intermediate。
- 扫描目标默认跟随工作空间，可选匹配桌面版 sRGB。调色优先与输出精度见[参数契约](../API-SPEC-callable-render-service.md#232-persisted-ofx-choices)。
- 16 款胶片、8 款相纸，可按胶片匹配印相材料。胶片选项下显示实际材料。
- 胶片曝光为手动控制，默认 0 EV。另有印相曝光、滤色、光晕强度与范围。

默认是 `kodak_portra_400` → `kodak_portra_endura`。

### 3.2 渲染分路

- `interactiveRenderStatus || renderQualityDraft`：使用引擎 `live` tier，长边 960 px，再双线性放大回 OFX 画布；
- 最终渲染：使用 `full` tier，不缩放，不降低分辨率；
- `live/full` 的负片缓存、completed cache 互相隔离；
- 主存路径可复用完全相同请求的成片结果。CUDA 路径的底片复用与成片复用分开判断。

### 3.3 已完成的关键工程

- OFX 1.4 Support Library + 插件外壳；
- 进程内静态链接 `spektralab_engine`、`spektralab_core`、`spk_volk`；
- 通过稳定 C ABI 调用引擎；
- shoot/print 分层失效；
- 每 tier 一个 completed cache；
- 同尺寸视频帧使用 `spk_replace_frame`，不再重建 stock pair 和 pipeline；
- 同尺寸连续帧缓存测光权重；
- 测光工作缓冲复用；
- intents、center_weighted、average、median 固定四项并行；
- 输入行翻转 + 内容散列固定最多八路并行；
- 输出行转换固定最多八路并行；
- 可选 bottom-up GPU 翻转实验接口。

### 3.4 尚未实现或明确不做

当前不做：

- 胶片颗粒；
- glare；
- OFX tiles；
- multi-resolution；
- 异步渲染；
- CUDA / OpenCL / Metal 与 Resolve 图像缓冲直接互操作；
- contrast mask；
- Scene Latitude 应用；
- Cineon DI；
- 片边、日期、overscan 控件；
- EDR / 输出 headroom 控件；
- 更完整镜头、扫描和几何控制。

这些不是当前验收阻碍，但接手时不能误以为已实现。

---

## 4. 仓库与关键文档地图

| 路径 | 作用 | 接手时怎么用 |
|---|---|---|
| `ofx/PLAN.md` | 当前最真实的项目状态、里程碑、实测和后续路线 | **先读**，任何状态更新都写在这里 |
| `docs/PROJECT-HANDOFF.zh-CN.md` | 本交接文档 | 快速接手入口 |
| `docs/DAVINCI-PLUGIN-PLAN.zh-CN.md` | 早期的 LUT→DCTL→OFX 战略分析 | 了解为什么最后选择 OFX 及风险来源 |
| `API-SPEC-callable-render-service.md` | C ABI / wire / 参数合同 | 改任何 ABI 或参数前必读；§17 是同尺寸换帧与 bottom-up API |
| `engine/include/spektrafilm/spk_engine.h` | 引擎公开 C API | OFX 和探针调用的真实接口 |
| `engine/WINDOWS.md` | Windows 引擎构建、资源和验收说明 | 重建引擎、理解 C ABI 资源边界 |
| `engine/WINDOWS_FEATURE_COVERAGE.md` | Windows 已移植 / 未移植能力 | 判断某功能是否可用 |
| `engine/PORT_COVERAGE.md` | Windows 移植覆盖情况 | 与 OFX 设计决策交叉核对 |
| `engine/resources/` | 引擎基线 baked resources | 必须随构建/部署保留 |
| `engine/resources_product/` | 产品自有 B&W 等材料 | 当前 OFX 未直接暴露 |
| `ofx/src/SpektraLabPlugin.cpp` | OFX 宿主适配层 | Resolve 回调、参数、输入/输出行布局、串行锁 |
| `ofx/src/engine_bridge.hpp/.cpp` | 插件与引擎之间的桥 | session/cache/tier/hash/并行转换的核心 |
| `ofx/src/render_probe.cpp` | 45 组独立回归 | 不启动 Resolve 的像素/缓存验收 |
| `ofx/src/performance_probe.cpp` | 单路性能与适配层 A/B | 当前性能数字来源 |
| `ofx/src/parallel_performance_probe.cpp` | 独立双路/多路扩展探针 | 决定是否值得做 EnginePool |
| `ofx/src/ofx_timing.hpp` | Resolve 回调计时 | 部署诊断版后生成 CSV |
| `ofx/deploy.ps1` | 管理员部署脚本 | 部署到 Resolve OFX 目录 |
| `ofx/tools/load_probe.py` | Windows 插件加载检查 | 校验插件 ID、API 和版本 |

---

## 5. 架构与数据流

### 5.1 顶层流程

```text
DaVinci Resolve render callback
  │
  ├─ fetch float RGBA source/output image
  │
  ├─ 在宿主回调线程解析输入/输出行指针
  │
  ├─ 输入 bottom-up → top-down
  │   └─ 同时计算进程内内容 hash（最多 8 个 CPU 任务）
  │
  ├─ engine_bridge::Renderer::render_view
  │   ├─ time + 尺寸 + 设置 + 输入 hash 决定是否复用 session/negative/result
  │   ├─ 新尺寸或设置变化：spk_open
  │   ├─ 同尺寸新帧：spk_replace_frame
  │   ├─ print-only 变化：spk_reprint
  │   ├─ full/live tier：spk_render
  │   └─ 返回 RGBA16 RenderView，full 直接借用 engine-owned result
  │
  ├─ RGBA16 → RGBA32F，逐像素保留原输入 alpha（最多 8 个 CPU 任务）
  │
  └─ 写回 Resolve output image
```

### 5.2 关键模块

#### `SpektraLabPlugin.cpp`

职责：

- 声明 OFX 插件和控件；
- 读取宿主 float RGBA 输入；
- 判断 `live/full`；
- 解析 OFX 行指针；
- 调用输入翻转/hash 与输出转换 helper；
- 管理 per-effect 输入、输出行指针和 renderer；
- 写入诊断计时。

重要现状：

- 虽然声明了 `setHostFrameThreading(true)` 和 `eRenderFullySafe`，当前 effect 仍有 `render_mutex_`，桥内也有全局 engine mutex，所以**实际 renderer 是串行**；这有意用于先证明宿主是否真的会重叠回调；
- `supportsTiles=false`、`supportsMultiResolution=false`；
- 输入 alpha 不参与胶片成像，但输出时必须逐像素保留。

#### `engine_bridge.cpp`

职责：

- 创建 / 复用 process-wide engine；
- 把 OFX 设置转成引擎 JSON；
- 判断 session 复用、帧替换、负片缓存、print 重印和 completed cache；
- live tier 输出双线性放大；
- full tier 直接读 `spk_result.rgba16`，避免完整 RGBA16 拷贝；
- 提供 `hash_ofx_rows` 和 `convert_ofx_output_rows`。

重要现状：

- `g_engine_mutex` 当前串行保护引擎；
- 每个 `Renderer` 拥有一个 session 和两个 completed cache；
- completed cache 是“完全相同请求”的短路，不是预渲染队列；
- 内容 hash 只是进程内缓存键，不是跨版本持久格式。

#### Windows/Vulkan `engine/`

- C++20；
- Vulkan compute backend；
- SPIR-V 在构建时由 glslang 编译；
- `spk_result.rgba16` 是调用方拥有的 CPU 结果，必须尊重 `row_stride_px`，并用 `spk_result_free` 释放；
- `spk_memory_report` 只是引擎内部账本，不等于物理显存峰值。

### 5.3 引擎 C ABI 中当前最重要的入口

- `spk_engine_create` / `spk_engine_destroy`；
- `spk_open`；
- `spk_replace_frame`；
- `spk_open_bottom_up`；
- `spk_replace_frame_bottom_up`；
- `spk_set_params`；
- `spk_render`；
- `spk_reprint`；
- `spk_result_free`；
- `spk_memory_report`；
- `spk_progress`。

`spk_replace_frame` 的语义是：保留 stock、参数和 setup cache，只替换同尺寸输入，并使所有 frame-dependent 数据失效。尺寸变化必须重新 `spk_open`。

---

## 6. 正确性与缓存合同

接手时最容易破坏的是失效边界。必须保持以下行为：

1. **time、尺寸、设置、输入内容任一变化不能误用旧帧。**
2. **同尺寸新输入走 replace，不能错误重开 session。**
3. **尺寸变化必须重开 session。**
4. **film / camera / input 变化使 shoot 失效。**
5. **paper / print-only 变化尽量走 print 重印。**
6. **live/full tier 缓存不能互相污染。**
7. **完全相同的请求可以复用 completed result。**
8. **旧 `spk_result` 不能被后续帧覆盖；生命周期由 +1 result 句柄保护。**
9. **自动曝光七种方法的结果必须与 fresh session 完全一致。**
10. **alpha 不参与胶片成像，但输出必须来自原输入。**

任何“优化”违反以上任何一条，都不能合并。

---

## 7. 构建环境

### 7.1 历史机器基线

- Windows；
- Visual Studio 2022 Community；
- CMake / MSBuild；
- OpenFX 1.4 已 vendor 到 `ofx/third_party/openfx`；
- Vulkan-Headers 位于 `build/deps/Vulkan-Headers`；
- glslang 位于 `build/deps/glslang/bin/glslang.exe`；
- GPU 实测机：NVIDIA RTX 5070 Ti；
- 当前 engine CMake cache：
  - Generator：Visual Studio 17 2022；
  - `SPEKTRALAB_BUILD_NATIVE_RAW=OFF`；
  - `SPEKTRALAB_BUILD_DESKTOP=OFF`；
  - `SPEKTRALAB_BUILD_TEST_DLL=OFF`；
  - `SPEKTRALAB_REQUIRE_VULKAN=OFF`（现成构建可用；新机器建议显式指定 Vulkan headers/glslang 并打开 require）。

OFX 不需要 RAW 解码，不需要 LibRaw。

### 7.2 从零配置 engine

从仓库根目录在 PowerShell 中运行。配置会从 Vulkan SDK 找到头文件与
`glslangValidator`。完整的依赖、构建与验证步骤见 [OFX 指南](../ofx/README.md)。

```powershell
cmake -S engine -B build/windows `
  -G "Visual Studio 17 2022" -A x64 `
  -DSPEKTRALAB_BUILD_NATIVE_RAW=OFF `
  -DSPEKTRALAB_BUILD_DESKTOP=OFF `
  -DSPEKTRALAB_REQUIRE_VULKAN=ON
cmake --build build/windows --config Release --target spektralab_engine
```

> 不要把 `build/windows` 配置给另一个源码树；换 checkout 时使用新的 build 目录。

### 7.3 从零配置 OFX

```powershell
cmake -S ofx -B ofx/build `
  -G "Visual Studio 17 2022" -A x64
```

`ofx/` 会检查：

- `build/windows/Release/spektralab_engine.lib`；
- `build/windows/Release/spektralab_core.lib`；
- `build/windows/Release/spk_volk.lib`；
- `build/windows/resources/profiles`。

### 7.4 日常构建

本机实际使用的 CMake 位于：

```text
C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\
CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe
```

如果 `cmake` 已在 `PATH`，可直接使用命令名。

```powershell
cmake --build build/windows --config Release --parallel 8
cmake --build ofx/build --config Release --parallel 8
```

只改 `engine/src/pipeline` 时，最小构建目标：

```powershell
cmake --build build/windows --config Release --parallel 8 --target spk_replace_frame_test
```

只改 OFX 时：

```powershell
cmake --build ofx/build --config Release --parallel 8
```

---

## 8. 测试与性能验收

### 8.1 必跑回归

#### 1）引擎 C ABI / replace 稳定性

```bash
build/windows/Release/spk_replace_frame_test.exe build/windows/resources
```

必须看到：

- 七种曝光 EV 在重复 solve 和 fresh session 间完全一致；
- A/B/A、auto/manual、live/full、print reprint、RGB/RGBA、bottom-up 全部通过；
- 2400 次替换后引擎报告总量不增长。

当前验收值：

```text
1676784 -> 1676784 bytes
```

#### 2）OFX 桥 45 组独立回归

```bash
ofx/build/Release/spektralab_ofx_probe.exe build/windows/resources ofx/build/w2_2_probe.ppm
```

必须看到：

```text
W2.2 probe OK: 45 groups, 16 films, 8 papers
```

#### 3）Windows 插件加载检查

```bash
python ofx/tools/load_probe.py
```

必须看到：

```text
OFX load OK: count=1, api=OfxImageEffectPluginAPI v1,
id=com.spektralab.ofx.film, version=0.23
```

#### 4）5.1K 性能探针

```bash
for run in 1 2 3; do \
  ofx/build/Release/spektralab_ofx_performance.exe build/windows/resources 5120 2700; \
done
```

关注：

- 第二个暖机帧的 `prepare`；
- `prepare+bridge`；
- `output_parallel`；
- `output_serial`；
- `adapter_total`；
- full 输出 hash 是否保持 `2784502321175236850`。

#### 5）引擎并行扩展探针

```bash
ofx/build/Release/spektralab_ofx_parallel_performance.exe \
  build/windows/resources 5120 2700 3 2
```

说明：

- `3`：每 worker 帧数；
- `2`：最大 worker 数，允许 1–4；
- 默认自动曝光；
- `SPEKTRALAB_PROBE_MANUAL_EXPOSURE=1` 可切手动曝光。

当前双路扩展只有约 1.18–1.32×，**没有达到 1.6× 门槛**。不要在拿新数据前恢复 EnginePool。

### 8.2 引擎节点级诊断

```bash
SPEKTRAFILM_NODE_TIMINGS=1 \
  ofx/build/Release/spektralab_ofx_performance.exe build/windows/resources 5120 2700
```

注意：这个模式会在每个节点后 flush，只适合定位阶段，不能作为生产速度结论。

---

## 9. Resolve 部署、接线与诊断

### 9.1 部署插件

先完全关闭 Resolve。使用**管理员 PowerShell**：

```powershell
& "D:\project\SpektraLab-main\ofx\deploy.ps1"
```

脚本默认部署到：

```text
C:\Program Files\Common Files\OFX\Plugins\SpektraLab.ofx.bundle
```

部署后必须：

- 完全重启 Resolve；
- 在 Effects 面板添加 `SpektraLab Film`；
- 确认 Resolve 进程加载的插件为 0.25，记录路径与 SHA-256；
- 确认 bundle 内 `Contents\Resources\engine\profiles` 和 Vulkan 资源存在。

### 9.2 推荐色彩接线

只有节点实际信号为 DWG/Intermediate 时才选择同名模式。RCM 时间线设置不能直接证明 Fusion 节点的编码，见[灰卡实测](OFX-025-GRADING.zh-CN.md)。以下示例使用默认的 Rec.2020 Linear。

```text
素材 / 上游节点
  → Color Space Transform 到 Rec.2020 Linear
  → SpektraLab Film
  → Color Space Transform 到时间线 / 交付空间（如 Rec.709）
```

不要同时让 Resolve 色彩管理和插件再做一次相同的 log/linear 或 gamut 转换。切换 `Working Color Space` 必须确认前后 CST 的约定一致。

历史反馈：

- Rec.709 / 窄空间下出现过严重色块；
- 默认 Rec.2020 Linear 是正确接线后的目标；
- 主观“没有大问题”不能替代 Resolve 输出与引擎直出的数值容差验收。

### 9.3 采集 Resolve 真实计时

在**同一个管理员 PowerShell 窗口**设置日志变量并部署：

```powershell
$env:SPEKTRALAB_OFX_TIMING_LOG = "D:\project\SpektraLab-main\ofx\build\resolve-timing.csv"
& "D:\project\SpektraLab-main\ofx\deploy.ps1"
```

然后从**同一个 PowerShell 窗口**启动 Resolve，让这个进程继承环境变量。播放或导出后检查：

```text
D:\project\SpektraLab-main\ofx\build\resolve-timing.csv
```

CSV 字段包括：

- `sequence`：回调序号；
- `time`：帧时间；
- `thread`：回调线程；
- `quality`：`live/full`；
- `input_copy_ms`；
- `hash_ms`；
- `open_ms`；
- `engine_ms`；
- `result_copy_ms`；
- `bridge_total_ms`；
- `output_ms`；
- `callback_total_ms`；
- `opened_new_session`；
- `result_cache_hit`；
- `active_at_entry`；
- `max_active`。

判断规则：

- `max_active > 1` 才证明 Resolve 确实重叠了插件 render 回调；
- 如果 `max_active == 1`，双 worker / EnginePool 对这条导出路径没有意义；
- 导出总时长 - 插件总耗时 ≈ `T_other`，用于决定剩余性能预算。

截至本文档日期，`resolve-timing.csv` 尚未生成。

---

## 10. 性能路线与决策点

### 10.1 已完成的固定成本减量

从 0.5 到当前版本，已经完成：

- `spk_replace_frame`；
- full result 直接读取；
- 输入容量复用；
- 输入翻转 + hash 合并；
- 测光权重缓存；
- 测光 scratch 复用；
- 四项测光统计并行；
- 输入并行八路；
- 输出并行八路。

5.1K 合成帧当前中位：

```text
输入 8.40 ms + 桥接 239.29 ms + 输出 11.99 ms = 251.20 ms
```

同轮旧串行输出路径合计约 266.24 ms，因此输出优化直接节省约 15.04 ms。

### 10.2 已否决或暂停的路线

#### 1）默认可选 GPU bottom-up 翻转

已实现：

- `spk_open_bottom_up`；
- `spk_replace_frame_bottom_up`；
- `spk_take_rgb_bottom_up`；
- OFX 环境变量 `SPEKTRALAB_OFX_GPU_FLIP=1`。

实验结果：直接上传能省 CPU 输入准备，但 render/open 增加抵消收益，部分轮次还更慢。因此：

- **默认不启用**；
- 非连续 OFX 布局始终回退 CPU；
- 不要为了省 15 ms 默认切换。

#### 2）EnginePool / 双路多帧并行

独立探针显示双路扩展效率未达到 1.6× 门槛，且固定成本下降后复测仍只有约 1.18×。因此：

- 当前不进入 P3/P4；
- 不试第三路；
- 不能因为 Resolve 开了 host frame threading 就直接去全局锁。

必须先有：

- `resolve-timing.csv` 中 `max_active > 1`；
- 当前固定成本版本上的双路扩展复测达到门槛；
- 显存 / RAM / 稳定性预算通过。

#### 3）伪造性能

明确禁止：

- 降低 full 分辨率；
- 关闭 halation；
- 改变材料模型；
- 牺牲自动曝光一致性；
- 把探针时间当 Resolve 时间。

### 10.3 下一步决策树

#### 第一步：拿真实数据

必须拿到：

1. `resolve-timing.csv`；
2. 同一段实片的总导出时长；
3. 导出编码设置；
4. 分辨率、帧率、是否自动曝光；
5. 至少三次冷 / 暖导出中位数。

#### 情况 A：Resolve 不重叠回调

如果 `max_active == 1`：

- EnginePool 对该路径无效；
- 停止双路集成；
- 下一步评估：
  - 插件内部时间线 / 异步管线；
  - Resolve GPU buffer 与 Vulkan 外部内存互操作；
  - 或接受离线渲染，使用 Render in Place 生成中间母版。

#### 情况 B：Resolve 重叠回调，但扩展效率仍低

如果 `max_active > 1`，但双路扩展仍 < 1.6×：

- 先查 GPU 利用率、显存带宽、staging/readback 和 engine 内部串行段；
- 不继续堆 CPU worker；
- 不把 `nvidia-smi` 失败当成“GPU 没饱和”的证据，应换可靠采样方式。

#### 情况 C：扩展效率达标

只有满足：

- 双路输出逐字节一致；
- 无串帧 / 旧帧 / 重复帧；
- 2400 帧无显存增长；
- 显存峰值给 Resolve 和编码器留至少约 25%；
- 端到端含 `T_other` 后仍 < 300 秒；

才进入双路 Resolve 集成。之后是否三路，只能由实测决定。

---

## 11. 已知问题与风险登记

| 风险 / 问题 | 当前状态 | 接手建议 |
|---|---|---|
| 真实导出性能未验收 | 缺 Resolve CSV 和导出耗时 | 第一优先级 |
| 单路 5.1K 适配层约 251 ms/帧 | 距离 125 ms/帧预算很远 | 不要靠继续抠小幅 CPU 成本解决 |
| 双路扩展不足 1.6× | 已暂停 EnginePool | 先复测，再决定是否重启 |
| Resolve 回调可能不重叠 | 尚无 CSV 证据 | 没有 `max_active > 1` 不做多路 |
| Rec.709 窄空间色块 | 已知历史反馈 | 坚持 Rec.2020 Linear 接线并做数值验收 |
| 数值容差验收未完成 | 只有主观和合成帧对照 | 使用同一段实片比较 Resolve 输出与引擎直出 |
| 多分辨率回归未完成 | 1080p / 4K / 5.1K 尚未全测 | 纳入 W3/W4 |
| 干净机器部署未验收 | 只在本机部署过 | 做 clean machine 回归 |
| 显存 / RAM 峰值未实测 | 只有 engine 账本和独立探针 | Resolve 联合测试必须记录 |
| GPL / CC BY-SA 分发义务 | 必须遵守 | 发布时附源码、署名和许可文本 |
| OFX Support Library 是 C++14 | 引擎是 C++20 | 保持 ABI 隔离，不要在 Support Library 里用 C++20 |
| 当前 plugin renderer 串行 | `render_mutex_` + engine mutex | 这是阶段性保护，不是最终并发设计 |

---

## 12. 接手后的建议工作顺序

### 第 0 天：恢复环境并验证基线

1. 阅读 `ofx/PLAN.md` 和本文档；
2. 构建 engine；
3. 构建 OFX；
4. 跑 `spk_replace_frame_test`；
5. 跑 45 组 probe；
6. 跑 `load_probe.py`；
7. 跑 5.1K 性能三轮。

只有全部通过，才继续改代码。

### 第 1 步：完成真实 Resolve 验收

色彩兼容性按 [0.22 跨机采集清单](OFX-022-WINDOWS-ACCEPTANCE.zh-CN.md) 执行。以下步骤用于性能采集。

1. 部署本轮要验收的版本并核对散列；
2. 设置 `SPEKTRALAB_OFX_TIMING_LOG`；
3. 从同一 PowerShell 启动 Resolve；
4. 验证 Rec.2020 Linear 接线；
5. 跑一小段回放；
6. 跑同一段实片导出；
7. 收集 CSV、导出时长、编码设置和机器状态。

### 第 2 步：真实瓶颈分类

把每帧成本拆成：

```text
Resolve fetch/convert
+ plugin input
+ engine open/replace
+ Vulkan render/readback
+ plugin output
+ Resolve encode/disk
= T_total
```

若 `T_other` 很大，优化引擎没有意义；若 engine 占主导，再决定并行或互操作。

### 第 3 步：恢复或放弃并行

- CSV 无重叠：放弃 EnginePool，转 GPU 互操作 / 内部管线；
- CSV 有重叠、扩展达标：按 `PLAN.md` P3/P4 做；
- CSV 有重叠、扩展不达标：查 GPU / staging / engine 争用。

### 第 4 步：最终产品验收

- 1080p / 4K / 5.1K；
- auto/manual exposure；
- 16 film × 8 paper；
- live/full；
- 参数切换和 Undo；
- 连续 2400 帧；
- clean machine 部署；
- Resolve 输出和 engine direct 输出的数值容差。

---

## 13. 常用命令速查

### 构建

```powershell
cmake --build build/windows --config Release --parallel 8
cmake --build ofx/build --config Release --parallel 8
```

### 回归

```bash
build/windows/Release/spk_replace_frame_test.exe build/windows/resources
ofx/build/Release/spektralab_ofx_probe.exe build/windows/resources ofx/build/w2_2_probe.ppm
python ofx/tools/load_probe.py
```

### 性能

```bash
for run in 1 2 3; do
  ofx/build/Release/spektralab_ofx_performance.exe build/windows/resources 5120 2700
done

ofx/build/Release/spektralab_ofx_parallel_performance.exe \
  build/windows/resources 5120 2700 3 2
```

### 部署

```powershell
& "D:\project\SpektraLab-main\ofx\deploy.ps1"
```

### Resolve 日志

```powershell
$env:SPEKTRALAB_OFX_TIMING_LOG = "D:\project\SpektraLab-main\ofx\build\resolve-timing.csv"
& "D:\project\SpektraLab-main\ofx\deploy.ps1"
# 从同一个 PowerShell 窗口启动 Resolve
```

---

## 14. 交接结论

当前项目不是“还差一点打包”的状态，而是：

- **正确性主线已经比较扎实**：ABI、缓存、换帧、回归和加载检查都有可重复验收；
- **单路性能已经做过一轮系统优化**：但仍不足以达到 5 分钟冷导出；
- **下一步的瓶颈不在探针里**：必须取得 Resolve 真实计时和导出耗时；
- **多帧并行不能凭感觉恢复**：现有数据否决过这条路线，必须重新达标；
- 0.24 已实现 CUDA–Vulkan 互操作。先核对实际传输路径（§32），再分析等待时间。

接手者最应该避免的两件事：

1. 把合成探针性能当成 Resolve 交付性能；
2. 在没有 CSV 证据时重启 EnginePool。

接手者最应该立即做的一件事：

> 0.22 色彩验收见 §31。性能任务采集 `resolve-timing.csv` 和真实导出耗时，按[当前验收计划](../ofx/PLAN.md#2026-12-25-本机-025-候选)推进。

---

## 15. 0.9 优化更新（2026-11-13）

当前构建版本已升到 0.9。完整新状态、A/B 数据和命令以 `ofx/PLAN.md` 的 W2.5 为准；
前述 0.8 的性能数字是历史基线，不是本轮实测。

- Vulkan：小参数映射缓冲、command buffer、descriptor pool/set 复用；仍同步等待完成。
- OFX：原生大小预览 result 直接融合放大与 float 输出，保留旧 RGB16 舍入与宿主 alpha，
  删除 5.1K 时约 105.5 MiB 的 RGBA16 预览中间图；full 保持原分辨率和原有成像。
- 真机实测 GPU 为 **RTX 5070 Laptop GPU**，与前文历史机器不同。本机交替三轮合成帧 A/B：
  full 的 bridge+输出中位数 228.55→217.72 ms（约 -4.7%）；预览输出阶段 99.26→12.34 ms。
  这些不含宿主 fetch/编码与输入准备，也不是 Resolve 实片结果。
- `render_view` 现返回 native tier 尺寸；旧客户端 `render_cached` 保留宿主尺寸 vector 行为。
- v2 CSV 新增 run/instance、起止时间、锁等待、fetch、宿主标志、scale 与 engine 尺寸。
  若旧 CSV header 不兼容，新记录写入同路径附加 `.v2.csv` 的 sidecar。
- 统计工具：`python ofx/tools/analyze_timing.py <CSV>`。它按运行/实例合并重叠区间；
  不能把回调时间之和当导出时间，也不能据此直接相减得出 `T_other`。
- 新加载检查入口：`python ofx/tools/load_probe.py`；通过 `--bundle <bundle路径>` 可检查安装版。
- 修复换帧与参数同时变化时漏下发设置的问题；31 组 OFX 回归通过。全部本地 gate、输出布局检查、
  2400 帧稳定性和 0.9 加载均通过；外部 oracle 参考 checkout 缺失，未跑外部 parity。
- 已构建 0.9，但本轮 `deploy.ps1` 因 Windows 管理员权限检查退出，系统安装版仍是 0.8。
  旧 bundle 已备份到 `ofx/build/deployment-backup-before-0.9`；需管理员 PowerShell 部署。
- 当前质量分路规则仍保留。普通播放是否进入 live、真实冷导出性能、外部参考 parity、
  GPU 互操作与 EnginePool 均未因此获得验收。

新增的 `spektralab_ofx_timing_probe` 仅测试 CSV 写入，生成的是**合成回调**，
不得把它的重叠结果记成 Resolve 的证据。下一轮应部署 0.9 并以全新的 CSV 采集实片。

## 16. 0.10 镜头控制更新（2026-11-14）

四项接入：当前帧测光并锁定、印相 Y/M 滤色、Halation 面积/高光增强/散射量、
面板 CST 指南与输入格式检查。新控件和三种接线流程详见 `docs/OFX-CONTROLS.zh-CN.md`，
实现与验收状态以 `ofx/PLAN.md` W2.6 为准。默认值保留旧画面。

锁定 EV 在引擎原有自动曝光阶段注入，不等同于增加手动 Camera EV；两项 native wire 扩展
已记录 API-SPEC §18。保存的是每个插件实例的参数，不自动识别镜头边界。
滤色仅使 PRINT 失效；Halation 与锁定参数使 SHOOT 失效。材料响应未改。

新构建加载版本为0.10。本轮未覆盖系统安装版；Resolve 按钮取图、Undo/Redo、项目保存重开和
实片色彩流程尚未真机验收，不能由独立探针代替。部署时使用文档中的进程级 ExecutionPolicy Bypass 命令。

## 17. 0.10 真实导出基线（2026-11-14）

通过DaVinci MCP完成，未使用Computer Use。项目 `SpektraLab_OFX_W1`，时间线B，
3840×2160、30000/1001 fps、2608帧；QuickTime/H.265 NVIDIA Main、AAC。
插件曝光锁定EV0、Halation关闭，Render Cache=None、Optimized Media关闭；
首次导出前已预览，不称完全冷启动。第一次约322.468秒（8.088 fps），重复316.389秒（8.243 fps）。

两轮正式4K回调各2608个，全部full，completed cache命中0，max_active=1，显式锁等待近零。
首轮输入处理5.074、open/replace含上传14.209、引擎同步调用含读回72.784、输出7.965 ms/帧。
引擎占插件回调71.12%，需要细分GPU执行/同步/读回，不能把它统称纯GPU计算。
回调之外约55秒混合宿主解码/CST/调度/编码/IO，并非独立测得的纯编码或T_other。

两份文件完整解码通过、2608帧，视频payload散列相同，跨镜头抽帧未见明显异常。
末尾111帧黑画面原本即在时间线中。测试保留原节点/控件，恢复项目和导出设置，
使用独立文件名，并保留两条测试任务。测试时GPU为RTX 5070 Laptop GPU。
报告、条件、计时口径及恢复检查见 `ofx/build/real-export-20261114/REPORT.zh-CN.md`。
这是同一0.10版本的首次/重复导出，不是与旧版本的性能比较。

## 18. 0.11 结果存储与诊断更新（2026-11-14）

- Vulkan的输出转换设备scratch进入原有缓冲池，CPU结果仅在调用方释放后复用。
  每引擎最多缓存2块闲置CPU结果存储，总payload上限256 MiB；仍持有的结果保持独立，
  可以在engine/VkDevice销毁后继续读取并通过 `spk_result_free` 释放。Metal存储策略不变。
- 不改材料、着色器数学、测光或full分辨率。新增 `spk_memory_report().pool.cpu_result_*`
  四项计数/字节数；它们属于CPU结果存储，不混入GPU总账本。合同记录在API-SPEC §19。
- `SPEKTRAFILM_VULKAN_PROFILE_LOG=<全新.csv>` 可诊断CPU命令录制/提交/等待、
  GPU命令区间和CPU上传/读回复制，默认关闭。CPU等待与GPU区间重叠，不能相加；
  frame为引擎begin_frame标记，并非视频帧号。工具为 `engine/tools/analyze_vulkan_profile.py`。
  逐提交诊断会干扰耗时，实际导出比较应关闭此日志，仅保留OFX回调日志。
  多引擎共享CSV的单表头回归先红后绿，当前输出可由统计工具正常读取。
- 同一二进制三轮交替A/B，4K合成图、锁定EV0、Halation关闭，预热3帧后测9帧：
  bridge三轮中位数92.26→74.84 ms，约降低18.9%，全部输出散列一致。
  该数据不含宿主fetch/float转换/编码/磁盘，**不能宣称新版实片导出加速18.9%**。
  完整表格与复现设置见 `ofx/PLAN.md` W2.7。
- Release构建、43组OFX回归（bundle资源）、8种输出布局、7个Vulkan gate、0.11加载、
  5个OFX日志统计测试与新GPU统计工具检查通过。2400次换帧CPU结果分配2→2，
  GPU账本1,676,748→1,676,748字节；已验证仍持有结果和引擎销毁后的生命周期。
  未跑本机缺失参考checkout的外部oracle parity。

已构建 `ofx/build/bundle/SpektraLab.ofx.bundle` 0.11；构建交付时尚未部署，
其后用户已部署并测试，见§19。后续部署命令：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "D:\project\SpektraLab-main\ofx\deploy.ps1"
```

再从设置新 `SPEKTRALAB_OFX_TIMING_LOG` 的同一PowerShell启动Resolve，核验加载0.11，
固定§17工程、控件、编码和缓存状态，用独立文件名测首次/重复导出，才可判断端到端收益。
后续优化优先评估内部命令合并和减少逐节点等待，先保证依赖、屏障与资源生命周期；
本次max_active=1证据不支持仅去锁或恢复EnginePool。0.10控件的Undo/保存重开等宿主验收仍待完成。

## 19. 0.11 部署后实片反馈：收益有限（2026-11-14 17:27）

用户截图作业6为5:07；0.10重复作业5为5:16，少约9秒、约3%。这轮未解决慢导出的主要问题，
不能把合成测试的18.9%作为实际交付收益。仅一轮、跨进程，未重新记录全部控件与缓存条件。

核查安装文件与0.11最终构建散列一致；Resolve 17:20重新启动并加载插件，17:27:02完成2608帧。
新文件 `SPEKTRA LAB TEST2.mov` 的视频packet payload散列与0.10两份文件相同。
未找到本次导出的OFX分段CSV，原CSV最后写入16:09，因此还不能确定各阶段的变化。
Resolve现已关闭，未自动重启或改代码。详细核查见
`ofx/build/real-export-20261114/011-user-export-review.md`。

## 20. 0.11完整复测与真实GPU诊断（2026-11-16）

沿用B时间线2608帧、3840×2160、30000/1001 fps、H.265 NVIDIA Main/AAC；
曝光锁定EV0、Halation关闭、缓存None和optimized关闭。首次276.189秒（9.443 fps），
同进程重复273.881秒（9.522 fps）。首次已预览，不称完全冷启动。
正式full回调各2608次，completed cache命中0，max_active=1。

输入处理4.88/4.78、换帧含上传14.44/14.39、引擎含读回57.40/57.32、输出7.01/7.02 ms/帧；
引擎约占回调68.5%，显式锁等待近零。回调之外约57.4/55.7秒包含宿主多种工作，不能称纯编码。

独立进程开启详细GPU日志，真实16帧短段诊断，丢弃前三帧后，渲染每帧58次同步提交。
GPU命令区间总和中位23.07 ms、CPU等待47.37 ms，两者重叠不可相加。
IIR小任务每帧6次，单次GPU约0.0016 ms、CPU等待约3.39 ms；readback GPU约2.52 ms、
CPU复制约3.51 ms。下一步优先验证命令合并和减少逐节点同步，保留依赖屏障及缓冲生命周期。
不能把全部等待差额当成可保证消除的时间，短段诊断耗时不作为正式导出成绩。

两份文件全量视频/音频解码通过，2608帧，packet hash与11月14日各输出一致。
原项目/时间线settings、导出XML字段、三个节点14项显式参数、页面、播放头、marks和预设列表均已恢复；
原6条任务未变，新增3条完成任务保留。详细GPU日志已关闭，当前会话保留普通OFX计时。
本轮未改插件、引擎、材料或安装文件，不构成旧版/新版受控A/B。
完整口径、文件和检查见 `ofx/build/real-export-20261116/REPORT.zh-CN.md`。

## 21. 0.12跨节点批量提交与实片验证（2026-11-16）

Vulkan把上传、复制、清零和dispatch记录到有序批次，跨节点继续记录，到真正flush/读回/帧结束等
边界才等待。每次pending dispatch独立descriptor和host参数片段，persistent存储延迟销毁，
普通device scratch按屏障顺序复用；Metal节点边界策略不变。记录边界、缓存上限、四个计数和
`SPEKTRAFILM_VULKAN_BATCH=0/1`对照开关见API-SPEC §20。数学、shader、材料与full分辨率未改。

实际通过临时`OFX_PLUGIN_PATH`加载工作区0.12，系统安装0.11未覆盖。
B时间线2608帧、4K/29.97、H.265 NVIDIA Main/AAC，锁定EV0、Halation关闭，缓存None。
同一候选文件，关闭→开启→关闭的整段耗时275.338→256.835→275.274秒；
关闭均值比开启多18.471秒，观察降低6.71%。引擎均值57.488→50.637 ms/帧，
所有正式帧均full/4K、completed cache命中0，回调之外约55–56秒。
不是与旧版0.10/0.11的受控版本比较，不承诺其他配置同样收益。

最后修复失败shader设置预留host片段的空flush回收，最终构建晚间确认256.018秒；
与中午相隔数小时，不纳入中午A/B/A收益计算。四份完整视频/音频解码均通过，各2608帧，
视频packet hash和contact图与旧输出相同。完整报告 `ofx/build/real-export-012-20261116/REPORT.zh-CN.md`。

本地43组OFX、8输出布局、六个Vulkan执行gate、2400次换帧等通过；
**独立resample执行gate未完成**：卡巴斯基启发式检测并删除该检查程序，未恢复或放行，未认定误报。
外部Metal/Python参考parity未跑。最终bundle SHA-256：
`2131F654BFF8E6C49EB9D88619C13259E6A5EDB31C4596BC28A73E4C1CC077C4`。

项目/导出/控件状态已恢复，原9条任务完整保留，新增Job10…13保留，临时预设已删除。
已备份并仅移除SpektraLab失效缓存条目让Resolve重新扫描，其他插件缓存原字节保持不变；
标准安装版0.11节点已恢复可用。部署脚本现在拒绝运行中的Resolve、遇复制错误停止并核对SHA-256。
正式启用0.12前仍需关闭Resolve，在管理员PowerShell运行 `ofx/deploy.ps1`；不要将工作区测试误记为已安装。

## 22. 0.13可选浮点出口与中文界面（2026-11-17）

已按 `docs/OFX-GRADING-HEADROOM.zh-CN.md` 先诊断再实现；完整数据、CST 接线与限制见
`docs/OFX-GRADING-HEADROOM-RESULTS.zh-CN.md`。原始材料位于 `ofx/build/headroom-013-20261117/`。

胶片曲线端点首先合并极端阶梯，印相扫描与 CAM16 亮度压缩继续收敛；旧 RGBA16 出口又额外量化并裁掉锐化负值。
本次不改材料、默认 CAM16、shader 数学，不把浮点出口称作材料细节恢复。DWG／DaVinci Intermediate、负片中间片未捆绑。

新增 `spk_render_float/spk_reprint_float/spk_float_result_free`，最终 RGB float32 一次读回、自有结果存储，
共用负片／tier 缓存，跨 session／engine 寿命有效。合同 §21 规定布局、非有限值、释放及颜色语义。
OFX 新增 `output_precision`：0 传统 16 位（默认），1 浮点调色；有限负值／超白／近黑保持浮点，
非有限 RGB 在 OFX 边界置零，alpha 沿用输入，预览无中间整数舍入。完成帧键包含新选项。

语言：Windows Resolve 的 `Preferences/config.user.xml` 中文选项→简体中文，其他语言→英语；auto 才跟随 Windows UI 语言。
参数 ID、整数选择索引与默认值不变，创建实例时刷新标签／提示／接线说明，减少旧语言缓存影响。
真实 Resolve 21.1 进程加载工作区 0.13，中文控件读回通过；未临时更改用户语言首选项。

验证：旧 OFX 43 组、原有 8 布局、新 float 数值／alpha／反向行／预览／参数／缓存／寿命、六项 Vulkan 与 DLL 新符号通过。
回归先在传统路径下失败，再在浮点路径通过。独立 resample 安全软件阻断 gate 未恢复／执行；外部 Python／Metal parity 未跑。
Resolve 内 4K float EXR 保留 6995 个负值分量，与 materialise 前采样误差 <1e-8；后置降曝光／提暗部仍保留差异。

独立 36 帧、4K/29.97、H.265 NVIDIA Main 短片 A/B/A/B 实导出 12.769/11.446/11.385/11.324 秒，
full 回调各 36，完成帧命中 1/0/0/0，均完整解码且无 dup/drop。静态图整段复用的预备导出已剔除。
这是照片加逐帧微小曝光变化的短测试，不是原 2608 帧多镜头时间线复测；不作加速主张。
同照片原生适配器暖机均值 full 传统95.293/float102.567 ms，preview→4K 传统56.748/float57.522 ms，
仅作新增读回成本观察，不能替代宿主导出或实际交互播放。单个 4K RGB32F 结果约99.53 MB，旧 RGBA16 约66.36 MB。

本轮开始时系统插件已经由用户更新为 **0.12**（与上一节测试结束时的0.11不同，以本次实时核对为准）。
工作区候选 **0.13** SHA256：`F351627382308823F99CD9730D899102B269903AC6579F7EBB63363E44950F3C`。
测试仅用进程级 `OFX_PLUGIN_PATH`，未替换系统安装；结束已恢复“银杏 / Ginkgo - Rhythm 60s / Color”与系统0.12实际模块路径。
已备份并仅重建 SpektraLab 的系统／测试缓存条目，其他插件条目原字节保留。正式部署0.13仍需关闭Resolve并运行管理员部署脚本。

## 23. 0.14 多镜头渲染的缓存占用（2026-11-19）

Resolve MCP 只读核对了“银杏”。已有导出任务指向 `Ginkgo - Rhythm 60s`。核对时该时间线长 848 帧，三个视频轨道分别有 7、5、6 个片段，每个片段各有一个 SpektraLab 节点。项目设置为 3840×2160、29.97 fps、渲染缓存 None。进程实际加载系统目录的 0.13。用户继续在“短视频”时间线上剪辑，本轮所有渲染验证均在独立进程中进行。

**原因与修复。** 0.13 把 CPU 输入暂存、引擎会话、各质量档的底片和输出结果绑在每个效果实例上。宿主保留片段实例时，已经渲染完的镜头仍可占用这些资源。0.14 在 OFX 适配层保留最近两个实例的帧缓存，支持相邻镜头交替请求。活动回调持有自己的引用直到写完宿主输出，因此并发渲染期间可以暂时多于两份。清缓存请求及实例销毁会移除相应条目。回看已释放的镜头时，插件从输入和当前参数重新渲染；相同尺寸的闲置 CPU 输入空间可以复用。

**持续渲染对照。** 从同一组 18 段原素材按片段偏移抽取连续帧，按时间线上最上层可见片段的覆盖长度分配，共 848 帧。缩至 960×540，保持 18 个实例存活，传统与浮点输出按镜头交替，关闭自动曝光与 halation。两个独立进程使用相同引擎、参数和样本，对照逐实例持有与新缓存策略。每个镜头的校验值覆盖该镜头所有输出帧的全部原生像素字节，18 组全部一致。此输入只用于验证缓存，未重建 Resolve 的调色节点、叠化与编码。

| 第 18 个镜头结束时，960×540 | 原缓存策略 | 0.14 |
|---|---:|---:|
| 保留的引擎会话 | 18 | 2 |
| GPU 输入图像与底片（合计，十进制 MB） | 223.95 | 24.88 |
| CPU 输入暂存（MB） | 149.30 | 16.59 |
| 引擎仍交给调用方持有的 CPU 输出存储（MB） | 103.68 | 12.44 |

**4K 检查。** 另取每段素材一帧，以 3840×2160 顺序运行新版。引擎账本中的 GPU 输入和底片从第 2 至第 18 个镜头稳定为 398,131,200 字节。这个数字只统计上述两类缓冲；设备暂存、查找表、宿主显存和并发回调需要单独计量。根据用户反馈与缓存行为，累积占用是后段掉速的可能原因。当时缺少逐帧插件计时，独立测试没有复现 0–0.5 fps，实际工程的后段帧率仍待 Resolve 整段导出验证。

**验证与交付。** 原缓存策略在两会话上限检查中失败，新策略通过。还检查了回看旧镜头的像素、双镜头交替、活动结果在淘汰与清理期间的有效性、43 组 OFX 回归、8 种输出布局、浮点输出与版本加载。原始结果与抽帧清单在 `ofx/build/multiclip-014-20261119/`，汇总为 `verification.json`。工作区 0.14 的 SHA-256 为 `1BA9076948481278B6F388BD5DF0CFF54BDF1BA0867049EAF68216567538A3E5`。系统插件仍为用户安装的 0.13。

## 24. 0.15 预览放大与完整画面写回（2026-12-06）

0.15 对预览放大按输出行分工，每个工作线程暂存两行横向插值结果，源行跨多个输出行时复用。传统输出沿用 16 位舍入顺序，浮点预览使用双精度插值，完整分辨率的浮点输出跳过采样坐标表。至少 1920×1080 像素的画面，若目标行对齐且与输入行分离，会使用 SSE2 流式写入，并在各线程交还结果前完成写入屏障；其他行使用普通写入。两种路径均从对应输入像素复制 alpha。

**独立对照。** 同一张 3840×2160 图像、RTX 5070 Laptop GPU、自动曝光与 halation 关闭。按旧、新、新、旧、旧、新分别启动进程，每个进程依次测四种模式六次，每种去掉首次，先取五次暖机测量的中位数，再取每版三个进程的中位数。每次变更时间以强制计算，完成帧缓存命中为零。测试前 GPU 利用率 1%、温度 46°C，Windows 后台服务有 CPU 活动。

| 输出到 4K 的模式 | 写回 0.14 → 0.15（毫秒） | 独立渲染与写回合计 0.14 → 0.15（毫秒） |
|---|---:|---:|
| 完整分辨率，传统 | 8.13 → 6.15 | 77.11 → 77.58 |
| 完整分辨率，浮点 | 9.00 → 7.78 | 81.25 → 81.72 |
| 960×540 预览，传统 | 10.16 → 7.76 | 38.54 → 36.85 |
| 960×540 预览，浮点 | 12.08 → 7.21 | 41.43 → 36.66 |

预览的两种模式均缩短了独立测量的合计时间。完整分辨率的合计时间略增，约 0.47 ms。耗时范围包括连续内存输入的桥接、引擎和转换；宿主取帧、编码及整段导出的开销需在 Resolve 内另测。

**校验。** 输出检查使用独立标量计算，覆盖反向行、行尾填充、缩放边界及原地写入。完整分辨率的传统模式校验全部 65,536 个 16 位码值，浮点模式检查负值、超白、非有限值、负零和透明通道位模式。工作区插件通过 0.15 加载检查，SHA-256 为 `14225365AF3A5139E48613712A181B85EA9BD0E8572B36C1595F5AC7E5014071`。每轮计时、负载记录及汇总保存在 `ofx/build/output-015-20261206/` 中的 `final-*.csv`、`load.txt`、`summary.json`。

## 25. 0.16 Vulkan 底片复用与成片读回（2026-12-06）

尺寸恰好一致时，Vulkan 会让会话直接持有渲染出的底片或档位输入，最后一个引用释放后归还池。若缓冲大于画面的实际需求，仍拷贝到尺寸匹配的存储。会话持有期间，显存计入现有 `persistent.bytes`。Vulkan 在批次有空间时将读回排在生产该结果的命令之后，等待队列完成再复制到 CPU。Metal 维持原有的复制与同步策略。详见 API-SPEC §20。

**独立对照。** 用 RTX 5070 Laptop GPU 渲染同一 4K 原图，每一轮开启新进程。按 0.15、仅合批、完整候选三组交错执行九轮。每个进程依次测四种模式各六次，去掉每种模式的首个样本，取暖机样本的进程中位数，再取三个进程中位数。自动曝光、Halation 和详细诊断关闭，完成帧缓存命中为零。测试前 GPU 利用率 21%，温度 46.88°C。合计包括输入桥接、引擎与写回，不含 Resolve 取帧与编码。

| 输出到 4K 的模式 | 0.15（毫秒） | 仅合批（毫秒） | 0.16（毫秒） |
|---|---:|---:|---:|
| 全分辨率，传统 | 72.92 | 72.86 | 69.49 |
| 全分辨率，浮点 | 75.07 | 76.51 | 73.52 |
| 960×540 预览，传统 | 31.65 | 31.95 | 32.48 |
| 960×540 预览，浮点 | 32.21 | 32.00 | 32.29 |

单独的 GPU 日志显示，在这一配置中，换帧与渲染的提交次数由全分辨率 4 次、预览 5 次降为每帧 2 次。全分辨率样本各少一次 99,532,800 字节的设备内复制。仅合批未取得一致的提速。沿用此对照需保留当前处理分辨率与渲染条件。“银杏”的持续掉速及实际导出收益仍待宿主复测。

**验证。** Vulkan 传输测试覆盖合批及逐次提交、读回顺序、保留与归还池。2400 次换帧的引擎账本暖机后稳定在 1,707,468 字节。以同一 4K 照片生成具有不同曝光的 18 组输入，共 36 帧。传统与浮点按组交替，每组全部原生输出像素的校验值与 0.15 一致。另有 108 帧小尺寸多实例检查、43 组 OFX 回归、9 种输出布局、浮点出口及 Vulkan smoke 通过。系统未部署本次版本。

计时与校验见 `ofx/build/readback-016-20261206/pin-summary.json`，只合批的首轮对照见同目录 `readback-only-summary.json`。工作区 0.16 加载通过，SHA-256 为 `0991ADBB5632D503231C0C5A04C3E728514F73CCFF7CF9425ECA2D11D0A64B18`。

## 26. 0.17 印相配对与色彩对照（2026-12-08）

**实际设置。** OFX 默认 Rec.2020 Linear 进出，兼容 Rec.709 色域的 Linear 进出。CCTF 编解码均交给 CST，印相保留默认 CAM16 色域与亮度压缩。传统 16 位与浮点 32 位仍由原控件选择。旧版默认 Portra Endura，切换胶片时相纸由独立控件决定。

**对照。** 独立 Vulkan 引擎按 OFX 参数渲染全部 16 款胶片，固定 Rec.2020 Linear、手动 EV 0 和中性滤色，关闭光晕、颗粒和眩光。比较 Portra Endura 与各胶片元数据的 `target_print`。色卡含 11 个灰阶和 12 个彩色块，按 D65 CIELAB 计算 ΔE76。8 款的目标材料本来就是 Endura，输出逐位一致。其余 8 款中，彩色块的 ΔE76 中位数为 5.48～5.95，中灰亮度差小于 0.4 L*。两张仓库照片上，Pro 400H 换用 Crystal Archive Type II 的图像 ΔE76 中位数为 2.94／3.93，Vision3 500T 换 2383 为 2.53／5.61。差值量化观感变化，材料组合由调色意图选择。样片是显示参照 JPEG 转为线性输入，另有合成色卡。

**输入伽马对照。** 以 Portra 400 的合成色卡为例，0.18 Linear 中灰的 sRGB 编码约为 0.461。把后者误当 Linear 后，输入中灰高约 1.36 EV，印相 L* 由 48.75 到 73.60。该对照关闭自动曝光，用于隔离输入误读。

**实现与验证。** 「相纸／正片型号」新增「匹配胶片的印相材料」，中文与英文都可显示。富士三款跟随 Crystal Archive Type II，Vision3 四款和 Verita 200D 跟随 2383，其余跟随 Portra Endura。模式解析为实际印相材料 ID，按已有规则复用或重新生成负片。明确材料的选择索引和 Portra Endura 默认值保持兼容。通过 44 组 OFX 回归和 9 种输出布局，验证 400H、500T 与手动指定同一配对的像素一致。16 款 × 两种配对的 32 份原生浮点色卡在 Vulkan 合批开启和关闭时散列一致。比对了 Vulkan、着色器、引擎管线、材料和缓存文件的源码散列。系统未部署，0.17 的 Resolve 控件和用户镜头仍待宿主确认。

对照脚本、图和数值位于 `ofx/build/color-017-20261208/`，汇总为 `comparison.json`。对照图左侧为 Portra Endura，右侧为胶片元数据指定的印相。工作区插件 0.17 SHA-256 为 `06A9C56C64E2D267A3AD65597509C64E82E3C870A04F01ED2519B0D221420E59`。

## 27. 0.18 显存预算与 4K 处理（2026-12-09）

**显存。** Resolve 21.1 的「限制 Resolve 内存使用」是系统 RAM 设置。已查的 Resolve 脚本接口和 OFX 接口没有向本插件传递 VRAM 上限的字段。0.18 按选中 Vulkan 设备的分堆预算分配，驱动无该扩展时使用它报告的堆容量。可以在启动 Resolve 前设置 `SPEKTRALAB_VULKAN_VRAM_LIMIT_MIB` 作为额外的设备本地缓冲上限。分配压力下只回收空闲、未被命令引用的缓冲。工作集仍超出上限时返回分配错误。验证覆盖 16 MiB 限额、回收、拒绝和恢复。限额的口径与计数器见 API-SPEC §20。[Resolve 21.1 手册](https://documents.blackmagicdesign.com/UserManuals/DaVinciResolveReferenceManual.pdf#page=96)

**处理路径。** CPU 将宿主 RGBA 行打包成 RGB，Vulkan 把换帧数据直接传入会话已有的 RGB 图像。单帧 3840×2160 传输少 33,177,600 字节，输出 alpha 来自原始宿主行。Windows/Vulkan 渲染计算当前测光模式所需的统计值，显式测光仍可查询七种模式。FIR 内部像素以步进地址读取，相同的边界反射和累加顺序继续生效。

**对照口径。** RTX 5070 Laptop GPU，开始时 GPU 利用率 0%、44.59°C、已用显存 1546 MiB。同一张转为 Rec.2020 Linear 的 4K 照片，Portra 400 和 Portra Endura，自动曝光与光晕开启，颗粒及眩光关闭。九次置换启动进程，每组每档五个暖机样本，取各进程中位数后再取中位数。每帧更换时间以强制渲染，完成帧缓存命中为零。旧路径为候选探针中使用全部测光、RGBA 输入和备份的旧 SPIR-V。以下计时包括输入准备、引擎与输出，无 Resolve 解码、编码或界面开销。

| 输出到 4K 的模式 | 旧路径（毫秒/帧） | 0.18（毫秒/帧） |
|---|---:|---:|
| 3840×2160，传统 16 位 | 120.04 | 107.16 |
| 3840×2160，浮点 | 123.18 | 111.39 |
| 960×540 预览，传统 16 位 | 52.96 | 34.36 |
| 960×540 预览，浮点 | 54.03 | 34.99 |

四种模式共 24 份输出的完整 RGBA 校验值一致。复用栅栏的额外对照没有稳定收益，未采用。原始记录位于开发目录 `ofx/build/ada-ofx-018/`，汇总为 `meter-summary.json`。当前机器只检测到 RTX 5070 Laptop。200 Ada 在 Resolve 的 5.5 fps 导出及 4K60 全分辨率播放仍需用同机同素材复测。

本节测试所用 0.18 二进制的 SHA-256 为 `C5C80705E4FB26E0365A723CE1D46366719C1C5276870C2C97FB59C52599E08F`。本机完成 44 组 OFX 回归、144 组 FIR 边界对照、2400 次换帧、七种测光下的先测光与先渲染等价性，以及 Qt 的导出和编辑状态检查。macOS 真机和外部 Python oracle 仍需对应环境。用法及 Resolve 计时方法见 [OFX README](../ofx/README.md)。

### 27.1 追加的全分辨率对照与导出回归检查

复用 §27 的 RTX 5070 Laptop GPU、4K 照片及参数。分开采集逐内核诊断与正常批量提交的墙钟时间。诊断模式下，一次全分辨率处理的 14 次 FIR dispatch 合计约 10.6 ms GPU 区间。纵向共享内存分块复测未带来稳定的整帧收益。合并小半径的两次卷积后，FIR dispatch 降到 11 次。八对交错进程中，传统 16 位全分辨率中位数为 98.32→97.53 ms/帧，而浮点预览为 34.09→35.20 ms/帧。去除传输后的宽同步屏障也未得到稳定的整帧提速。各卷积实现的 24 组 RGBA 输出校验值一致，0.18 保留原有实现。原始记录位于开发目录 `ofx/build/ada-ofx-018/round2/`。

`analyze_timing.py --baseline` 可比较两次真实导出的全分辨率回调。脚本要求尺寸、帧时间和宿主渲染模式匹配。配对时剔除任一轮新建会话或命中已完成帧缓存的帧，并报告回调和引擎耗时的中位数与 P95。给定 `--max-regression-percent` 后，回调中位数和 P95 都须满足上限。用 §17 的两份既有实片日志复验时，匹配了 2608 个全分辨率回调和 2601 对可比较的暖机回调。该结果用于核对分析工具，200 Ada 的导出耗时与 4K60 全分辨率播放 FPS 仍待采集。 [使用方法](../ofx/README.md#gpu-memory-and-resolve-performance)

## 28. 0.19 预览与自动测光缩小路径（2026-12-09）

Vulkan 在两轴均缩小 2–7 倍时，只存双线性采样会读取的纵向滤波行，并只在需要的列上计算横向滤波。两次滤波的顺序、浮点输出、中间舍入、镜像边缘和最终取样坐标与原实现相同。其它比例沿用整图滤波。4K 源的缩小步骤省掉一张 99,532,800 字节的全尺寸横向滤波中间图，纵向中间图也只保留被采样的行。这里的大小描述逻辑中间缓冲，设备缓冲池占用仍取决于其它阶段及现有分配。

4K 全分辨率使用该路径建立自动测光的 1600 长边输入，胶片、印相和输出继续处理 3840×2160。锁定曝光或关闭自动曝光的全分辨率帧不经过这次测光缩小。`live` 的 960 长边源也可以复用这套路径。

在 RTX 5070 Laptop GPU 上，沿用 §27 样片、素材处理与胶片相纸参数。以 0.18 和 0.19 候选交错启动八对进程，每进程每档五个暖机样本，完成帧缓存命中为零。取各进程中位数后再取中位数，范围为独立 OFX 适配层输入准备、渲染和输出。

| 输出到 4K 的模式 | 0.18（毫秒/帧） | 0.19（毫秒/帧） |
|---|---:|---:|
| 3840×2160，传统 16 位 | 98.91 | 96.85 |
| 3840×2160，浮点 | 102.10 | 100.71 |
| 960×540 预览，传统 16 位 | 33.90 | 32.21 |
| 960×540 预览，浮点 | 34.77 | 33.64 |

24 组最终 RGBA 校验值全相等。Vulkan smoke 中七组尺寸在批量和同步两种提交方式下与原来的整图 FIR 加双线性结果逐位一致，覆盖了非整数比例、奇数尺寸和缩小至单像素的镜像取样。2400 次换帧检查未观察到引擎占用增长。原始实验来自开发目录 `ofx/build/ada-ofx-018/round3/`。200 Ada 的 Resolve 导出和 4K60 全分辨率播放仍需同机实片复测。

## 29. 0.20 滤波参数传递与长时间掉速诊断

FIR、IIR、混合、仿射及 Vulkan 缩小滤波的参数随计算命令传递。RTX 5070 Laptop GPU 上沿用 §28 的 4K 样片与光晕设置，锁定曝光为 0 EV 时，单独采集的同步诊断在全分辨率渲染区间记录了 49→7 次 Vulkan 上传。正常批量提交的六对交错进程，每档取五个无结果缓存命中的暖机样本。锁定曝光的传统 16 位全分辨率帧时由 89.68 降到 89.24 ms，自动曝光由 96.52 降到 95.24 ms，锁定曝光预览基本持平。两种曝光设置共 48 组 RGBA 校验值一致。原始记录在 `ofx/build/inline-019/`。该对照为 OFX 适配层计时，200 Ada 的 Resolve 实测仍待采集。

`analyze_timing.py --window-seconds` 报告各时段的回调 P95、宿主和引擎实际分辨率。全段统计中的 `between_callbacks_ms` 表示第一笔至最后一笔记录之间的无回调覆盖时间，可包含预览间隔、用户停顿或宿主开销。连续播放或同一导出任务应使用单独截取的日志。

## 30. 0.21 显存与回调时间对照

启用 `SPEKTRALAB_OFX_MEMORY_LOG=1` 后，若同时设置了 OFX 计时路径，插件每秒最多采集一次已完成回调的引擎显存报告。分析工具按进程运行标识和回调序号配对，可看到驱动预算、估计用量、插件自己的分配与累计回收次数。采样可能漏掉短时峰值及失败回调。独立导出速度对照应使用常规计时。 [采集方法](../ofx/README.md#gpu-memory-and-resolve-performance)

在 RTX 5070 Laptop 的 4K 锁定曝光独立探针中，自动预算采样的插件本地分配约 854–866 MiB，未发生预算回收。进程限额设为 865 MiB 时通过渲染，累计采到 5 次预算回收。设为 850 MiB 时全分辨率渲染返回预算不足。该实验用于验证采集和限额行为，200 Ada 仍需在 Resolve 中复测。

### 30.1 连续全分辨率与预览交替对照

RTX 5070 Laptop、3840×2160、锁定曝光 0 EV、光晕开启。进程限额 865 MiB 时，`spektralab_ofx_headroom_performance --iterations 20 --full-only` 连续请求 40 次全分辨率渲染，交替使用两种输出格式。采样到的累计预算回收为零。用 `--iterations 18` 交替请求全分辨率与预览时，三轮各 72 次回调，最后采样的累计回收为 16–17 次。单独尝试优先释放足够满足缺口的最小闲置缓冲，在三对交错进程中未减少回收或全分辨率 P95，原回收策略继续使用。24 组输出校验值一致。记录在开发目录 `ofx/build/vram-telemetry/`。探针的交替模式与 Resolve 实际导出条件应分别核对。

同一配置下，也测试了为预览缓存直接分配精确尺寸的设备缓冲，避免先用超尺寸缓冲渲染，再复制到持久存储。在 865 MiB 下各跑三组交错进程，每组 72 次回调。每组全分辨率帧时 P95 的中位数由 95.90 ms 到 98.18 ms，按采样统计的分配和回收次数也未下降。24 组输出校验值一致，两种实现都在 850 MiB 限额下返回预算不足。实验代码已撤回，原始记录为同目录中的 `cache-*`。

## 31. 0.22 独立扫描目标与跨机色彩验收

0.22（`fe07bc7`）将扫描目标与 OFX 的线性工作空间分开。默认跟随工作空间，可选匹配桌面版 sRGB。实际使用的相纸或正片显示在胶片型号下方。

开发机使用 Resolve Studio 21.1.0.17 和 Rec.2020 Linear 接线。固定相纸色卡的饱和蓝换片色相由默认扫描的 −1.43° 恢复至桌面 sRGB 扫描的 +2.56°，原版参考为 +2.57°。色卡两轮门禁通过，默认画面与 0.17 实测逐像素相同。已核验加载的 0.22 二进制 SHA-256 为 `E64ADAADC56F3952E0B301E065D73A974EA49EEDF32B6E2E3586AE673C2FDCB8`。[实测报告](OFX-FILM-SWITCH.zh-CN.md#022-实装复测)

2026-12-11 使用系统安装的同散列 0.22 重跑色卡，并在手动 DaVinci YRGB 工程副本中完成三帧同源桌面 A/B。桌面 sRGB 扫描更接近固定相纸下的饱和蓝和绿光，单独改相纸时两款胶片的颜色变化可重复。两种扫描模式与相纸设置保存重开均读回正确。匹配相纸后的局部深阴影偏差同时出现在两种扫描模式。详见 [实际工程复测](OFX-FILM-SWITCH.zh-CN.md#2026-12-11-开发机实际工程复测) 和 [控件使用示例](OFX-CONTROLS.zh-CN.md#色彩空间接线)。

截至 2026-12-11，目标机的色卡、实际色彩管理下的 2–3 帧实片、原版同源参考、相纸配对及旧工程重开均待验证。已有 Windows 安装包、可复跑色卡和判定脚本。按 [跨机采集清单](OFX-022-WINDOWS-ACCEPTANCE.zh-CN.md) 回填结果。

## 32. 0.24 显存传输与滤波预取（2026-12-25）

本机 Resolve 21.1 通过 CUDA 流交付两张 4K 浮点 RGBA 图像。适配层在同一块显卡上与 Vulkan 共享一块缓冲。不能共享时走锁页主存中转，普通主存输入沿用原有接口。IIR 滤波每次预取 16 个值，保留每条线的递推顺序。胶片、相纸、扫描和输出设置保持不变。

分进程首次导出 96 帧用时 34.41 → 8.41 秒。两轮重复合计 3.47 → 12.11 fps。三条传输路径的实测浮点帧逐位一致。960 帧重复片段首尾插件耗时接近，原「银杏」完整时间线、实际监看播放和其他机型待验。诊断时先看「检查输入／CST 接线」的上次传输方式，再核对日志。原始数据留在开发机 `ofx/build/perf-1220/`。详见[独立回归记录](OFX-024-PERFORMANCE.zh-CN.md)。

## 33. 0.25 标准 ID 安装（2026-12-25）

开发机已备份 0.22 并安装 0.25，清单 73 项一致，独立加载通过。插件 SHA-256 为 `F089FB480F86FDB6A0737DE8E032EE28311EFE509202EC6E87450B3AC20E83B7`。下一步用标准 ID 在 Resolve 重开旧工程副本。手动曝光项目检查逐像素一致性，依赖自动或锁定曝光的项目单独记录迁移差异。

## 34. 调参优化（2026-12-26，0.25 已推送）

仅调整手动 EV 时沿用原管线，所有分辨率的底片仍失效。材料文件逐字节相同时复用解析结果，参数不变时复用印相表。仅在预览宽高同为精确 2、4、8 倍时简化坐标计算。IIR 预取路径按行读取混合权重，跳过无需累加的读取。滤波顺序、精度及材料不变。

候选插件 SHA-256 以 `046E018A` 开头，独立构建保存在 `ofx/build/opt-1226/plugin/bundle/`。核验时连同 `spk_iir_df_lines.spv` 和 `spk_ofx_present.spv` 一起检查。使用 `--recovery 22` 跟踪连续调参后恢复全分辨率的 21 帧。详见[独立回归及复跑条件](OFX-025-GRADING.zh-CN.md#2026-12-26-独立调参回归)和[失效规则](../API-SPEC-callable-render-service.md#234-windows-edit-invalidation)。本轮未在 Resolve 中播放或导出。

## 35. 0.27 本机候选（2026-12-27）

**12 月 28 日补充**　改名前的 0.27 干净构建位于 `ofx/build/opt-1227/clean/plugin/bundle/`，插件 SHA-256 以 `8ABA8EDD` 开头。新包增加 `spk_spectral_tile.spv`，不能混用下文的首版。光谱计算、印相表上传与预览存储的[独立对照](OFX-027-PERFORMANCE.zh-CN.md#第二轮独立对照)已完成。Resolve 播放、导出和旧工程验收仍待实测。

基线提交 `797b4e6` 之后，`5e9a6c7` 为 Windows CUDA 源文件补上编译条件，修复了 Metal 构建误编该文件导致的头文件缺失。[跨后端对照](https://github.com/LlEeOo-Z/FilmWeave/actions/runs/51938681475)已通过，未改像素容差。该结果只覆盖已推送的 0.25。

0.27 在支持互操作的 NVIDIA 设备上使用分块 FIR，保留纵向再横向的运算顺序，首次累加省去零平面。原尺寸直传合并传统 16 位量化和写回。多个分量仍各自调度。调试时分别用 `SPEKTRALAB_OFX_TILED_FIR=0` 和 `SPEKTRALAB_OFX_FUSED_OUTPUT=0` 恢复旧路径。使用整包，勿混用其他构建的着色器。

标准 ID 的干净构建位于 `ofx/build/v027/clean/plugin/bundle/`，插件 SHA-256 以 `5B153997` 开头。参考[独立回归、散列和复跑方法](OFX-027-PERFORMANCE.zh-CN.md)。独立测试期间未替换系统插件。安装后以整包清单和实际加载路径为准。下一步在不同 Resolve 进程中核对同一工程副本的显示延迟、长片导出及逐帧画面。
