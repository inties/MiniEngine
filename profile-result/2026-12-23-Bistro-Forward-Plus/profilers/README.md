# 独立分析器核验

[整帧对照](../README.md) · [会话和时钟索引](../2026-12-23-ME-CPU-Cull-profilers.csv) · [CPU 样本](../vs-cpu/2026-12-23-ME-CPU-All-Cull-samples.csv) · [GPU 阶段](../nsight-gpu/2026-12-23-ME-CPU-Cull-ngfx-stages.csv) · [GPU 计数器](../nsight-gpu/2026-12-23-ME-CPU-Cull-ngfx-metrics.csv)

## VS CPU Usage

**GPU Driven 明显减少了 CPU 上的排序和逐项提交。** 默认视角 95 灯、Forward+ 下，CPU 直绘的绘制列表排序占目标进程采样权重的 9.85%，Indirect All 为 0.68%，GPU Cull 为 0.74%。GPU 为 2,567 个候选对象分组生成间接命令，CPU 仍录制批次并处理透明和直绘例外。两条间接路径的 CPU Render 很接近，说明切换提交路径带来的差异远大于这两条路径之间的差异。

| 模式与会话 | 稳定段帧号 | NVIDIA 驱动 | 引擎模块 | 其中列表排序 | 其中直绘 Draw | 其中姿态 | 其中变换上传 |
|---|---:|---:|---:|---:|---:|---:|---:|
| [CPU F](../vs-cpu/2026-12-23-ME-CPU-forward-95-v00-140929-927.diagsession) | 1292–2269 | 68.46% | 18.99% | 5.62% | 1.66% | 2.05% | 1.17% |
| [CPU F+](../vs-cpu/2026-12-23-ME-CPU-plus-95-v00-140958-295.diagsession) | 1499–3087 | 50.48% | 32.08% | 9.85% | 2.34% | 3.39% | 2.41% |
| [Indirect All F+](../vs-cpu/2026-12-23-ME-All-plus-95-v00-141456-226.diagsession) | 1426–2854 | 55.11% | 19.97% | 0.68% | 0.60% | 5.47% | 2.91% |
| [GPU Cull F+](../vs-cpu/2026-12-23-ME-Cull-plus-95-v00-141521-840.diagsession) | 1554–3098 | 53.82% | 20.43% | 0.74% | 0.49% | 5.80% | 3.53% |

- 四次独立运行都使用 x64 Profile、默认视角和相同频率。GM 报告就绪后核对相机，等 5.5 秒，以独立 GUID 运行 VS 2022 的 `VSDiagnostics start <GUID> /attach:<PID> /loadConfig:<Collector>/AgentConfigs/CpuUsageBase.json`，启动成功后记录约 7 秒，再执行 `VSDiagnostics stop <GUID> /output:<会话文件>`。按 UTC 确认表内稳定段的已渲染帧号和实际模式，核心 1470 MHz、显存 7000 MHz。会话本身也包含分析器启动和收尾的一小段时间。
- 从各自的 `.diagsession` 解出 ETL，使用 Windows Performance Toolkit 的 `xperf -a profile -detail`，另启用 `-symbols` 配合本次生成的 PDB 复核函数。只统计对应 MiniEngine PID 的采样权重，全进程为 100%。后四列为引擎模块的子集，分母同为全进程。驱动指 `nvwgf2umx.dll`，排序合并以 `CpuRenderer::CpuDrawItem` 为模板参数的 STL 排序函数。
- 采样占比不等于墙钟耗时，不同运行的总 CPU 用量与渲染帧数也不同。间接绘制的驱动占比更高不能证明单位帧驱动耗时更大。未解析驱动内部函数，无法把驱动样本精确分摊到 Draw 或 Present。函数和模块表与会话同名，分别为 `.functions.csv`、`.modules.csv`。归档不含构建产物，重新解析原生符号需匹配的 PDB。

## Nsight Graphics GPU Trace

使用 2026.4.1 的 `ngfx.exe`，以 `--activity="GPU Trace Profiler" --start-after-frames=450 --limit-to-frames=5 --max-duration-ms=1000 --allocated-timestamps=2000000 --auto-export --set-gpu-clocks=unaltered` 启动。每份原生文件均由官方导出器重新加载，取得 5 帧 D3DPERF 事件和硬件表。表中为独立抓帧的事件中位数，单位 ms。V00 为入选基准，V03 是两个 Wave 开关均开的 16×16 变体，V10 为 32×32、64 线程、只开深度归约的变体。

