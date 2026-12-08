# SpektraLab → DaVinci Resolve：print LUT 导出包

阶段 0 交付物：把引擎内置的 8 张「印相预览 LUT」导出为 Resolve 可直接加载的
`.cube` 文件，外加一张合成演示负片，用于在 Resolve 里验证 LUT 的加载与响应。

## 目录内容

| 文件 | 说明 |
|---|---|
| `cube/*.cube` | 8 张相纸的 33³ LUT（由 `engine/resources/spektrafilm_constants.bin` 逐位导出，回读比对最大偏差 5e-9） |
| `demo_negative_CMY_density.tif` | 512×512 合成演示负片（float32 TIFF，通道 = C/M/Y 密度） |
| `demo_preview_expected.png` | 该负片过 LUT 后的预期效果（Python 三线性参考实现） |
| `demo_scene_reference.png` | 合成时用的虚拟场景（仅供对照，不是引擎渲染） |
| `export_print_luts.py` | 导出脚本，可重复执行 |

## 这张 LUT 的输入 / 输出语义（重要）

- **输入：负片的 CMY 染料密度**，不是普通照片。
  Resolve 节点是 RGB 语义，映射关系为 **R←C 密度、G←M 密度、B←Y 密度**。
  `.cube` 头里的 `DOMAIN_MIN/DOMAIN_MAX` 就是三条密度轴的端点，Resolve
  会据此把输入密度归一化到 [0,1] 再查表（与引擎内核
  `spk_lut3d_trilinear` 的 `(d − lo)·inv_span` 完全一致）。
- **输出：Display P3、已 CCTF 编码**的印相 RGB。
- LUT 覆盖的链路是「已显影负片 → 放大机＋相纸＋扫描」的**逐像素部分**。
  **不含**：glare、contrast mask 等空间效果，也不含 shoot 侧
  （Hanatos、曝光、Scene Latitude、颗粒、halation——这些在负片生成之前）。

## 在 Resolve 里验证（5 分钟）

1. 把 `cube/` 里的 `.cube` 拷进 Resolve 的 LUT 目录：
   项目设置 → 色彩管理 → 「打开 LUT 文件夹」
   （Windows 默认 `C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\LUT\`），
   放好后点「更新列表」。
2. 把 `demo_negative_CMY_density.tif` 导入媒体池，拖上时间线。
3. 在一个节点上应用 LUT（调色页面 → LUT → 对应相纸名）。
4. 结果应与 `demo_preview_expected.png` 一致：天空蓝→暖调渐变、
   8 个色块还原为红/橙/黄/绿/蓝/紫/白/黑，灰阶从黑到白。

## 真实工作流中的位置

真实素材的「负片」必须由引擎生成（`spk_export_di` 的归一化密度接口或
`spk_render_digital_intermediate` 的 Cineon DI），LUT 只是印相段的快速预览。
配对关系见下表——`declared_pairing=true` 是烘焙时声明的正式配对，
换胶片属于误差未同等保证的近似（引擎接口会返回 warning）：

| LUT | 配对胶片 | 正式配对 |
|---|---|---|
| kodak_portra_endura | kodak_portra_400 | ✓ |
| kodak_2383 | kodak_vision3_250d | ✓ |
| fujifilm_crystal_archive_typeii | fujifilm_pro_400h | ✓ |
| 其余 5 张 | （见 `engine/resources/print_luts.json`） | ✗ |

## 已知限制

- 烘焙表在低 M 密度角点带少量负的编码值（色域边缘外推），导出时已钳到 0
  （kodak_portra_endura 有 1056/35937 个角点单元受影响），不影响正常负片区间。
- 若你的主机不支持 `DOMAIN_MIN/MAX`（少数 LUT 工具），需要先把密度按
  轴端点归一化到 [0,1] 再查表。
- 重新分发前请确认引擎 profile / 烘焙资源的许可条款（仓库携带
  CC BY-SA profile 与 GPL 组件文本）。
