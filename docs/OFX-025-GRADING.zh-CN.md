# 0.25 手动曝光与 DWG 接线实测

2026-12-25，Windows，Resolve Studio 21.1.0.17，RTX 5070 Laptop。MCP 在两个独立测试工程的 Fusion 节点中导出 RGB Float ZIP EXR。标准版 0.22 与隔离 ID 0.25 同时加载。没有覆盖系统插件。

| 二进制 | SHA-256 |
|---|---|
| 系统 0.22 | E64ADAADC56F3952E0B301E065D73A974EA49EEDF32B6E2E3586AE673C2FDCB8 |
| Resolve 测试 0.25 | 75605EAB531CCDB1C38764EDD99A70BD50F41671C14EF75DCD7D7647ACEAB9B1 |
| 标准 ID 0.25 | F089FB480F86FDB6A0737DE8E032EE28311EFE509202EC6E87450B3AC20E83B7 |

## 结果

手动 YRGB，Rec.2020 Linear，Portra 400 和 Portra Endura。胶片 EV 为 0，印相曝光 1，滤色归零。960×540 组关闭光晕。每组含灰阶、色块、暗背景灰块、亮背景灰块、整帧灰、银杏首尾及蓝绿合成帧。

| 前置线性曝光 | −1 EV | 0 EV | +1 EV |
|---|---:|---:|---:|
| 0.22 自动，整帧灰输出 Y | 0.17933 | 0.17933 | 0.17933 |
| 0.25 手动，跟随工作空间，输出 Y | 0.06124 | 0.17400 | 0.37403 |

三档合计 24 帧与 0.22 手动浮点输出逐像素相同。固定中心灰块、暗背景改亮背景时，自动模式中心 Y 从 0.62014 变为 0.01521，手动模式从 0.17401 变为 0.17399。空间处理仍可能影响局部亮度。

调色优先关闭扫描端 CAM16。灰阶最高一级的 Y 由约 0.705 变为 0.813。胶片肩部仍有平台。线性后置增益 2 的 RGB 与原输出乘 2 完全相同。前置曝光仍会改变胶片反差。

DWG/Intermediate 使用 [Blackmagic v1.1 定义](https://documents.blackmagicdesign.com/InformationNotes/DaVinci_Resolve_17_Wide_Gamut_Intermediate.pdf)。用 Resolve CST 在 Rec.2020 Linear 和 DWG/Intermediate 间往返，关闭色调映射、色域映射及正反 OOTF。调色优先与直接线性接线相比，三档曝光最大绝对 RGB 差 1.91×10⁻⁶。跟随工作空间时 CAM16 的目标也变，色块最大差约 0.06168。保存重开两条接线共 16 帧逐像素一致。

开启光晕，Pro 400H、Ektar 100、Portra 400 使用 Endura，Vision3 500T 匹配 2383。四组各八帧，传统 16 位手动模式与 0.22 相同，DWG 自动精度与强制浮点相同。另做 3840×2160 三帧原尺寸验证，Portra 400 开光晕，新旧手动模式相同，调色优先两种接线三档曝光最大差 1.49×10⁻⁶。

## RCM 限制

在 Custom RCM v2 工程中，片段、时间线和输出均设 DaVinci WG/Intermediate，输入输出 DRT 为 None，禁用 Fusion 色调映射。18% 灰旁路为 0.33604，Fusion 内增益 2 后为 0.40720，符合线性增益再编码。直接将该 Fusion 信号当作 DI 送入插件，输出绿通道为 0.27831，明显偏离手动工程 DI 参考 0.33256。**此接法不通过**。未确定 Fusion 内部原色。只在节点实际收到 DWG/Intermediate 时直连。调色页、ACES、标准 ID 覆盖旧工程均未实测。

## 复跑

安装 NumPy、OpenEXR 后，在仓库根目录运行 `python ofx/tools/grading_check.py 新目录`，可追加 16:9、960×540 整数倍的 Rec.2020 Linear RGB float32 EXR。生成线性与对应 DI 两套序列。按上表在插件前分别施加线性增益 0.5、1、2，先旁路确认输入，再导出同尺寸浮点 EXR。输出 Y 用 Rec.2020 线性亮度系数计算。实机文件和作业记录留在本机 `ofx/build/grading-1225/renders`，不打包素材。
