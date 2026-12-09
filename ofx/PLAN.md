# SpektraLab OFX 插件开发总计划

> 工作区 0.18 已构建，最后核对的系统安装为 0.17。0.18 显存和 4K 独立对照见 W2.14。目标宿主为 Windows 版 DaVinci Resolve，许可为 GPL-3.0。
> 基座：本仓库 `engine/` 的 Windows/Vulkan 移植（MinGW GCC 15.2 + RTX 5070 Ti 验收），
> 进程内链接 C ABI，与 macOS 端同一架构。
> 参考（同为 GPL-3.0，可合法复用）：`oldandangry/Film-Juicer`（OFX 宿主集成）、
> `chaert-s/spektrafilm-ofx`（Vulkan 着色器组织）。
> 明确不做：胶片颗粒（连带砍掉 Philox/Poisson 内核与相关 parity 负担）。

## 设计决策

| 决策 | 选择 | 理由 |
|---|---|---|
| 渲染路线 | OFX 回调拿 CPU 浮点缓冲 → 引擎自有 Vulkan 设备渲染 → CPU 读回 | 与 `spektralab-host` 相同路径，已验收；不碰 Resolve 的 CUDA 上下文 |
| 引擎集成 | 静态链接 `spektralab_core`＋pipeline，同进程 | 共用 C++ 阶段与材料数据，Vulkan 的整图跨后端 parity 仍待验收 |
| 交互缓存 | shoot/print 分层缓存＋每 tier 一个完全相同请求的结果缓存 | 避免重复重印；首次顺序播放仍受同步引擎耗时限制 |
| 随机效果 | grain 与 glare 均固定关闭 | 当前 OFX 不做胶片颗粒，也暂不引入 glare 的逐帧随机性 |
| 暂不支持 | contrast mask、Scene Latitude 应用、Cineon DI、片边与日期 | 与 Windows 移植范围一致，未移植的引擎请求显式拒绝 |

## 里程碑

### W2.14 — 按设备预算分配显存与 4K 渲染提速（2026-12-09，0.18）

根据 Vulkan 驱动的显存预算限制分配，并支持进程级 MiB 上限。按需计算逐帧测光，CPU RGB 直传，FIR 内部像素使用步进寻址。4K 独立测试和像素校验见 `docs/PROJECT-HANDOFF.zh-CN.md` §27。200 Ada 上的导出和 4K60 全分辨率播放待实机对照。

### W2.13 — 按胶片匹配印相材料（2026-12-08，0.17）

在相纸／正片列表末尾追加匹配模式，跟随所选胶片数据的 `target_print`。旧选项的索引及默认值保持兼容。更新前后 CST 提示，明确已编码的 sRGB／Rec.709 和相机 Log 都需要在输入端转换。16 款胶片色卡、两张照片及回归见 `docs/PROJECT-HANDOFF.zh-CN.md` §26。

### W2.12 — Vulkan 底片复用与成片读回（2026-12-06，0.16）

尺寸相等时直接缓存底片和预览档输入。读回进入生产该结果的命令批次，在 CPU 读取之前等待队列完成。独立 4K 对照中，传统与浮点全分辨率的每帧总耗时分别减少 3.42 与 1.56 毫秒。预览变化较小，测量与像素校验见 `docs/PROJECT-HANDOFF.zh-CN.md` §25。

### W2.11 — 4K 画面写回（2026-12-06，0.15）

预览放大复用源行的横向插值，完整分辨率的浮点输出直接写入宿主行。大画面对齐且输入输出分离时使用流式写入。独立对照的四种模式、像素校验与适用范围见 `docs/PROJECT-HANDOFF.zh-CN.md` §24。

### W2.10 — 多镜头渲染时释放旧实例的帧缓存（2026-11-19，0.14）

- 同一进程保留最近使用的两个效果实例的帧状态，供连续渲染和双镜头交替复用。输出复制完成前，活动回调始终持有自己的状态。宿主请求清缓存或销毁实例时可主动释放。
- “银杏”原素材的独立检查、显存统计范围、宿主验证状态与构建散列见 `docs/PROJECT-HANDOFF.zh-CN.md` §23。

### W2.9 — 可选浮点出口与中文界面（2026-11-17，0.13）

- 先诊断再实现：胶片曲线端点先失去部分极端灰阶，印相扫描／亮度压缩继续收敛；旧 RGBA16
  额外量化并裁掉锐化负值。保留材料、默认 CAM16 与旧出口，不把 float 叫作材料宽容度恢复。
- 新增 RGB32F C 结果与 OFX 输出精度选择，复用负片／tier 缓存，独立生命周期，一次结果读回。
  默认传统 16 位兼容旧工程；float 预览直接到宿主浮点行。接口见 API-SPEC §21。
- 中文 Resolve 使用简体中文，其余英语；auto 才跟随系统 UI 语言。实例刷新标签／提示／接线说明，
  参数 ID、选择索引不变；实机中文控件读回通过。
- 旧 OFX 43 组、原 8 布局、新 float 数值／方向／alpha／缓存／寿命、Vulkan 六项、DLL 新符号通过。
  resample 安全软件阻断 gate 和外部 Python／Metal parity 仍未完成，未绕过安全软件。
- Resolve 内 4K float EXR 与 materialise 前数据匹配；后接降曝光／提暗部仍保留差异。
  36 帧实片短片 A/B/A/B 导出通过，不是原多镜头长时间线复测；原生探针 full float 有少量额外成本。
- 测试已恢复原“银杏”项目与系统 0.12；候选 0.13 仅在工作区，尚未部署。

完整记录：`../docs/OFX-GRADING-HEADROOM-RESULTS.zh-CN.md`；原始数据：`build/headroom-013-20261117/`。

### W2.8 — Vulkan跨节点批量提交（2026-11-16，0.12）

- upload/fill/copy/dispatch有序记录，跨节点继续编码；在flush、CPU读回、帧结束、trim、
  批次容量边界完成。每个pending dispatch独立descriptor/host参数片段，persistent物理存储延迟销毁，
  device scratch依靠原有内存屏障顺序复用。Metal默认节点策略保持flush，数学、shader和材料未改。
- 记录边界128操作/128 MiB host slices，允许单个较大上传；空闲host页最多128 MiB，
  或一块更大图像页+256 KiB。四项新计数、内部finish_node边界与GPU批次日志口径见API-SPEC §20。
  `SPEKTRAFILM_VULKAN_BATCH=0`恢复旧提交方式，默认开启；详细node/GPU诊断关闭时才作性能比较。
- 独立参数/descriptor、staging翻页、pending释放、scratch复用、自动rollover、trim、失败回收均有回归。
  延迟提交和缺失shader失败页回收分别在旧行为红、修复后绿。
- 本地：43组OFX（bundle资源）、8种CPU输出布局、六个Vulkan执行gate、两种batch模式transfer、
  2400次换帧、0.12加载与5项日志统计通过；换帧GPU账本1,676,748→1,676,748字节、CPU结果分配2→2。
  外部Metal/Python参考checkout缺失，未跑外部oracle parity。
