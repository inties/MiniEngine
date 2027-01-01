# Bistro 的 Meshlet 合批与主颜色着色器优化

原来的放大着色器（AS）按网格分别派发，阴影中很多派发只供给少量几何工作。新版在实例剔除时按管线合并任务，三个阶段一起用。主颜色也按模型属性选择像素着色器，避免在没有第二套纹理坐标时处理它。

> 测量对比了 `08e1bcf9` 和当时的工作区版本。后续提交 `6b7c5efb` 保留了合批和无 UV1 变体，未包含测试版中去除未使用的太阳阴影坐标、合并顶点属性读取这两项改动。单项对照未显示这两项有稳定的独立收益，以下数据仅代表当时的测试版。

**准备和三次绘制合计从 2.377 降到 2.199 ms（−7.5%）。** 阴影不透明批次输出的 837,780 个三角形不变，处理速率由 35.1 亿升至 43.8 亿个/秒。固定机位下，深度、阴影和主颜色缓冲逐字节相同。详见[完整性能分析和六个批次对照](performance-report.md)（本地）。

三阶段每阶段的间接命令槽均从 506 缩到 2。阴影不透明批次的 248 个空命令槽消失，空闲 SM 上未用的 Warp 槽占比从 31.9% 降至 10.9%。按模型视锥复算，1,062 个 AS 组仍有 219 个零输出，几何 Warp 占用从 17.5% 降至 16.1%。阴影图元速率与主深度的差距从 45.8% 缩至 37.1%。

## 整帧对照

| 数据来源和指标，ms | 原版 | 合批版 | 差值 | 变化 |
|---|---:|---:|---:|---:|
| 无分析器，CPU 不含呈现 | 1.028 | 1.140 | +0.112 | +10.9% |
| 无分析器，GPU | 5.599 | 5.416 | −0.183 | −3.3% |
| 无分析器，帧间隔 | 6.921 | 6.911 | −0.009 | −0.1% |
| 同挂分析器，引擎 GPU | 4.287 | 4.097 | −0.190 | −4.4% |
| GPU Trace，场景开始至呈现结束 | 4.712 | 3.596 | −1.116 | −23.7% |
| VS，进程 CPU 采样权重，1.5–3.0 秒 | 929.7 | 908.0 | −21.7 | −2.3% |

两组引擎 GPU 数据都省了约 0.18 ms。Trace 只覆盖 7 帧，原版跨度 3.75–5.17 ms，合批版 3.58–4.54 ms，原版的三次主颜色和一次主深度区间与其他 GPU 上下文重叠。阶段分析已排除受影响区间，不用这 23.7% 估计整帧收益。无分析器时 CPU 渲染部分从 0.785 增到 0.875 ms，更新从 0.240 增到 0.264 ms。VS 的进程累计采样还包含驱动工作，不能换算成每帧提交成本。现有结果没有证明帧率或 CPU 耗时稳定改善。

## 测试条件和原始记录

- `feat/mesh-shader` 的 `08e1bcf9` 对比该提交上的未提交改动。Profile x64，Bistro 固定机位，Meshlet + GPU Cull，1920×1080，阴影 2048²，Forward+ 95 盏灯，关闭垂直同步。RTX 2060 SUPER，驱动 621.47，核心和显存固定 1470/7000 MHz。用临时计时构建固定相机、启用稳定频率并采集阶段时间。图像比较单独关闭时域抖动与自动曝光，计时前恢复。
- 构建用 `MSBuild MiniEngine\Application\MiniEngine.vcxproj /p:Configuration=Profile /p:Platform=x64 /p:VcpkgConfiguration=Release /p:VcpkgManifestInstall=false /p:ForceImportBeforeCppTargets=local.props /m`。本机 GM 缺少 `nlohmann/json.hpp`，临时属性表只为 GM 补充头文件目录，使用已有的 `MiniEngine/Model/json.hpp`。
- 无分析器取第 260–979 帧，各 720 帧，GPU 仅取有回读的 360/363 帧。同挂 Nsight Graphics 2026.4.1 与 VS CPU Usage 时，引擎取第 200–380 帧，各 181 帧。Trace 从第 650 帧后采集，VS 按相对时间取样。三者是同一进程的不同窗口。除注明外取中位数。阶段数据逐帧相加再取中位数，子批次不重复计入。末尾不完整行不参与统计。
- 文件统一以 `2027-01-01-<组名>-Meshlet-GpuCull` 开头。每组保留帧（`-frames.csv`）、阶段（`-stages.csv`，依次为帧号、区间、区间与整帧 GPU 微秒数）和频率（`-clocks.csv`）。仅 README 纳入版本控制。

| 组别 | 本地原件 |
|---|---|
| 原版 | [阶段](2027-01-01-08e1bcf9-Meshlet-GpuCull-stages.csv) · [Trace](2027-01-01-08e1bcf9-Meshlet-GpuCull.ngfx-gputrace) · [VS](2027-01-01-08e1bcf9-Meshlet-GpuCull.diagsession) |
| 合批版 | [阶段](2027-01-01-batched-Meshlet-GpuCull-stages.csv) · [Trace](2027-01-01-batched-Meshlet-GpuCull.ngfx-gputrace) · [VS](2027-01-01-batched-Meshlet-GpuCull.diagsession) |
| 无分析器 | [原版](2027-01-01-08e1bcf9-csv-Meshlet-GpuCull-frames.csv) · [合批版](2027-01-01-batched-csv-Meshlet-GpuCull-frames.csv) |
| 单项实验 | [命令拆分](2027-01-01-slot-order-Meshlet-GpuCull-stages.csv) · [AS 任务回放](2027-01-01-AS-replay-Meshlet-GpuCull-stages.csv) · [关闭 AS](2027-01-01-MS-only-Meshlet-GpuCull-stages.csv) · [独立压紧](2027-01-01-standalone-compact-Meshlet-GpuCull-stages.csv) · [着色器](2027-01-01-shader-Meshlet-GpuCull-stages.csv) |

拆分与回放在第 80–1999 帧每 80 帧切一组，模式 0–11 顺序后逆序，每组略去前 10 帧。拆分模式 0–3 为原版、去空命令、单实例、单 AS 组。回放模式 2、3 保留全部图元并开关测试，4、5 用相同任务表分 216 次和 1 次派发。着色器每 160 帧按 0123443210 循环两轮，略去首组和各组前 26 帧，依次为原版、优化 AS、再去 UV1、再去无用阴影坐标、再合并属性读取。
