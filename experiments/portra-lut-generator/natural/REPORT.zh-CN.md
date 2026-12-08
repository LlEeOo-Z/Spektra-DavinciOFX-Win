# Portra 400 × Portra Endura · 自然色输出

上版是一段滤色和曝光的压力测试。直接用浮点光谱引擎按相同关键帧烘焙，前半的黄绿和后段的紫红同样出现。四个对齐实拍帧上，直接烘焙与源片的 BT.709 码值差 P99 为 0.199–0.363，压缩 LUT 与直接烘焙的差为 0.0042–0.0086。约 2.70 秒处，直接烘焙结果在编码前已有约 15.3% 的抽样像素超出 Rec.709 的线性通道范围。旧导出对这些像素逐通道裁切，会进一步改变颜色。 [同帧诊断图](diagnosis.jpg) · [数值](diagnosis.json)

## 这一版如何处理

- `natural` 是独立调色器的 SDR 输出风格。默认 EV、黄滤色、品红滤色均为 0。从源片色度出发，在 Oklab 中取 68% 的印相明度变化，再取 45% 的印相色度差并做平滑限幅。45% 是限幅前的权重。保留源片照明下的冷暖关系和自然差别，同时保留一部分胶片曲线带来的明暗改变。口味参数可通过 `--tone` 和 `--colour` 调整。 [Oklab 公式](https://bottosson.github.io/posts/oklab/)
- 到 Rec.709 边界附近时，沿恒定线性亮度方向压缩色度，减少逐通道裁切。成片使用 BT.709 限幅 10-bit H.264 4:2:0，可用 `--bit-depth 8` 选择原位深。诊断中的 RGB48→YUV→RGB48 旁路表明，10-bit 减少了不带调色时的通道平均量化偏差；舞台上明显的黄绿和紫红主要来自上版参数。
- 固定设置逐帧复用同一个 65³ 材料 LUT。自然色风格在查表之后逐像素计算，避免把 Rec.709 边界的非线性压缩烘入网格后，在投影亮部引入插值误差。作为反证，预烘风格的候选版在约 2.7 秒处相对逐像素计算的 Rec.709 线性通道 P99 误差达 0.063。完整三次插值用于自然版；同关键帧对照沿用上一版的压缩三次插值，以便隔离输出风格的影响。两份导出的运行时均无需光谱引擎。

## 成片核验

[同帧对比](comparison.jpg) 从左到右为源片、上版、使用相同关键帧的新导出、固定中性设置的新导出。取景时间约为 0.77、2.70、5.13 和 9.13 秒。色度差为与源片的 Oklab a/b 欧氏距离。

| 时间 | 上版色度差 P99 | 新版同关键帧 P99 | 新版固定中性 P99 |
|---|---:|---:|---:|
| 0.77 s | 0.1124 | 0.0204 | 0.0166 |
| 2.70 s | 0.0780 | 0.0194 | 0.0201 |
| 5.13 s | 0.0404 | 0.0199 | 0.0197 |
| 9.13 s | 0.1285 | 0.0269 | 0.0194 |

用同一组 1,024 个固定色块走完原关键帧时，最坏相邻帧的像素变化 P99 从 0.607 降到 0.263 个等效 8 位码值，保留了曝光变化。固定中性曲线在 2,048 级灰坡上未新增明度反向。两份 4K 30 fps 文件均解码核验了 301 帧，逐帧 PTS 与源片一致，433 个音频包内容及时间戳一致。固定中性版的运行时间为 74.57 秒，同关键帧版为 74.65 秒。 [解码与测量记录](verification.json)

[4K 自然版](portra-natural-v2.mp4) · [同关键帧对照](portra-natural-keyed-v2.mp4)

## 复现

在 `experiments/portra-lut-generator` 下运行。使用父目录 `requirements.txt` 的 Python 和 CUDA 环境。完整三次插值读取既有锚点文件 `cache/anchors.npy`，关键帧对照读取 `compressed/portra24.pt`。如缺少锚点表，按父目录报告运行离线 `fit.py`。

```powershell
$py = 'D:/ComfyUI_windows_portable/python_embeded/python.exe'
& $py -s video.py compressed/input.mp4 natural/new-natural.mp4 --look natural
& $py -s video.py compressed/input.mp4 natural/new-keyed.mp4 --look natural --method compressed --settings -1.4 -.8 .65 --end 1.4 .8 -.65
& $py -s natural/compare.py
& $py -s natural/verify.py natural/new-natural.mp4 natural/new-keyed.mp4
```

`natural/verify.py` 读本轮交付名为 `portra-natural-v2.mp4` 与 `portra-natural-keyed-v2.mp4` 的成片，核对原片的 301 帧时间戳、音频包、色彩标记、四个诊断帧，以及固定色块的逐帧响应。测试素材为一段已制作的 BT.709 活动视频，源片色彩作为本次观感参考。此处的“自然”是针对该素材的调色选择，未用色卡或真实 Portra 扫描件标定。

