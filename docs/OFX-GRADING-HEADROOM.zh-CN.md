# OFX 调色余量：诊断与执行任务

日期：2026-11-17。本文是只读源码诊断；未运行数值探针、未修改渲染代码，也未验证已安装插件与源码是否一致。

执行记录：同日已完成 0.13 的诊断与可选浮点出口，见 [结果、验证与限制](OFX-GRADING-HEADROOM-RESULTS.zh-CN.md)。下文保留原方案的判断边界。

## 目标

让 Resolve 在插件后仍能调整高光、暗部和颜色，减少输出环节的额外信息损失。优先保留现有胶片／相纸材料响应，再评估 DWG / DaVinci Intermediate 工作流。

## 已确认的限制

1. **输出有硬裁切。** `engine/src/shaders/vulkan/spk_to_rgba16.comp` 将 RGB clamp 到 0～1，再量化为 uint16。`engine/src/pipeline/engine.cpp` 的 `render_tier → materialise` 调用它；`engine/include/spektrafilm/spk_engine.h` 的 `spk_result` 提供 `rgba16`。
2. **OFX 转回 float 无法恢复超范围值。** `ofx/src/engine_bridge.cpp` 的 `convert_ofx_output_rows / convert_ofx_output_view` 使用 rgba16，再除以 65535。宿主浮点输出不能消除之前的裁切和量化。
3. **Linear 不代表关闭输出压缩。** `full_params_json` 设置输入／输出同一工作空间（Rec.2020 或 sRGB），关闭 CCTF 编解码，但没有覆盖输出色域压缩。`engine/src/core/params.hpp` 的默认输出为 CAM16-UCS，且启用亮度压缩；`pipeline.cpp` 的 `print_linear → node_gamut_compress` 会使用它。压缩不是硬裁切，具体损失需测量。
4. **内部已有 float 结果。** `render_tier` 在 `run_print_for` 后得到浮点 `Image rgb`，随后才 materialise。这是新增浮点结果接口的候选位置，但不能据此断言上游已经保留全部细节。

## 不能直接下的结论

- 尚未测得当前实片有多少像素在输出前超范围，也未定位高光／暗部细节首次丢失的位置。
- 胶片曲线肩部／趾部、相纸响应可能已把细节强烈压缩；浮点输出不能恢复已经消失的信息。
- `node_bw_correction` 有亮度 clamp，但受 `bw_active_` 等条件限制，不应当作当前彩色路径的已证实原因。
- LUT 的边界 clamp 需确认实际调用路径和定义域；不能因发现 clamp 就直接删除。
- DWG 是色域，DaVinci Intermediate 是传递函数。Rec.2020 / Linear 浮点本身也能承载超白数据；换工作空间不会自动找回已裁掉的信息。

## 执行顺序

### 1. 先定位损失

- 阅读当前 AGENTS.md、API 合同和最新 OFX 记录，以当前实现为准。曝光锁定、印相滤色和 halation 参数已经存在，不要重复实现。
- 固定 Portra 400 + Portra Endura，手动曝光、关闭 grain/glare，固定其他设置。使用跨曝光中灰阶梯、近黑渐变、彩色高亮和一张实片；合成输入必须包含大于 1 的有限值。
- 在输入、负片、印相扫描 XYZ、输出色域压缩前后、materialise 前、OFX 输出分别记录 min/max、非有限值、超范围比例，以及相邻曝光阶梯是否仍可区分。密度／XYZ／RGB 各阶段单位不同，不能直接拿绝对数值比较。
- 区分“硬裁切”“强压缩”“材料响应趋于饱和”“量化”。做 CAM16 默认、仅关闭亮度压缩、关闭输出压缩的诊断 A/B；不要直接改全局默认。
- 先给出数据，指出信息第一次失去区分度的阶段，再开展对应修复。

### 2. 优先实现可选浮点输出

- 若确认输出裁切有实际影响，新增 OFX 可用的 float32 结果路径，绕过 RGBA16。正常范围外的有限 RGB 值不要无条件 clamp；负值、非有限值的处理明确写入合同。
- 保留现有 RGBA16 API 和默认行为，避免影响桌面显示与既有客户端；新增接口同步更新 `API-SPEC-callable-render-service.md`，定义结果所有权、释放、行布局、色彩空间及编码。
- 复用现有负片／tier 缓存；覆盖预览缩放、full、alpha、bottom-up、结果寿命、参数变化和缓存失效。新增输出选项需进入参数比较及缓存键。
- 输出压缩策略独立于像素格式设计。仅改 float 不保证解决上游压缩；不能暗中改变旧工程观感。

### 3. 再评估 DWG / Intermediate 与中间片

- 首轮允许继续 Rec.2020 / Linear，先证明数值余量确实保留。
- DWG / Intermediate 作为后续可选输入／输出方案，输入输出分别明确；采用官方矩阵、白点和编码，确保 CST 或色彩管理不重复变换。
- 引擎已有 `io.digital_intermediate`、`node_digital_intermediate` 和相关 C ABI，使用 Cineon 风格编码；它不是 DaVinci Intermediate。若接入，必须明确色彩语义、解码和印相去向，不可直接按 DWG/Intermediate 解读。
- “完整印相成片”与“负片中间片”是不同观感及工作流，分开评估，不作为同一次小改动捆绑实现。

## 验收与边界

- 新浮点出口：独立注入负值、近黑、0～1、大于 1 的样本，证明原数值可通过接口；再用完整管线阶梯证明实际改善。不能只靠一张看起来正常的照片验收。
- 对比 materialise 前与 OFX 后的浮点数值；在 Resolve 插件后降曝光／提暗部检查细节，并排除后续 CST、显示变换或编码器造成的裁切。
- 显示映射一致时，旧路径与新路径普通范围应在约定容差内匹配；上游策略有意变化的差异单独解释。
- 跑受影响的 OFX/Vulkan 回归及可用的引擎 parity；外部参考缺失则明确未跑。记录同素材 4K 预览／导出耗时与内存，防止新增读回抵消此前优化。
- 不改测量型胶片／相纸数据，不全局删除 clamp，不靠拉平材料曲线制造宽容度。EDR/headroom 也不能当作真实细节恢复的证明。

最终交付：损失定位数据、最小实现、回归结果、Resolve 接线说明，以及仍无法恢复的信息边界。先完成诊断与浮点出口；DWG/Intermediate 和中间片按诊断结果安排后续。
