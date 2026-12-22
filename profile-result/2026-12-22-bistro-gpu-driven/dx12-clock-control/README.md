# Bistro 的 GPU 时钟与 DX12 提交时间线 · 2026-12-22

> Git 仅收录报告。CSV、抓帧及日志链接需要本地的完整测试归档。

**两版 Profile 使用了不同的 GPU 频率策略，跨版本比较采用同频数据。** 新版 CPU 直绘在本轮默认频率下达到 287.96 FPS，限制到旧版的 1470 MHz 后为 263.12 FPS，旧版为 259.82 FPS。新版 GPU Cull 在同频下减少了 CPU 录制时间，但完整帧时间略增。

## 版本和方法

[原报告及构建命令](../README.md#复现版本与构建)中的两个现有 x64 Profile 构建，SceneViewer 为 bd474fbd3e96b09da27ff507d2095ab0fded096e，MiniEngine 为 c5aa89aba46b40362221da4f2d40cf22ce4286fb。Ryzen 5 5600、RTX 2060 SUPER、1920 × 1080、VSync 关闭、单实例 Bistro、默认相机。旧版依赖启动参数，新版复核相机。未改引擎或重新构建。

提交 45e5d998ff75462a2acfc1bb3fd8fb0687d559c8 将 MiniEngine/Core/GraphicsCore.cpp 中调用 SetStablePowerState(TRUE) 的条件从 `#ifndef RELEASE` 改成 `#ifdef _DEBUG`。本机已开启开发者模式，旧版 Profile 请求稳定功耗状态，新版 Profile 使用动态频率。[微软接口说明](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12device-setstablepowerstate)

## 不挂载 Nsight 的同频对照

[逐段汇总 CSV](2026-12-22-bistro-clock-summary.csv)保留 7 段无分析器对照和 3 段同步记录 NVML 的 DX12 采样。每行列出源文件、本地起始时间、有效帧范围、时钟样本数、频率范围及耗时均值。用日志中原始 CSV 文件名的毫秒级时间（UTC+8）匹配 NVML 时间，两个数据源都裁去首尾各 0.3 秒。时钟按采样点统计，帧时间按有效帧统计。

**同频验收通过。** 旧版直绘、新版直绘和 GPU Cull 分别有 39、39、40 个频率样本，核心均为 1470 MHz，显存均为 7000 MHz。两次稳定状态的开启和关闭都返回成功，恢复段的核心频率回到 1845 MHz。采样点之间的瞬时变化无法排除。复现时按[项目频率规则](../../../memory/gpu-clock-comparison.md)检查实际频率。

每条新版路径在同一个进程内依次测默认、稳定、恢复后三段。外部 D3D12 设备只切换稳定功耗状态，不提交渲染，测试后关闭稳定状态并释放。NVML 约每 70 ms 记录一次时钟。文件名时间为本地时间，频率记录使用 Unix 秒。每段 CSV 去掉首尾各 0.3 秒，仅保留 GPU 状态 ready 的帧。下表按帧合并默认和恢复段，耗时均为算术平均，单位 ms。FPS 为 1000 除以平均帧时间。

| 版本与路径 | GPU MHz | 帧数 | FPS | 帧时间 | CPU Render | Present | GPU Graphics |
|---|---:|---:|---:|---:|---:|---:|---:|
| [旧版直绘](2026-12-22-control-sceneviewer-cpu-221410.csv) | 1470 | 809 | 259.82 | 3.849 | 2.730 | 0.730 | 3.747 |
| [新版直绘同频](2026-12-22-control-miniengine-cpu-stable-221435.csv) | 1470 | 816 | 263.12 | 3.801 | 2.927 | 0.650 | 3.645 |
| [新版 GPU Cull 同频](2026-12-22-control-miniengine-gpu-cull-stable-221455.csv) | 1470 | 798 | 256.10 | 3.905 | 1.197 | 2.458 | 3.771 |
| 新版直绘 [默认](2026-12-22-control-miniengine-cpu-default-221429.csv) / [恢复](2026-12-22-control-miniengine-cpu-restored-221441.csv) | 1845–1860 | 1786 | 287.96 | 3.473 | 1.651 | 1.579 | 3.371 |
| 新版 GPU Cull [默认](2026-12-22-control-miniengine-gpu-cull-default-221449.csv) / [恢复](2026-12-22-control-miniengine-gpu-cull-restored-221501.csv) | 1845 | 1786 | 288.18 | 3.470 | 1.106 | 2.109 | 3.363 |

[频率记录](2026-12-22-control-clocks.csv) · [开关日志](2026-12-22-control-state.log) · [绘制模式](2026-12-22-control-miniengine-modes.log)。开关日志中打印的即时 FPS 用首尾各 90 帧截取，仅供现场检查，报告统一按秒截取。

- 旧版直绘到新版直绘，帧时间节省 0.3760 ms。固定 1470 MHz 的版本差为 0.0482 ms，新版自身改变频率策略的差为 0.3278 ms，占本轮直绘总节省的 87.2%。同频下 CPU Render 均值没有下降，不能将原先的 −54.9% 当成纯架构收益。CPU Render 包括驱动调用与阻塞。
- 旧版到 GPU Cull 的复测提升 10.9%。沿同频直绘、同频 GPU Cull、恢复动态频率的顺序，帧时间依次变化 −0.0482、+0.1041、−0.4346 ms，净减 0.3787 ms。同频切换 GPU Cull，CPU Render 下降 59.1%，GPU Graphics 增加 3.4%，FPS 下降 2.7%。
- 上述比例只适用于本轮，且每条路径只有一次稳定频率窗口，不能将 1.3% 的同频直绘差异视为已精确分离的架构收益。

## Nsight Systems 2026.6.1 时间线

| 批次 | 旧版 | 新版，先直绘后 GPU Cull |
|---|---|---|
| DX12、PIX、WDDM | [报告](2026-12-22-dx12-sceneviewer-cpu-220918.nsys-rep) | [报告](2026-12-22-dx12-miniengine-cpu-and-gpu-cull-220954.nsys-rep) |
| 同时记录 [NVML](2026-12-22-dx12-nvml-clocks.csv) | [报告](2026-12-22-dx12-nvml-sceneviewer-cpu-221227.nsys-rep) | [报告](2026-12-22-dx12-nvml-miniengine-cpu-and-gpu-cull-221304.nsys-rep) |

同前缀的 CSV 保存分模式帧时间，modes.log 保存进程与切换日志。CLI 使用 `--trace=dx12,dx12-annotations,wddm --dx12-gpu-workload=batch --dx12-wait-calls=true --wddm-additional-events=true --wddm-memory-trace=false --sample=none --cpuctxsw=none`。为避免本机用户名编码错误，将 NSYS_TMPDIR、NSYS_SESSION_TEMP_DIR、NSYS_AGENT_TMP_DIR 在采集进程中指向英文临时目录。

以下取同步频率批次的均值。以 Present 耗时序列匹配 DXGI_API，三组平均绝对误差均小于 0.003 ms。以 PIX Scene Render 标记识别主场景，通过 correlationId 配对 DX12_API 与 DX12_WORKLOAD，并取 ExecuteCommandLists 内主图形上下文唯一的 WDDM 类型 0 包。各时间点相对上次 Present 返回，耗时独立列出。

| 指标（ms） | 旧版直绘 | 新版直绘 | GPU Cull |
|---|---:|---:|---:|
| 报告内 DXGI Present 起点窗口（秒） | 7.586–12.182 | 8.914–13.518 | 17.830–22.428 |
| 完整配对帧数 | 1162 | 1327 | 1325 |
| 主场景命令列表 Reset 时刻 | 0.449 | 0.268 | 0.266 |
| 主场景 ExecuteCommandLists 开始时刻 | 2.640 | 1.614 | 1.031 |
| 主场景 WDDM 入队时刻 | 2.690 | 1.660 | 1.080 |
| 主场景 GPU 开始时刻 | 5.288 | 3.939 | 4.378 |
| 主场景 GPU 批次持续时间 | 3.194 | 2.655 | 2.690 |
| 入队到 GPU 开始的时间 | 2.598 | 2.278 | 3.298 |
| CPU 调用 Present 的耗时 | 0.681 | 1.328 | 1.814 |
| Present 返回到本帧 WDDM 呈现包完成 | 5.131 | 4.063 | 4.504 |
| 相邻 GPU 帧末批次完成间隔 | 3.958 | 3.472 | 3.472 |
| 相邻 Present 返回间隔 | 3.958 | 3.471 | 3.471 |

**新版直绘已经很少让 GPU 等待下一帧主场景。** 1327 帧中只有 13 帧在上一帧末批次完成后才开始提交主场景。GPU Cull 将这类空档从平均 0.003 ms 降至零，但入队等待增加 1.020 ms。上一帧 Present 返回后，主场景提交提前了 0.583 ms，GPU 实际开始执行却晚了 0.439 ms。两条路径的相邻帧完成间隔基本相同。排队时间属于单帧延迟，不能加进相邻帧完成间隔。

旧版主场景之外有独立的上传批次，GPU 平均持续 0.144 ms。上传结束到主场景开始平均 0.157 ms。148/1162 帧在上传结束时 CPU 尚未开始提交主场景，正差摊至所有帧为 0.096 ms。新版把上传并入主场景，改看上一帧末批次结束到本帧主场景提交的正差，直绘和 GPU Cull 分别为 0.003 和 0 ms。两种间隙的位置不同，不可直接作为帧率贡献相加。三个窗口都没有发现 ID3D12Fence::SetEventOnCompletion 调用，无法据此排除所有驱动内部等待。

[早先的系统事件采样](../nsight-systems/README.md)中，GPU Cull 的呈现包完成延迟为 9.691 ms。本轮同步频率采样为 4.504 ms。队列深度随采集条件变化，早先观察到的 N−3 关系没有稳定复现。该延迟不等于显示延迟或单帧 GPU 执行时间。

## 帧率与覆盖时间

同类帧边界时间戳为 t₀ 至 tₙ，单位 ms，平均吞吐为 1000 × n / (tₙ − t₀)。DXGI Present 起点计算应用提交帧率，逐帧 GPU 末批次完成事件计算 GPU 完成速率，屏幕实际换帧需另看显示事件。单帧的提交到完成延迟不能代入这个公式。

原 GPU Trace 中，完整帧间隔按 Nsight 的 frames 连续区间计算。上下文覆盖是帧窗口与目标进程图形上下文区间的交集时长。估算活跃时间是各覆盖区间长度乘以对应 GPU Active 比例之和。活跃时间 ≤ 覆盖时间 ≤ 完整间隔。上下文外还可能运行其他进程。只有完整连续的帧边界直接给出该次采集的吞吐，另外两项无法单独推算实际 FPS。