- **resample执行gate未完成**：卡巴斯基删除`spk_vulkan_resample.exe`，
  `VHO:Exploit.Win64.CVE-2023-35359.gen`启发式高危；未恢复、改名或添加排除项，未认定误报。
  本地记录 `build/security-resample-20261116.md`，不把这一项算作通过。

真实B时间线2608帧、4K/29.97，H.265 NVIDIA Main/AAC；锁定EV0、Halation关闭、缓存None、optimized关闭。
同一候选二进制按关闭→开启→关闭，各进程先预览后首次正式导出：

| 实片对照 | 耗时 | 平均处理fps |
|---|---:|---:|
| A0 batch关闭 | 275.338 s | 9.472 |
| B1 batch开启 | 256.835 s | 10.154 |
| A2 batch关闭复查 | 275.274 s | 9.474 |

关闭均值275.306秒，开启少18.471秒（6.71%）；引擎均值57.488→50.637 ms/帧，
回调之外约55–56秒。所有正式帧均full、4K、cache hit=0，max_overlap=1。
这是该工程/机器上的batch开关差异，不是0.10/0.11旧版受控版本加速比。
随后只补失败页回收，最终构建晚间确认256.018秒、10.187 fps；间隔数小时，不纳入中午A/B/A均值。
四份输出全量视频/音频解码通过，各2608帧；视频packet hash和跨镜头contact图均与旧文件一致。

最终0.12 bundle SHA-256：`2131F654BFF8E6C49EB9D88619C13259E6A5EDB31C4596BC28A73E4C1CC077C4`。
用临时进程`OFX_PLUGIN_PATH`加载工作区完成实测，未覆盖系统安装0.11。
用户项目/时间线settings、导出XML字段、14项节点显式参数、页面/播放头/marks和预设列表已恢复，
原有9条任务不变，新增Job10…13保留。恢复标准路径时已备份并仅清除SpektraLab失效缓存条目，
其他插件缓存字节不变，原安装版节点已恢复可用。
部署脚本已增加关闭Resolve要求、复制失败停止和SHA-256核对；正式安装需管理员运行。
完整报告：`build/real-export-012-20261116/REPORT.zh-CN.md`。

### W2.7 — 结果缓冲复用与 GPU 分段诊断（2026-11-14，0.11）

**2026-11-16完整复测。** 当前0.11，B时间线2608帧，4K/29.97，QuickTime/H.265 NVIDIA Main、
AAC；曝光锁定EV0、Halation关闭，缓存None、optimized关闭，保留当前设置。
首次276.189秒（9.443 fps），重复273.881秒（9.522 fps）；正式full请求各2608次、completed命中0。
均值输入4.88/4.78、换帧含上传14.44/14.39、引擎含读回57.40/57.32、输出7.01/7.02 ms/帧。
引擎占回调约68.5%，全回调之外约57.4/55.7秒，不能将后者直接称纯编码时间。
这是不同日期的0.11测试，不与下文旧版数据计算版本加速比。

另一次重启启用GPU日志，真实16帧实片诊断，丢弃前三帧后：每帧渲染58次同步提交，
GPU命令区间总和中位23.07 ms，CPU等待47.37 ms；两者重叠不可相加。
IIR小任务每帧6次，单次GPU约0.0016 ms、CPU等待约3.39 ms；readback GPU约2.52 ms、
后续CPU复制约3.51 ms。优先验证命令合并与减少逐节点等待，必须保留屏障和资源生命周期，
不能把等待差额直接当作可保证消除的开销。详细诊断不作为导出性能成绩。

两个输出全量视频/音频解码通过、2608帧，packet hash与旧文件一致；跨镜头抽帧无明显异常。
原项目/时间线settings、导出预设XML字段、14项节点显式参数、播放头、空marks和预设列表均已恢复，
原6条任务不变；新增Job7/8正式测试、Job9短段诊断保留。已重启关闭详细GPU日志，普通OFX日志继续。
本轮仅测试与分析，完整报告和数据在 `build/real-export-20261116/REPORT.zh-CN.md`。

**部署后实片反馈（17:27）。** 用户作业6显示5:07，旧版重复作业5为5:16，实际仅少约9秒、约3%；
单次、跨进程且未重新记录全部设置，不能宣称稳定提升，也不能套用下文18.9%的合成收益。
安装文件与最终0.11构建SHA-256相同；Resolve在17:20重启，17:20:31加载插件，
17:27:02记录完成2608帧。新文件 `SPEKTRA LAB TEST2.mov` 的视频packet payload SHA-256
与两份0.10输出相同。现有OFX计时CSV停在16:09，未找到本次导出分段记录，无法判断收益落差的阶段。
不能将这种落差解释为未部署、纯编码瓶颈或某一GPU阶段的既定问题。核查记录见
`build/real-export-20261114/011-user-export-review.md`。下一轮应在真实宿主记录分段并控制首次/重复与缓存条件。

**真实依据。** 0.10 在项目 `SpektraLab_OFX_W1`、时间线 B 的两次真实导出已经完成：
3840×2160、30000/1001 fps、2608帧，QuickTime/H.265 NVIDIA Main、AAC。
首次正式导出约322.468秒（8.088 fps），同进程重复316.389秒（8.243 fps）；第一轮已显示过预览，
不称完全冷启动。Render Cache=None、Optimized Media关闭，两轮正式 full 回调均2608次、completed cache命中0。
插件显式设置是曝光锁定EV0、Halation关闭，不能冒充默认逐帧测光+Halation开启的成绩。
首轮引擎同步调用（含读回）72.784 ms/帧，占插件回调71.12%；显式锁等待近零，max_active=1。
两份文件完整解码通过，视频payload散列相同，项目设置已恢复。完整条件与检查见
`build/real-export-20261114/REPORT.zh-CN.md`，本轮没有把这些旧文件重新导出成0.11成绩。

**改动。** 不改材料、测光或着色器数学，不降低 full 分辨率，不恢复 EnginePool：

- Vulkan 的 RGBA16 输出转换设备缓冲进入原有池；Metal 仍使用持久分配来保留纹理存储。
  设备池返回的容量可大于逻辑图像，读回严格只复制 stride×height×8 字节。
- Vulkan CPU 结果存储仅在 `spk_result_free` 后复用。每个引擎最多缓存2块已释放存储，
  合计payload不超过256 MiB；调用方仍持有的结果独立有效，可存活至 engine/VkDevice 销毁之后。
  调用方持有的结果不计入这256 MiB上限。新增CPU池计数与字节数，不混入既有GPU总账本。
- 新增默认关闭的 `SPEKTRAFILM_VULKAN_PROFILE_LOG=<全新.csv>`：分别记录CPU命令录制、
  提交、等待、GPU时间戳区间及CPU上传/读回复制。GPU区间包含所提交命令的执行，并非纯着色器算术。
  **CPU等待与GPU时间重叠，不能相加。** `frame` 是 `Gpu.begin_frame()` 标记，不是视频帧号。
  `engine/tools/analyze_vulkan_profile.py` 按操作/内核汇总。逐提交查询和flush会干扰计时，
  只用于短段诊断；正式端到端对比应关闭此日志，仅保留OFX回调日志。
  多引擎共享CSV已验证只有一个表头；修复了append流初始位置导致的重复表头，新增回归先红后绿。
