# Portra 400 × Portra Endura：24 基底三次插值实验

本目录沿用父目录实验的 Python 与 CUDA 环境（见父目录 requirements.txt）。在此目录运行以下 PowerShell 命令。成片只需要运行时代码、部署包和视频输入；离线画质核验另需要上轮逐像素引擎、训练锚点与留出集。

```powershell
$py = 'D:/ComfyUI_windows_portable/python_embeded/python.exe'

# 用随附部署包导出任意命名的新文件。已有输出会被保护。
& $py -s ../video.py input.mp4 new-grade.mp4 --method compressed --settings -1.4 -.8 .65 --end 1.4 .8 -.65
# 省略 --end 可渲染固定设置，整段复用一张表。
```

离线实验和核验步骤如下。各阶段顺序运行，测速时避免并行占用 GPU。

```powershell
& $py -s pack.py                     # 投影原有 125 个锚点，打包并核对系数插值恒等式
& $py -s ../evaluate_luts.py --compressed
& $py -s check_keyframes.py           # 逐帧重烘焙，核对交付成片、时间戳与音频
& $py -s timing.py                    # 三种方法各开三个独立进程；另测 32 次热改参
& $py -s unprofiled.py                # 用相同参数重新导出，核对视频包哈希并记录总耗时
```

`keyed.mp4` 与 `keyed.json` 是在上述导出命令中使用 `keyed.mp4` 作新文件名并附加 `--profile` 生成的。部署到同结构的新目录需要父目录的 `video.py`、`runtime.py`、`grid.py` 及 `compressed/portra24.pt`。输入支持带 BT.709 标记的 SDR 素材，关键帧示例使用有明确帧数的固定帧率 MP4。线性 Rec.2020 内核、输入整形、输出色彩转换与上轮一致。

本机未找到上轮会议原片。两机位散点验证仍使用原有 `shots.npz`。此轮源片段为 `E:/HSYLC/Yunost.mp4` 从 20 秒起的约 10 秒，随附 `input.mp4` 以便重跑。截取使用 FFmpeg 流复制：

```
ffmpeg -ss 20 -i Yunost.mp4 -t 10 -map 0:v:0 -map 0:a:0 -c copy input.mp4
```

[画质明细](quality.json) · [冷、热时延](timings.json) · [逐帧核验](temporal.json) · [带分段仪表的渲染记录](keyed.json) · [常规导出记录](normal.json)