| 模式与原始 Trace | 点光上传 | 深度 | 剔除 | 主颜色 | 透明 |
|---|---:|---:|---:|---:|---:|
| [CPU F](../nsight-gpu/2026-12-23-ME-CPU-forward-95-v00-141024-771.ngfx-gputrace) | 0.0148 | 0.6528 | 跳过 | 4.7525 | 0.3044 |
| [CPU F+ V00](../nsight-gpu/2026-12-23-ME-CPU-plus-95-v00-141055-755.ngfx-gputrace) | 0.0426 | 0.6535 | 0.0797 | 1.5445 | 0.3482 |
| [CPU F+ V03](../nsight-gpu/2026-12-23-ME-CPU-plus-95-v03-141124-452.ngfx-gputrace) | 0.0234 | 0.6529 | 0.0803 | 1.5321 | 0.3483 |
| [CPU F+ V10](../nsight-gpu/2026-12-23-ME-CPU-plus-95-v10-141153-661.ngfx-gputrace) | 0.0422 | 0.6636 | 0.0464 | 1.5894 | 0.3508 |
| [All F+](../nsight-gpu/2026-12-23-ME-All-plus-95-v00-141548-014.ngfx-gputrace) | 0.0081 | 0.6661 | 0.0792 | 1.7290 | 0.3217 |
| [Cull F+](../nsight-gpu/2026-12-23-ME-Cull-plus-95-v00-141222-467.ngfx-gputrace) | 0.0133 | 0.6399 | 0.0797 | 1.5930 | 0.3198 |

### GPU 计数器

同一事件内的 5 帧中位数，均为百分比。SM 吞吐与活跃 Warp 按峰值归一化，后者用对应的计算或像素着色器实时计数。寄存器列为归因于寄存器分配的 Warp 启动停顿比例。L2 为读取扇区命中率。

| 模式 | 事件 | SM 吞吐 | 活跃 Warp | 寄存器分配停顿 | L2 命中 |
|---|---|---:|---:|---:|---:|
| CPU F | Render Color | 52.85 | 70.72 | 55.92 | 61.35 |
| CPU F+ V00 | FillLightGrid | 31.44 | 87.00 | 0.00 | 45.91 |
| CPU F+ V00 | Render Color | 42.40 | 51.44 | 35.71 | 61.64 |
| CPU F+ V03 | FillLightGrid | 34.39 | 87.51 | 0.00 | 45.84 |
| CPU F+ V03 | Render Color | 42.82 | 52.15 | 36.76 | 61.86 |
| CPU F+ V10 | FillLightGrid | 21.91 | 80.12 | 0.00 | 47.90 |
| CPU F+ V10 | Render Color | 43.83 | 53.63 | 37.42 | 62.14 |
| All F+ | FillLightGrid | 33.53 | 88.30 | 0.00 | 49.76 |
| All F+ | Render Color | 40.76 | 47.39 | 32.58 | 67.77 |
| Cull F+ | FillLightGrid | 33.43 | 88.54 | 0.00 | 50.66 |
| Cull F+ | Render Color | 43.33 | 51.99 | 34.72 | 67.78 |

- `FillLightGrid` 位于主深度之后、SSAO 之前，`Render Color` 属于 Main Render，透明绘制在主颜色和天空之后。Forward 的事件表没有分块剔除。两条间接路径有 GPU Build 和 GPU Draw 子事件，均未重复计入主颜色。All 为 Indirect All，Cull 为 GPU Cull。具体命令数由独立 GPU Verify 回读复核，阶段表本身不能证明逐条绘制数量。
- 采用导出表的 `sm__throughput`、`tpc__warps_active_shader_*_realtime`、`tpc__warp_launch_cycles_stalled_shader_*_reason_register_allocation`、`lts__average_t_sector_op_read_realtime_hit_rate`。可观测的是时间内的活跃 Warp 占比，未获得静态寄存器数量、直接的原子争用和分组屏障等待计数。不能据此将差异完全归因于某个硬件瓶颈。
- 时钟由外部 D3D12 设备控制，Nsight 保持原策略。按从工具启动到导出完成的保守区间，所有已记录的时钟样本均为核心 1470 MHz、显存 7000 MHz。最大采样间隔 669 ms。六份会话在工具启动阶段均有超过 250 ms 的间隔，索引保留 `valid_clock=0` 标记，未用这些会话做同频排名。工具停止进程时未执行应用的关停导出，未取得和每个捕获帧严格配对的 UTC。NVML 样本不能证明每个瞬间的频率。
- CLI 在原生文件保存、官方导出成功并终止目标后报告连接关闭，退出码为 0。验证了原生解析和导出，没有通过 GUI 逐绘制检查。六份表中均取得上传、深度、主颜色和透明事件。原始导出包 `*-export.zip` 保留工具内部命名，含参数、事件、帧和分阶段硬件计数。分析器会引入额外开销，所有采集单独执行，均不进入整帧统计或配置选择。