- 诊断显示，小型IIR dispatch存在GPU区间很短、CPU同步等待较长的情况；不能因此声称GPU算力已满。
  下一轮可评估内部命令合并与减少逐节点等待，须先处理资源生命周期和同步依赖，不能直接删除等待。

**同一二进制交替 A/B。** RTX 5070 Laptop GPU，3840×2160合成输入，匹配本次真实测试的
Portra400/Endura、锁定EV0、Halation关闭，grain/glare关闭。每个进程12帧，丢弃前3帧，
取后9帧bridge中位数；CPU/GPU细分日志均关闭。A恢复两处逐帧分配，B开启两处结果存储复用：

| 合成 bridge 耗时（ms） | 第1轮 | 第2轮 | 第3轮 | 三轮中位数 |
|---|---:|---:|---:|---:|
| A：两处结果存储复用关闭 | 94.46 | 92.26 | 91.86 | 92.26 |
| B：两处结果存储复用开启（0.11默认） | 75.93 | 74.84 | 74.51 | 74.84 |

该项约降低18.9%，所有帧输出散列均为 `13022896127009479905`。
**这不是Resolve导出加速比**：不含宿主fetch、float输入/输出转换、CST、编码或磁盘，
也没有据此推算新版实片导出时长。原始记录 `build/result-pool-ab-{0,1}-{1,2,3}.txt`。
带细分日志的独立诊断中，CPU读回复制中位数17.331→3.735 ms，GPU读回区间仍约2.5 ms；
因此结果分配/页面成本值得优化，不能把整个读回wall time都算作GPU传输。

复现实验：设置 `SPEKTRALAB_PROBE_MATCH_RESOLVE=1`，运行
`spektralab_ofx_performance.exe <resources> 3840 2160`。
同时将 `SPEKTRAFILM_VULKAN_HOST_RESULT_POOL` 与 `SPEKTRAFILM_VULKAN_RESULT_SCRATCH_POOL`
设为0或1；两者默认开启，仅用于同版本诊断比较。详见 `engine/WINDOWS.md` 与 API-SPEC §19。

**验收。** Release引擎/插件构建、0.11 DLL加载、43组OFX回归（使用bundle内资源）、
8种CPU输出布局、7个Vulkan gate、5个OFX日志统计测试和新GPU统计工具检查均通过。
结果所有权回归覆盖过量容量、仍持有结果不被覆盖、已释放槽复用、引擎销毁后有效；
容量旧行为已复现失败，修复后通过。2400次换帧中CPU结果分配次数2→2，GPU账本
1,676,748→1,676,748字节；它们不代表Resolve进程总内存或VRAM峰值。
本机缺失外部Python/Metal参考checkout，未声称通过外部oracle parity。

