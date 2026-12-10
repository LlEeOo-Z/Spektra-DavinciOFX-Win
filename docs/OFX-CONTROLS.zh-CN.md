# OFX 控件与 CST 接线

## 镜头曝光锁定

停在镜头中具有代表性的一帧，点击 **Meter Current Frame and Lock**。
插件测量输入帧，把 EV 和 **Use Locked Exposure** 写进项目参数，并作为一次 Undo 操作提交。
之后跳帧、播放或导出都在原有自动曝光阶段应用此 EV，不再逐帧测光。
Camera EV 仍是独立调整；关闭 Use Locked Exposure 后恢复 Auto Exposure 开关决定的行为。
重新点击按钮会重新测量，失败不会覆盖已有锁定值。Locked Meter EV 也可手动修改。

每个镜头使用独立的插件实例。锁定值不是对素材或时间线自动识别的“镜头范围”。
更换源素材、上游曝光或 CST 后重新测光。锁定不会修改胶片曲线或相纸响应。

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

插件只接受并返回所选工作原色下的 **scene-linear float RGBA**，没有内置 log 解码或显示变换。

### 手动 DaVinci YRGB

```text
素材真实原色 / gamma
→ CST：真实输入 → Rec.2020 / Linear
→ SpektraLab：Rec.2020 (Linear)
→ CST：Rec.2020 / Linear → 时间线或交付空间
```

输入变换应保留场景高光；不要在插件之前为了显示而压缩高光。是否启用 tone/gamut mapping
需按完整工作流决定，不能把某一 CST 预设当通用解码。输入不能误填为摄像机没有使用的 log 曲线。

### RCM：例如 DaVinci Wide Gamut / Intermediate 节点空间

```text
RCM 输入变换 → DWG / Intermediate
→ CST：DWG / Intermediate → Rec.2020 / Linear
→ SpektraLab
→ CST：Rec.2020 / Linear → DWG / Intermediate
→ RCM 输出变换
```

不要在回到 DWG/Intermediate 的位置再做一遍 Rec.709 显示变换。节点的实际工作空间可能被单独覆盖，
需要核对实际设置，不能只看项目名称。

### ACES：例如 ACEScct 节点空间

```text
ACES 输入变换 → ACEScct / AP1
→ CST：实际 ACES 节点空间 → Rec.2020 / Linear
→ SpektraLab
→ CST：Rec.2020 / Linear → 实际 ACES 节点空间
→ ACES 输出变换
```

若节点实际为其他空间，应替换两端 CST 的对应设置。这里不是在插件内部重新运行 IDT/ODT。

Legacy 工作空间要求两端 **Rec.709 原色 / Linear**；选项中的 sRGB 指原色兼容，不代表 sRGB gamma。
不能把 sRGB 编码像素直接送入。负值或高于 1 的线性值本身不是接线错误。

**扫描目标色域**从 0.22 起单独设置。默认「跟随工作空间」沿用原先的扫描方式。
选择「匹配桌面版 sRGB」时，扫描和 CAM16 使用 sRGB 色域，再把线性结果转换回所选工作空间。
例如保留 Rec.2020 Linear 工作空间时，前后 CST 仍按 Rec.2020 Linear 接线。
桌面版成片的整体观感也取决于印相材料和最终显示变换。[原版对照与复跑](OFX-FILM-SWITCH.zh-CN.md)

面板内 **Check Input / CST Guide** 只检查 float RGBA、非空画面和 81 点有限值抽样，
并提示当前线性合同。它不能读取 CST 节点设置，也不能从像素识别真实 gamma/gamut；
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
