# OFX 0.22 跨机色彩验收

截至 2026-12-11，开发机已完成 0.22 的色卡、Kodak 肖像、手动 DaVinci YRGB 实际工程三帧及旧测试工程默认画面对照。目标 Windows 电脑尚无采集结果。下表用于补录目标机证据。[色彩回归记录](OFX-FILM-SWITCH.zh-CN.md)

| 案例 | 已有证据 | 目标机状态 |
|---|---|---|
| 固定相纸，Rec.2020 Linear 色卡，跟随工作空间 | 已复现已知蓝色色相反向，固定轮门禁失败 | 待验证 |
| 固定相纸和匹配相纸，Rec.2020 Linear 色卡，匹配桌面版 sRGB | 两轮色卡门禁通过 | 待验证 |
| 真实工程的 2–3 帧与原版桌面 A/B | 开发机手动 YRGB 三帧已完成，饱和蓝和绿光的换片变化更接近桌面版 | 待验证 |
| 真实镜头将印相材料单独切到匹配模式 | 三帧已单独换纸，合成画面的深阴影仍有局部色度差异 | 待验证 |
| 同机旧工程默认画面、项目保存重开 | 0.17 测试工程、浮点和传统 16 位对照通过。0.22 工程副本的两种扫描与相纸设置正确恢复 | 待验证 |

## 1. 确认安装与采集身份

在目标机完整解压 `SpektraLab-OFX-0.22-Windows-x64-fe07bc7.zip`，先保留旧工程副本及升级前的单帧导出。需要正式安装时，退出 Resolve 后按安装包的 README 执行 `Install.cmd`。安装程序会备份旧插件。

| 文件 | SHA-256 |
|---|---|
| 0.22 安装 ZIP | `C7076D900730D8AFDB2206760419E5B62E9FD832B82F5F0BB8960C0CEA4C28B3` |
| Resolve 加载的 `SpektraLab.ofx` | `E64ADAADC56F3952E0B301E065D73A974EA49EEDF32B6E2E3586AE673C2FDCB8` |

完成第一轮带 OFX 的渲染并创建 `$run` 后，在与 Resolve 权限级别相同的 PowerShell 里运行下列命令。记录正在运行的模块。出现多个模块或读不到模块时，先核对 Resolve 启动日志和插件路径。身份未确认前，保留导出供诊断。

```powershell
$proc = @(Get-Process -Name Resolve -ErrorAction Stop)
if ($proc.Count -ne 1) { throw 'Expected exactly one Resolve process.' }
$mods = @($proc[0].Modules | Where-Object ModuleName -eq 'SpektraLab.ofx')
if ($mods.Count -ne 1) { throw 'Render one frame with OFX first, then verify the loaded module.' }
$moduleHash = (Get-FileHash -LiteralPath $mods[0].FileName -Algorithm SHA256).Hash
$expectedHash = 'E64ADAADC56F3952E0B301E065D73A974EA49EEDF32B6E2E3586AE673C2FDCB8'
[ordered]@{
    recorded_at = (Get-Date).ToString('o')
    resolve_pid = $proc[0].Id
    resolve_file_version = (Get-Item -LiteralPath $proc[0].Path).VersionInfo.FileVersion
    ofx_module_path = $mods[0].FileName
    ofx_sha256 = $moduleHash
    expected_022_build = $moduleHash -eq $expectedHash
} | ConvertTo-Json | Set-Content -LiteralPath "$run/host.json" -Encoding utf8
if ($moduleHash -ne $expectedHash) { throw 'The loaded plugin is not the pinned 0.22 build.' }
```

`$run` 指向本次输出目录，下一节会创建它。另记匿名机器编号、Resolve 完整版本、真实工程是手动 DaVinci YRGB、RCM 或 ACES，以及节点实际输入、工作和输出空间。Resolve 完整版本也会写入色卡的两个 `manifest.json`。

## 2. 复跑固定色卡

在采集包解压目录或仓库根目录运行。将 `$resolvePy` 设为已能在这台电脑导入 `DaVinciResolveScript` 并连接 Resolve 的 Python。分析用的 `$analysisPy` 需安装 NumPy、OpenEXR、Pillow 和 tifffile，两者可用同一个解释器。