**交付状态。** 已构建 `build/bundle/SpektraLab.ofx.bundle`（0.11），SHA-256
`3CC88B6C03A3B5F3241EF88511EFD7A33AC7A3623DD0A8472BA30F4653C0395F`。
构建交付时系统安装版为0.10；此后用户已部署0.11并完成上述实片测试。部署命令留作后续使用：

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "D:\project\SpektraLab-main\ofx\deploy.ps1"
```

随后从启用新OFX计时日志的同一PowerShell启动Resolve，核验加载版本后，
保留同一时间线/控件/编码/缓存设置，用独立文件名复测首次与重复导出。
新版真实导出、预览压力和0.10控件宿主交互仍未因此获得验收。

### W2.6 — 镜头控制与接线提示（2026-11-14，0.10）

- 新增 Meter Current Frame and Lock 按钮、Use Locked Exposure 和非动画的 Locked Meter EV。
  用户点击时同步取当前帧、独立 session 调用 `spk_solve(exposure)`，成功后以一个 Undo 编辑块
  保存数值和开关。失败保留已有锁定值。不是“下一次 render 抢到哪帧就锁哪帧”。
- 原生 wire 新增 `auto_exposure_locked` / `auto_exposure_locked_ev`（API-SPEC §18）：
  在原自动曝光阶段注入保存值，跳过逐帧测光；Camera EV 保持原有独立阶段。
  **不能用保存 EV 加到手动 Camera EV 代替**：该方案在参考帧精确回归中失败，现已改为原阶段注入。
  OFX lock 优先于原 Auto Exposure 开关，取消 lock 后恢复该开关的行为。默认未锁，画面不变。
- Y/M Filter 各 -1…1，`filter_shift_scale=40`，对应 ±40 CC。0 为原中性滤色。
  正 Y 印相偏蓝、正 M 印相偏绿，负方向分别偏暖/洋红。两项 PRINT-only，负片缓存复用。
- Halation 保留总开关，新增 Halo Area/Range 0…4（默认1）、Highlight Boost 0…8 EV（默认0）、
  Emulsion Scatter Amount 0…1（默认1）。面积倍率同时改变能量/范围，不冒充独立半径；
  高光增强可能改变核心，不冒充透明度。OFX 关闭 Halation 时也下发 boost=0，保留 UI 数值。
- 面板增加只读接线指南和 Check Input / CST Guide 按钮。检查 float RGBA、非空和81点有限值抽样，
  显示当前线性合同；无法从像素验证真实 gamma/gamut 或检查 CST 节点，不能声称自动识别。
- 说明与手动 YRGB / DWG-Intermediate RCM / ACEScct 流程：`docs/OFX-CONTROLS.zh-CN.md`。
- `parity_schema.py` 同步固定两个 native extension 的字段、路径、类型、默认、顺序和范围。
  新 C ABI 回归覆盖 lock 参数换帧/live/full 保持与 unlock；外部 Python oracle 当前不可用。
- 本地检查：OFX controls probe（最终43组）、CPU 输出8布局、0.10 DLL 加载、Vulkan smoke、
  2400 帧 replace 和5个日志统计测试。锁定参考帧 bit-exact；滤色/halation 与 fresh session 对照。
  宿主按钮调用、Undo/Redo、项目保存重开、RCM/ACES 实片数值容差仍需 Resolve 实测。

本轮不自动部署；构建 bundle 位于 `ofx/build/bundle/SpektraLab.ofx.bundle`。
管理员部署命令（兼容上次未签名脚本的执行策略问题）见新控制说明文档。

### W2.5 — 预览输出减量与 Vulkan 提交资源复用（2026-11-13，0.9）

本轮实测 GPU 是 **NVIDIA GeForce RTX 5070 Laptop GPU**，不是下文历史记录中的 RTX 5070 Ti。
只比较本轮同一二进制交替 A/B，不跨机器推导加速比；存在运行波动，没有宣称专用空闲基准环境。

- 小于等于 4096 字节的 inline 参数改用按绑定位置复用的 host-visible storage buffer，
  保持原始字节与显式 host→compute 同步；大参数保留原上传路径。每个槽位容量至多 4096 字节，
  当前内核最多 8 个绑定。该小容量分配与 staging 一样不计入既有 compute-pool 账本。
- 同步提交仍完整等待 GPU；复用 command buffer 和每个 compute pipeline 的 descriptor pool/set，
  不改变逐节点生命周期、数学、材料、测光或 full 分辨率，也不引入并行帧。
- `Renderer::render_view` 的两个 tier 均返回原生大小的 engine-owned +1 result；
  `render_cached` 继续提供兼容的宿主尺寸 vector。OFX 走融合双线性放大→原有 RGB16 舍入→float
  输出，逐像素保留宿主 alpha，不再分配宿主尺寸 RGBA16 预览中间图。
- 5.1K 省掉一份 110,592,000 字节（约 105.5 MiB）的预览中间图及其写入/再次读取；
  输入翻转、散列、上传与独立 1600 测光仍然存在。尚未接入宿主缩放或 GPU 互操作。
- 新增 v2 CSV：run/instance、callback 起止时间、两层锁等待、fetch、interactive/draft/sequential、
  renderScale、engine 实际尺寸；同路径已有旧 header 时写入 `<原路径>.v2.csv`，不污染旧 CSV。
- 新增 `tools/analyze_timing.py`，按 run/instance 合并回调区间、统计重叠和宿主质量标志。
  **占用时间不是 T_other**；有重叠时不能从导出时间减去回调耗时之和。
- 普通播放是否走 live 仍待真机日志证明。本轮保留原质量选择规则，避免错误地把后台缓存或最终
  导出当预览；EnginePool 继续暂停。
- 修复旧的同尺寸换帧分支漏应用参数 delta：同一回调同时改变 time/内容与 film/曝光/工作空间等
  设置时，必须在渲染新帧前下发实际变化字段。新回归已在旧行为失败、修复后与 fresh session
  逐字节一致；OFX 回归增至 **31 组**。此前性能探针里“换帧时切手动”的标签可能与实际设置不符，
  不再用那部分旧数据判断手动模式收益。本轮固定自动设置的 steady A/B 不受此问题影响。

**可复核性能。** `spektralab_ofx_performance` 新增 full/live 各丢弃两个预热帧、取随后七帧中位数。
三次进程运行交替关闭/开启两个 Vulkan 优化；输入固定为 5120×2700 合成图，自动曝光、halation 开启，
grain/glare 关闭。每帧 full 散列保持 `2784502321175236850`，融合预览与旧两步输出逐元素相同。

| 同一协议（ms） | A/B 第 1 轮 | 第 2 轮 | 第 3 轮 | 三轮中位数 |
|---|---:|---:|---:|---:|
| 旧 Vulkan：full bridge+float 输出 | 235.93 | 228.55 | 223.65 | 228.55 |
| 新 Vulkan：full bridge+float 输出 | 217.08 | 217.72 | 227.10 | 217.72 |
| 新 Vulkan：live bridge+融合输出 | 78.62 | 78.24 | 79.54 | 78.62 |
| 同轮新 Vulkan：旧预览放大+输出阶段 | 97.88 | 99.26 | 104.29 | 99.26 |
| 同轮新 Vulkan：融合预览输出阶段 | 13.42 | 12.11 | 12.34 | 12.34 |

full 的该项约降低 4.7%，预览输出阶段约降低 87.6%。**full/live 的 bridge+输出均未计入输入准备、
Resolve fetch/色彩转换/编码/磁盘，不是导出成绩或实时播放承诺。** 仍未验收 300 秒目标。
原始记录：`build/perf-dispatch-{0,1}-{1,2,3}.txt`；不要把前一次仅测 inline 的单帧波动当结论。
参数修复后另跑一次 sanity（`build/perf-final-sanity.txt`）：full 237.37 ms、live 78.53 ms；
full 的波动说明三轮 A/B 的约 4.7% 不是稳定的导出加速承诺，预览输出减量的证据更强。

**A/B 开关（仅诊断）。** engine 创建时读取：
`SPEKTRAFILM_VULKAN_INLINE_HOST=0` 恢复小参数 staging 上传；
`SPEKTRAFILM_VULKAN_REUSE_DISPATCH=0` 恢复每次分配提交资源。默认均开启。
两项一起关闭用于与旧执行方式对照；原来的可选 GPU 翻转仍默认关闭。

**验收入口。** `spektralab_ofx_output_probe` 不需要 GPU，覆盖 8 种布局的 RGB/alpha 精确对照，
包括奇数、单行/列、带 padding 和翻转行指针。`spektralab_ofx_probe` 现在 31 组，原生 preview
回归已在旧路径显示红，再在新路径显示绿。`spk_vulkan_smoke` 新增 7 个小参数 grow/fallback/shrink
精确案例。另跑 Vulkan transfer/pointwise/resample/geometry/lut_di/grain、2400 帧 replace、
`python ofx/tools/load_probe.py`（0.9）。本机没有 Python/Metal 参考 checkout，不能声称完成外部 oracle parity。

真实诊断使用新的 CSV 文件名，从同一 PowerShell 启动 Resolve 后操作播放/调参/导出：

```powershell
$env:SPEKTRALAB_OFX_TIMING_LOG = "$PWD/ofx/build/resolve-timing-v2.csv"
# 从本窗口启动 Resolve，采集真实回调后：
python ofx/tools/analyze_timing.py ofx/build/resolve-timing-v2.csv
```

`spektralab_ofx_timing_probe` 只生成合成回调用于核验 CSV writer；其数据不能冒充 Resolve 并发证据。
脚本回归：`python -m unittest discover -s ofx/tools -p test_analyze_timing.py -v`。

**本轮最终状态。** Release 构建、31 组 OFX、8 种输出布局、7 个 Vulkan 可执行 gate、
2400 帧 replace、0.9 加载、5 个日志统计测试及 CSV writer/旧 header sidecar 检查均通过。
2400 帧引擎账本 1,676,748→1,676,748 字节；该账本不含独立 staging/小参数分配，
不能当作 Resolve 的真实 VRAM 峰值。未跑缺失参考 checkout 的外部 parity。

已尝试部署，但 `deploy.ps1` 的 Windows Administrator 检查失败，**系统安装版仍为 0.8**。
原 bundle 已备份至 `ofx/build/deployment-backup-before-0.9`；待管理员 PowerShell 运行：

```powershell
& "D:\project\SpektraLab-main\ofx\deploy.ps1"
python "D:\project\SpektraLab-main\ofx\tools\load_probe.py" --bundle "C:\Program Files\Common Files\OFX\Plugins\SpektraLab.ofx.bundle"
```

### W1 — 骨架（本周）
- [x] OFX 1.4 插件骨架：Resolve Studio 21 已发现插件并成功应用到调色节点
- [x] 固定参数渲染一帧：Portra 400 → Endura 配对，CPU 缓冲路径
- [x] 引擎 MSVC 构建打通（本机）
- 独立探针：64×40 合成帧已出图，两次独立渲染逐字节一致；OFX 导出符号、
  `OfxImageEffectPluginAPI v1`、插件 ID `com.spektralab.ofx.film` 和版本 0.1 已核验
- Resolve 真机（2026-11-08）：独立 `SpektraLab_OFX_W1` 项目、1280×720 合成色卡、
  五秒时间线；节点画面方向正确、非黑帧、无报错或崩溃，截图见 `ofx/build/resolve_w1_render.png`
- 验收：节点出画面已通过；Resolve 输出与引擎直出的数值容差对比仍待完成

### W2 — 参数面与缓存
- [x] 最小参数集：16 个胶片、8 个相纸、相机曝光补偿、print 曝光、halation 开关；
  默认 Portra 400 → Portra Endura，插件版本 0.2，grain/glare 固定关闭
- [x] 每个 OFX effect 持有独立 session；按时间、宽高和输入内容 FNV-1a hash 决定重开，
  只下发实际变化字段，print 调整走 `spk_reprint`
- [x] 独立探针 14 组检查通过：print 连续调整命中负片缓存，无变化重印逐字节一致，
  缓存重印与新建 session 完整渲染逐字节一致，shoot/输入/时间失效路径正确，
  全部 16+8 个 stock 均被引擎接受，W2 默认输出与 W1 逐字节一致
- 64×40 小帧诊断：完整渲染 23.29 ms、缓存重印 4.60 ms；不作为交互性能验收
- [x] 0.2 已部署，Resolve 控件与色彩流程交由 LeoZ 真机调试；agent 未宣称完成全部真机验收

### W2.1 — 交互预览与最终输出分路
- [x] `interactiveRenderStatus || renderQualityDraft` 走 `live`，长边 960 px，双线性放大回 OFX
  画布；非交互最终渲染走原分辨率 `full`，插件版本 0.3，Windows 加载检查通过
- [x] live/full 在同一 session 内使用各自 tier 负片缓存，切档不重开 session，也不互相污染
- [x] 独立探针 19 组检查通过，覆盖 W2 全部回归、预览放大、切档、两档重复渲染确定性、
  同帧预热新 session 对照和全部 16+8 stock
- 1920×1080 预热新 session 诊断：live 960×540 为 130.03 ms，full 为 149.90 ms；
  仅引擎耗时约降低 13%，不含 OFX 拷贝与放大，不能宣称实时播放或 Resolve 性能验收通过
- [x] 0.3 已部署并实测；LeoZ 反馈 Rec.709 下出现严重色块，回放仍然卡顿，因此 0.3 不记为性能验收通过

### W2.2 — Rec.2020 工作空间与预览链路修整（0.4）
- [x] 新增 `Working Color Space`：默认 `Rec.2020 (Linear)`，输入/输出同时映射引擎的
  `ITU-R BT.2020`，两个 CCTF 标志均为 `false`；保留 `Rec.709 / sRGB (Linear, legacy)`，
  显式 sRGB 的 W1 包装仍逐字节等于旧基线
- [x] 空间切换只下发实际变化的 `input_color_space` / `output_color_space`，正确使 SHOOT 失效；
  Rec.2020 重印与 fresh full 逐字节一致，且输出与 sRGB 不同
- [x] 输入 hash 改为 64 位字混合；预览双线性放大预计算横纵坐标和权重，内层只用 float；
  每个 tier 最多保留一个已完成 OFX 尺寸结果，完全相同的宿主重复请求不再重印
- [x] 独立探针 20 组通过，覆盖 W2/W2.1 回归、全部 16+8 stock、空间切换、缓存隔离、
  确定性和 Windows 0.4 加载
- 800 px 实验没有速度收益，已恢复 960 px，避免无收益地损失预览清晰度
- 1920×1080 预热新 session 最新诊断：live 960×540 引擎 134.35 ms、open 28.20 ms、
  hash 5.85 ms、放大 13.68 ms、桥接总计 183.14 ms；full 桥接总计 198.62 ms；
  完全相同的重复 full 请求为 12.16 ms。不含 OFX float 输入/输出转换，不能宣称实时播放
- [x] 0.4 已经 LeoZ 在 Resolve 套入实片，反馈“没有大问题”；Resolve 输出与引擎直出的数值
  容差验收仍列入 W3，不能由主观观感替代
- [ ] 首次顺序播放使用 Node Cache/预渲染验收流畅度；最终交付仍走 full，不用近似模型或关闭
  halation 伪装性能提升

### W2.3 — 完整渲染性能定位与等价优化（0.5）
- [x] 新增独立性能探针与可选的分阶段计时；实测 1080p 自动曝光的 CPU 统计约 119 ms，
  其中整图 median 排序约 75 ms，1600 px 下采样本身不足 2 ms，不能把瓶颈误归为缩放
- [x] 中位数改为 `nth_element` 顺序统计选择；四种测光意图与 legacy center-weighted
  共享完全相同的高斯权重。1080p 默认自动曝光输出散列与优化前一致
- [x] `auto_exposure=false` 时不再计算最终不会使用的七种测光结果；OFX 新增
  `Auto Exposure`，默认仍为 true，Camera EV 在两种模式下都有效，不静默改变旧项目画面
- [x] 输入内容散列改为四路独立 64 位混合，5.1K 的该项耗时由约 31–38 ms 降至约 11–15 ms；
  散列只作为进程内内容键，不是跨版本持久化格式
- [x] 独立探针 23 组通过，覆盖此前 20 组及自动/手动切换、fresh full 对照；Windows 0.5
  加载检查通过。默认自动曝光、手动曝光及缓存重印的重复渲染均保持确定性
- 同一台机器的 5120×2700 暖机新帧桥接基准：优化前自动曝光约 477 ms、手动约 451 ms；
  0.5 自动约 356 ms、手动约 295–302 ms。1080p 自动约 204–208 ms 降至约 131 ms，
  手动约 85–91 ms 降至约 80–82 ms。均为合成帧、未含 OFX float 输入/输出转换和 H.265 编码，
  不得直接换算成 Resolve 的交付时长或宣称实时播放
- [ ] 部署 0.5，使用 LeoZ 的同一段 35 秒实片做 A/B；分别记录自动/手动曝光的总导出时长、
  回放与画面差异。手动模式改变自动场景放置，必须检查曝光观感，不只是检查像素确定性

### W3 — 输入契约与管线验收（核心必须补）
- [ ] 固定并书面验证接入位（RCM/ACES 之后，timeline-referred 线性域）；0.4 已提供
  Rec.2020 Linear 接线，但不同色彩管理配置的一致性尚未完成真机验收
- [x] 32-bit float OFX 输入/输出，引擎结果 RGBA16 线性读回；grain/glare 固定关闭
- [ ] Resolve 输出与引擎直出的数值容差对照，覆盖 Rec.2020 接线、输出变换和 RGBA16 量化
- [ ] 同一 35 秒实片的最终导出性能验收，以及首次顺序播放的 Node Cache/预渲染验收
- [ ] 1080p、4K、5.1K 多分辨率回归；full 始终保持原分辨率，不用近似测光或关闭 halation
  冒充优化

### W4 — 打包与回归（核心必须补）
- [ ] 干净机器/干净目录部署回归（拷入 `C:\Program Files\Common Files\OFX\Plugins`），确认
  bundle 内资源完整、版本正确、Resolve 重启后可加载
- [ ] 插件控件、缓存失效、色彩配置、多分辨率与最终导出联合回归
- [ ] +1 周缓冲给 Resolve 联调怪癖

### W2.4–W2.6 — 固定成本＋多帧并行联合路线

**目标与口径。** 按 5.1K、60 fps、40 秒计算，共 2400 帧；冷导出少于 300 秒意味着
每帧全部成本少于 125 ms。先测出 Resolve 输入/输出转换与编码成本 `T_other`，插件的吞吐
预算是 `125 - T_other`，不能把未知编码成本当成零。默认自动曝光也必须达标，不能只靠
手动曝光绕过测光。所有 full 优化保持原分辨率、halation 和材料模型，不降低测光精度。

**联合而不是大爆炸。** 先在单 worker 内完成输入替换与缓冲复用，证明像素等价和显存稳定；
再复制这套已验证的执行单元做双路并行。固定成本越低，达到同样吞吐需要的 worker 越少。

#### P0 — 真实链路计时与两个可行性探针
- [ ] OFX 适配层分别记录输入翻转、hash、open/replace、引擎、读回/复制、float 输出和回调
  总耗时；同一段 5.1K 实片记录 Resolve 总导出与编码设置，得到真实的 `T_other`
- [ ] **引擎并行探针**：两个独立 engine、两个线程渲染不同合成帧，测相对单路的吞吐和
  `spk_memory_report`；若双路不足 1.6 倍，先查 GPU 饱和/内存带宽，不继续加 worker
- [ ] **Resolve 并发探针**：记录 render 回调线程、time、进入/离开时间，确认开启 host frame
  threading 后确有不同帧重叠。若宿主始终同步逐帧调用，worker 池对该导出路径无效，停止
  这条集成路线，改评 GPU 互操作或内部时间管线的可行性；同步回调绝不能返回未完成图像

**P0 独立探针实测（2026-11-09，RTX 5070 Ti，合成帧，暖机不计入）。** 23 组既有像素／缓存回归及 Windows 0.5 加载检查通过。单路与双路逐帧输出散列全部一致，未见 Vulkan 设备错误或内存审计异常；吞吐计时包含逐帧 RGBA16 输出散列，不等同于 OFX 桥接耗时。

| 分辨率／曝光 | 单路总吞吐 | 双路总吞吐 | 双路加速 | 单路 open + render 均值 | 双路 open + render 均值（每 worker） | 双路引擎池合计 |
|---|---:|---:|---:|---:|---:|---:|
| 1920×1080，自动 | 139.97 ms/帧 | 104.30 ms/帧 | **1.342×** | 27.63 + 88.19 ms | 31.19 + 120.91 ms | 416 MB |
| 5120×2700，自动 | 371.44 ms/帧 | 281.41 ms/帧 | **1.320×** | 53.62 + 244.52 ms | 74.82 + 379.92 ms | 2.765 GB |
| 5120×2700，手动 | 308.69 ms/帧 | 242.92 ms/帧 | **1.271×** | 51.19 + 186.31 ms | 71.42 + 312.26 ms | 2.211 GB |

当前双路扩展效率**没有达到 1.6× 门槛，因此不进入 P3/P4，也不试第三路**。双路 render 明显变慢，且关闭自动曝光没有改善扩展效率，说明争用不只是测光 CPU 成本；本机 `nvidia-smi` 的 NVML 初始化失败，尚无可靠的 GPU 利用率采样，不能把原因武断定为 GPU 饱和。先执行 P1/P2 降低每帧固定成本，再用同一探针复测；Resolve 回调是否重叠仍须部署计时诊断版取得 CSV 后判定。

#### P1 — `spk_replace_frame`：保留设置，只替换输入
- [x] 新增显式 C ABI（初版只处理同尺寸帧；尺寸变化继续走 `spk_open`）：
  `spk_status spk_replace_frame(spk_session*, const spk_image*, char** out_json)`
- [x] 保留 film/print stock、已构建 pipeline、setup cache、工作空间和用户参数；上传新 source，
  使 meter、各 tier 的 image/negative 和 completed result 全部失效。旧帧负片不得进入新帧
- [x] 同尺寸复用 source/staging/frame arena 的容量；调用方像素仍只借用本次调用，返回后即可
  释放。已经返回的旧 `spk_result` 保持独立生命周期，不能被下一帧覆盖
- [x] 同步更新 `API-SPEC-callable-render-service.md` 和 C ABI 测试。A/B/A 输入、auto on/off、
  print reprint、参数保持、live/full、旧 result 存活和错误路径均与 fresh open 逐字节对照
- [x] 验收重点不是“省掉全部 open”：上传新帧仍是必要成本。记录 replace 的实际净收益，
  同尺寸连续 2400 帧无增长、无旧帧残留才通过

**P1 验收（2026-11-10）。** `spk_replace_frame_test` 全部通过，含 RGB/RGBA 输入、拒绝尺寸变化后旧帧可重印、旧 result 在替换及 session 销毁后仍逐字节不变。64×40 连续 2400 次替换／full 渲染后，引擎报告总量 1,676,784 → 1,676,784 字节。OFX 23 组回归及 0.6 Windows 加载检查通过。5.1K 自动曝光替换的 open 约 23–27 ms，低于此前新开会话的约 54 ms；没有省掉必要的新帧上传。

#### P2 — 单 worker 的 CPU 数据面减量
- [x] OFX 输入 vector 保留容量，避免每帧重新分配 5.1K RGBA32F 缓冲
- [x] 输入翻转时对刚复制的每行计算散列，再按 top-down 行序混合；桥接接受预计算散列，
  不再重复扫描整帧。散列算术仍在输入准备内，不伪称该成本消失
- [x] 评估上传时 GPU 翻转：新增 bottom-up C ABI 与逐像素对照，OFX 可直传连续缓冲；
  因实测无净收益，默认仍走保留容量的 CPU 翻转，GPU 路径仅以环境变量开放 A/B
- [x] completed cache 由拷贝改为移动，插件就地消费；OFX alpha 仍沿用输入，相同请求不再复制
  一份 RGBA16
- [x] full 保留引擎 `spk_result` 的 +1 句柄，插件通过 `RenderView` 按实际 row stride 直读；
  旧 probe 的连续 vector 只按需物化。新渲染直读、缓存直读及旧接口逐像素对照均通过，
  25 组回归通过
- [x] 自动曝光的 intents/median/legacy 统计在样本读回后以固定四项任务并行；每项内部算术
  与求和顺序不变，不在 worker 内使用无上限嵌套并行循环
- [x] 按测光样本尺寸缓存高斯中心权重；同尺寸视频帧不再重复生成，尺寸或 geometry 变化时
  重新计算，权重数值和统计计算顺序不变
- [x] 复用测光 RGB 读回、Y 样本、intents 的 floor/order-statistic 缓冲及 median 选择缓冲；
  四个统计任务各自持有独立的可变 scratch，每帧完整覆盖，计算与求和顺序不变
- [x] OFX 输入行指针在宿主回调线程解析，翻转＋散列按 disjoint 行段固定最多八任务并行；
  小图保持串行，行散列最终按原 top-down 顺序合并，缓存键格式不变
- [x] 输出 RGBA16→RGBA32F 及原始 alpha 保留按行固定最多八任务并行；输入／输出 OFX 行指针
  均在宿主回调线程解析，支持非连续行布局，逐元素算术不变
- [ ] 工程目标：5.1K 自动曝光的单 worker 全适配层成本压到约 200–220 ms。这是进入双路
  联调的预算目标而非性能承诺；若达不到，双路只作为过渡，三路必须由显存实测决定

**首轮 P2 实测。** 5.1K 自动曝光暖机新帧桥接三轮为 338.92／314.44／303.33 ms，中位 314.44 ms；
0.5 基线约 356 ms，约降低 12%，尚未达到 200–220 ms。引擎结果复制仍约 34–39 ms，是下一项
明确工作。帧替换后的双路探针复测为单路 321.52、双路 271.80 ms/帧，仅 1.183×，仍不进入 P3/P4；
每个活跃 worker 的引擎池＋source＋negative 合计 1,714,835,228 字节，双路约 3.43 GB。一次单路
open 异常升至 1535 ms 的离群运行不用于加速比结论，复测已排除该数字，但记录其存在。

**full 直读复测。** 0.6 当前版本的 5.1K 自动曝光暖机新帧桥接三轮为 261.86／266.70／263.04 ms，
中位 263.04 ms，比首轮 P2 中位再降低约 51 ms；`result_copy_ms` 三轮均为 0，输出散列与旧路径
一致。尚未达到 200–220 ms，也仍未计入 Resolve 的 float 输入翻转与输出转换。下一项是合并输入
翻转和内容散列的重复整帧扫描，不能把 263 ms 当成端到端 263 ms/帧。

**输入翻转＋逐行散列复测。** 预计算散列与默认路径的像素、同 time 命中、单像素修改失效及
A/B/A 均已通过，OFX 回归增至 28 组；0.6 Windows 加载和连续 2400 次 replace／full 的内存稳定
性复核通过。5.1K 自动曝光的 adapter 风格探针真实执行 bottom-up 输入翻转、复用 scratch 和逐行
散列：第二个暖机帧的 `prepare + bridge` 三轮为 281.83／281.72／287.97 ms，中位 **281.83 ms**；
其中 prepare 六轮中位约 **29.93 ms**，桥接第二个暖机帧中位 **251.38 ms**，输出散列保持
`2784502321175236850`。这比 full 直读轮次的桥接中位再少约 11.7 ms，但输入／输出转换与 H.265
编码仍未计入，尚未达到 200–220 ms 全适配层目标，更不能据此推算 Resolve 已达到五分钟。

**自动曝光有限并行。** 0.7 将 intents、center_weighted、average、median 固定为四个并发任务；
每个任务保持原计算与求和顺序。新增 `spk_solve` 重复 20 次及 fresh session 全 JSON 对照，七种
EV 均逐字节一致；28 组 OFX 像素／缓存回归和 2400 帧 replace 稳定性通过。诊断模式下，原 intents
约 20 ms 加 legacy 约 7 ms 的串行段，合并后的 `meter_parallel_stats` 约 19–20 ms，统计段本身
减少约 7 ms；普通三轮 adapter `prepare + bridge` 中位为 286.83 ms，受整帧 GPU 计时波动影响，
不能把统计段的收益直接宣称为端到端收益，200–220 ms 目标仍未达到。

**GPU 翻转实验（0.8）。** `spk_open_bottom_up`／`spk_replace_frame_bottom_up` 和
`spk_take_rgb_bottom_up` 已实现，RGB open、RGBA replace 与 top-down fresh render 逐字节一致；
OFX 桥接 bottom-up 内容键及像素对照加入后共 29 组通过。5.1K 直接输入第二个暖机帧的
`prepare + bridge` 三轮为 277.84／276.20／277.63 ms，中位 **277.63 ms**；同轮 CPU 翻转中位
**268.82 ms**。直接输入 prepare 中位由 29.44 降至 **15.40 ms**，但 render/open 增加抵消了收益，
因此默认不启用。需要真机 A/B 时可设 `SPEKTRALAB_OFX_GPU_FLIP=1`，非连续 OFX 布局始终回退
CPU 翻转；该实验不改变 200–220 ms 目标未达和暂停双路的结论。

**同尺寸测光权重缓存（2026-11-10）。** `measure_meter_evs` 现在只在测光样本尺寸变化时生成
`exposure_center_weights`；后续帧复用同一份权重，几何或尺寸变化会重建，统计算术及求和顺序不变。
当前版本重新通过 29 组 OFX 回归、0.8 加载检查、七种 EV 的重复／fresh 对照、bottom-up 像素对照和
2400 帧内存零增长。诊断模式下首次 `bridge.meter_weights` 为 **6.1121 ms**，暖机后续帧为
**0.0002 ms**。普通模式三轮 CPU 翻转的第二个暖机帧 `prepare + bridge` 为
**279.25／252.98／262.76 ms**，中位 **262.76 ms**；相较上一轮中位 281.83 ms 的差额包含整帧
GPU 波动，不能全部归因于这约 6 ms 的固定成本减量。同轮 GPU 直接输入中位为 255.08 ms，与前轮
快慢关系相反，因此仍不据此改变默认路径。200–220 ms 单 worker 预算及 Resolve 冷导出 300 秒目标
均未验收。

**测光工作缓冲复用（2026-11-10）。** RGB readback、Y、intents 的 floor／排序副本和 median 的选择
副本改为 per-pipeline 保留容量；并行任务使用各自独立的 scratch，每帧完整覆盖，旧数据不会参与计算。
重新通过 29 组 OFX 回归、0.8 加载、七种 EV 重复／fresh 全 JSON 对照、bottom-up 像素对照及
2400 帧 **1,676,784 → 1,676,784 字节**。5.1K CPU 翻转的第二个暖机帧 `prepare + bridge` 三轮为
**254.10／254.90／256.65 ms**，中位 **254.90 ms**，比上一轮中位再低 7.86 ms；同轮 GPU 直接输入
中位 **257.79 ms**，继续默认 CPU 翻转。该收益只是探针固定成本减量，尚未达到 200–220 ms，
也没有把 Resolve 输出转换、编码和真实冷导出时间计入。

**输入翻转＋散列八路并行（2026-11-10）。** 真实 OFX 适配层与性能探针共用 `hash_ofx_rows`；
最多八个任务处理不相交行段，小图串行，最终缓存键仍逐行按原顺序混合。探针额外用旧串行算法逐位
对照新缓存键，并检查 full 输出散列不变。29 组回归、0.8 加载和 2400 帧内存稳定复核通过。
5.1K 第二个暖机帧 prepare 三轮为 **8.26／8.61／7.69 ms**，中位 **8.26 ms**，上一轮为约 29.4 ms；
`prepare + bridge` 为 **248.55／235.88／228.82 ms**，中位 **235.88 ms**，比上一轮中位低 19.02 ms。
同轮 GPU 直接输入中位 **240.69 ms**，默认 CPU 翻转不变。200–220 ms 预算尚未达到；下一项是输出
RGBA16→RGBA32F 与 alpha 保留的并行转换，之后必须通过 Resolve 日志和真实导出验收，不能恢复已被
1.183× 扩展结果否决的 EnginePool。

**输出转换八路并行（2026-11-10）。** 真实 OFX 适配层与探针共用 `convert_ofx_output_rows`；
RGB 仍分别除以 65535.0f，alpha 仍逐像素来自原输入。探针在同轮分别执行并行和旧串行路径，逐元素
`std::equal` 对照全部 RGBA；29 组回归及 0.8 加载通过。5.1K 第二个暖机帧的输出并行耗时为
**11.99／11.91／12.06 ms**，中位 **11.99 ms**；同轮串行为 **27.03／26.95／29.25 ms**，中位
**27.03 ms**。输入 prepare＋bridge＋并行输出的 `adapter_total` 三轮为
**240.76／251.20／254.85 ms**，中位 **251.20 ms**；同轮若使用串行输出则中位合计 **266.24 ms**，
因此直接对照节省 **15.04 ms**。该合计仍未计入 Resolve 图像获取、编码和磁盘，不是端到端导出时间；
200–220 ms 预算和 300 秒目标均未达到。同轮 GPU 直接输入的合计中位 **259.47 ms**，继续默认 CPU。
固定 CPU 数据面减量到此收束，下一步必须由真实 Resolve CSV 判断宿主重叠及剩余 `T_other`。

#### P3 — 独立 EnginePool 与双路离线回归
- [ ] 初版全局最多两个 engine，各自持有独立 Vulkan device/queue、资源、setup cache 和内存
  池；每个 OFX effect 最多两个 session slot。现有 `g_error` 已是 `thread_local`，继续审计
  其余全局状态和 Vulkan 初始化，禁止再回到一个全局渲染 mutex
- [ ] worker lease 用 RAII 管理；一次调用只持有一个 worker，pool/effect 锁只用于分配，不在
  引擎渲染期间持有。错误、取消和析构都必须归还 lease
- [ ] 调度同时支持两种局部性：导出不同 time 可 round-robin 以复用 session 设置；同 time 的
  print 调整优先回到持有该帧 negative 的 slot。live/full 缓存仍彼此隔离
- [ ] 独立探针对 1 路与 2 路的每帧输出做逐字节对照，覆盖乱序 time、重复 time、并发同 time、
  A/B 内容变化、stock 切换、异常后复用和长时间运行。双路吞吐不足 1.6 倍则不进入 Resolve
  联调，先解决争用

#### P4 — Resolve 双路集成
- [ ] P0 证明宿主支持后，再启用 `setHostFrameThreading(true)` 和合适的 render thread safety；
  Renderer、结果缓存和 slot 分配改为并发安全，不能只打开宿主开关
- [ ] 初版最多双 worker，限制待渲染队列，避免 Resolve 一次提交过多帧造成显存堆积；记录
  每 worker 的 engine 内存、进程 RAM、VRAM 峰值、GPU 利用率和每阶段耗时
- [ ] 用唯一帧编号/移动色卡验证没有串帧、重复帧、旧帧或时间线错序；自动/手动输出均与
  单路一致，Resolve 输出继续做数值容差验收
- [ ] 双路插件吞吐目标约 100–110 ms/帧，并给实测的 `T_other` 留余量；显存峰值至少保留
  约 25% 给 Resolve 与编码器，出现内存压力或持续回收则降回单路

#### P5 — 三路决策与最终验收
- [ ] 只有双路画面/稳定性全过、双路扩展效率良好且显存有余量时才试第三路；三路不是默认
  配置，若 GPU 已饱和或 VRAM 超过预算，保留双路并转做 GPU 互操作
- [ ] 同一段 40 秒 5.1K 60 fps 实片，固定素材、节点、输出编码和磁盘，分别报告冷启动与暖机
  三次中位数；最终标准是默认自动曝光端到端少于 300 秒，而不只是 bridge benchmark
- [ ] 连续 2400 帧无显存/内存线性增长、无设备丢失、无错误帧；失败能可见报错并回退单路，
  不能静默降低 full 分辨率、关闭 halation 或改变曝光模型
- [ ] 性能未达标时的下一决策点是 Resolve GPU 缓冲/Vulkan 互操作，而不是继续堆 CPU worker

**立即可用的交付替代。** Render in Place 生成高质量中间母版用于重复交付；它减少重复
计算，不减少第一次渲染成本，因此与上述冷导出优化并行保留。

### 尚未接入 OFX 的高级功能（不是首发验收阻碍）
- Scene Latitude、contrast mask、Cineon DI、片边/日期/overscan、EDR/输出 headroom、更多镜头/
  扫描/几何控制；需逐项设计控件与失效层，不能为了凑功能绕过材料模型
- OFX tiles、multi-resolution、异步渲染、GPU 直接互操作目前均未实现；当前仍是整帧 CPU OFX
  缓冲＋同步 Vulkan。胶片颗粒按产品要求不做，glare 仍固定关闭

## 风险登记

| 风险 | 缓解 |
|---|---|
| MSVC 构建引擎未过验收 | 先试 MSVC；不行则装 MinGW 15.2（需 LeoZ 确认安装） |
| Resolve OFX 怪癖（位深/线程/缓存） | Film-Juicer 参考 + 真机联调，W4 留缓冲 |
| 性能不达标 | 交互热点收敛到 print 侧；必要时上 stripe/重采样降载 |

## 环境基线（2026-11-05 实测）

- VS 2022 Community + CMake 3.31.6 ✓
- DaVinci Resolve 已安装 ✓（OFX 目录：`C:\Program Files\Common Files\OFX\Plugins`）
- OpenFX 1.4 头文件已 vendor 到 `ofx/third_party/openfx`（官方 tag OFX_Release_1_4_TAG）
- Vulkan-Headers v1.4.341.0 已按 pin 克隆到 `build/deps/`；glslang 16.6.0 官方
  release 二进制在 `build/deps/glslang/`（新版叫 `glslang.exe`，cmake 用
  `-DSPEKTRALAB_GLSLANG=` 显式指定）
- **引擎 MSVC 构建已打通**：`build/windows/Release/` 产出 `spektralab_core.lib`、
  `spektralab_engine.lib`、`spk_volk.lib`。修了一处可移植性问题：
  `pipeline.cpp` 缺 `#include <algorithm>`（MinGW 的 libstdc++ 传递包含掩盖了它）
- 渲染回调的引擎接口已确认：`spk_open(engine, spk_image{float32 像素, 行优先})`
  → `spk_render/spk_reprint` → `spk_result.rgba16`（+1 引用，调用方释放）；
  参数下发走 `spk_set_params(session, params_delta_json)`；
  目标空间变换走 `spk_output_transform`
- LibRaw 未构建（OFX 不需要 RAW 解码；`SPEKTRALAB_BUILD_NATIVE_RAW=OFF`）