```powershell
$resolvePy = 'C:\path\to\resolve-compatible\python.exe'
$analysisPy = 'python'
$fixture = 'ofx/tools/fixtures/film-switch'
$run = Join-Path $PWD "ofx/build/acceptance-022-$(Get-Date -Format yyyyMMdd-HHmmss)"
New-Item -ItemType Directory -Path $run | Out-Null
Expand-Archive "$fixture/chart-and-desktop-reference.zip" "$run/fixture"
$chart = "$run/fixture/input/chart_rec2020_linear.exr"
& $resolvePy ofx/tools/film_switch_resolve.py $chart "$run/working" --space linear2020 --scan-gamut working
if ($LASTEXITCODE) { throw 'Follow Working Space capture failed.' }
& $resolvePy ofx/tools/film_switch_resolve.py $chart "$run/desktop-srgb" --space linear2020 --scan-gamut desktop-srgb
if ($LASTEXITCODE) { throw 'Desktop sRGB capture failed.' }
& $analysisPy ofx/tools/film_switch_chart_report.py $chart "$run/working" "$run/desktop-srgb" "$fixture/reference.json" "$run/chart-report.json"
```

两个捕获各新建一个手动 DaVinci YRGB 测试项目，输出 RGB float32 EXR、参数读回和实际印相材料。在同一 Resolve 进程完成两轮，并保留两组 `bypass` 文件。脚本连接不可用时，可手动建两个 480×320 的单帧测试时间线，沿用下表和原色卡。本地保存各轮的 A/B、旁路 EXR 和设置截图，使用 [原版对照文档](OFX-FILM-SWITCH.zh-CN.md#回归与复跑) 中的 `compare` 和 `check`。

| 项目 | 设置 |
|---|---|
| 输入和输出 | `chart_rec2020_linear.exr` 直进 OFX，工作空间 Rec.2020 Linear，浮点 32 位，RGB Float ZIP EXR。旁路像素与源像素相同 |
| 基础控件 | 自动曝光和锁定关闭，相机 EV 0，印相曝光 1，两种滤色偏移 0，光晕关闭 |
| A / B | Fujifilm Pro 400H / Kodak Vision3 500T |
| 固定相纸 | A 与 B 均 Kodak Portra Endura |
| 匹配印相材料 | A 为 Fujifilm Crystal Archive Type II，B 为 Kodak 2383 |

`chart-report.json` 保存共同线性空间和统一 sRGB 显示后的逐块变化，以及各轮门禁结果。桌面 sRGB 的固定与匹配两轮都应通过。已知蓝色偏差应在默认固定轮复现，在桌面 sRGB 固定轮消失。开发机固定相纸的蓝色色相变化分别为 −1.43°、+2.56°，原版参考为 +2.57°。如果目标机默认轮没复现，应按实际记录。若默认轮还出现其它色块失败，先检查输入和导出链路。报告退出码 1 表示有未通过的像素门禁或额外的默认轮偏差，2 表示采集无效或不全。

## 3. 真实镜头与旧工程

1. **保留真实工程设置。** 在原工程副本中从实际工作流选 2–3 帧，覆盖肤色、绿植、饱和蓝，尽量包含暗部和高光。记录时间码、RAW 或素材解码、是否有源级调色、节点 CST 的原色、伽马、色调／色域映射以及输出的数据级别。RCM／ACES 用实际节点空间转入 Rec.2020 Linear，OFX 后转回节点空间，由项目执行一次输出变换。全组保留相同的分辨率、缩放、缓存策略、后置节点和显示变换。
2. **准备原版同源帧。** 优先取得真实剪辑帧在 OFX 前的 Rec.2020 Linear float32 EXR。为桌面版准备同源、无裁切的线性中间文件并记录变换和原版解读方式。上游 Windows 2.0.0-alpha.3 支持未标记的 float32 TIFF 按 Linear ProPhoto 读取，可在色彩转换已核对时使用。对于明确以 SDR 为参考的素材，也可从同一帧生成带 sRGB ICC 的 TIFF16，让桌面端直接读这份文件，同时让 Resolve 经一次 sRGB→Rec.2020 Linear 的 CST 读同一份文件。单独标注这轮为 SDR 输入对照。若原版来源、色域、伽马或高光范围无法对应，真实工程观感可以记录，桌面等价对照标为待验证。
3. **固定相纸再换胶片。** 两端都关闭自动曝光、曝光锁定和光晕，使用手动 EV 0、印相曝光 1、两种滤色 0。若要检查其它曝光或滤色，另做一轮并先对齐实际 EV 和滤色 CC。先以 Portra Endura 导出 A/B，再切换扫描目标做同样的 A/B。保存后置显示变换前的 float32 EXR，以及实际工程使用同一后置变换的成片。原版在相同手动设置下分别导出 A/B sRGB TIFF16，记录原版版本、两个成片设置和文件散列。
4. **单独改印相材料。** 保持桌面 sRGB 扫描和前后接线，只把印相材料改为匹配模式，按 A/B 再导出。原版分别显式选对应相纸。记录固定与匹配两轮的 A→B 差值，以及每只胶片在固定、匹配两种相纸间的变化。打开插件检查实际材料标签。
5. **核对旧工程。** 用升级前建好的副本和旧插件导出对照帧，记住当时的工作空间、输出精度和相纸。加载 0.22 后在同一电脑重开副本，保持原设置，确认扫描目标默认跟随工作空间，把同一帧逐像素对比。随后在该副本选择桌面 sRGB，保存、关闭、重开，读回扫描目标、工作空间及实际印相材料，再导出确认。

每帧使用相同的 ROI 矩形，`regions.json` 的值为 `[x, y, 宽, 高]`，原点在左上。选肤色、绿植、饱和蓝和需要观察的灰阶或高光区域。对每组 A/B 使用：

```powershell
& $analysisPy ofx/tools/film_switch.py compare A.exr B.exr --space linear2020 --regions regions.json --output ofx-pair.json
& $analysisPy ofx/tools/film_switch.py compare A.tif B.tif --space srgb --regions regions.json --output desktop-pair.json
```

逐块比较 A→B 的 `delta_lab[0]`、`delta_chroma`、`delta_hue_degrees` 和 `delta_e76`。近中性色没有可靠色相角，记录亮度和色度即可。查看共同 sRGB 显示结果，同时检查真实工程的交付画面。实片先逐帧描述方向与幅度，并保留可重复出现的偏差。不把色卡容差套到不同拍摄条件的镜头上。

## 4. 回填结果

| 案例 | 通过／失败／待验证 | 证据 |
|---|---|---|
| 插件身份、Resolve 版本、工程色彩管理 | 待验证 | `host.json`、两个色卡 manifest、工程设置 |
| 默认色卡复现蓝色偏差 | 待验证 | `chart-report.json` 中蓝色幅度和方向 |
| 桌面 sRGB 色卡门禁，固定与匹配轮 | 待验证 | `chart-report.json`、旁路 EXR、两组 A/B |
| 镜头 1–3，固定相纸 | 待验证 | 时间码、ROI、两种扫描的 A/B、原版 A/B |
| 镜头 1–3，相纸配对 | 待验证 | 相纸 ID、A/B 与每只胶片的换纸对照 |
| 旧工程、保存重开 | 待验证 | 同机升级前后像素差、参数读回 |

遇到异常，依次只改一个条件。先校验旁路和 CST，再核对实际相纸，然后只切扫描目标，最后比较显示变换前后或输出数据级别。记录可复现输入和最早出现差异的位置。确认缺陷后做最小修复，并重跑失败案例和旧默认对照。

回填 [色彩回归记录](OFX-FILM-SWITCH.zh-CN.md) 时附上目标机摘要、像素报告和色卡小文件。真实大片、完整工程和媒体留在目标机。小文件带入共享记录前核对其中的本地路径与工程名。

**基于开发机证据的暂定用法。** 目标是贴近桌面版 sRGB、交付 SDR，尤其需要保住饱和蓝换片方向时，先试「匹配桌面版 sRGB」，并按需要单独匹配印相材料。沿用旧项目的视觉基准，或为 HDR、宽色域交付和后续调色保留宽色域扫描结果时，优先「跟随工作空间」。在目标机完成实片和实际色彩管理验收后，再确认使用边界。
