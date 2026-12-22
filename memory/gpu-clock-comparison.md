---
name: gpu-clock-comparison
description: 统一 GPU 频率策略并验证采样时钟，区分渲染路径收益与动态频率变化。
metadata:
  type: rule
---

# GPU 性能对照

## 规则与事实

跨提交、跨绘制路径归因时，在同一块 GPU 上使用相同的稳定功耗策略，并用实测的核心和显存频率验收。默认动态频率的测试单独报告，表示日常运行表现。

## Why

相同的 Profile 配置名不能保证 GPU 功耗策略相同。提交 `45e5d998` 将 `SetStablePowerState(TRUE)` 的调用条件从非 Release 改为仅 Debug。GPU 吞吐会影响 CPU 提交和 Present 等待，CPU Render 的变化也可能受频率影响。

## How to apply

1. 对照各版本 `MiniEngine/Core/GraphicsCore.cpp` 的实际构建条件，核对分析器是否控制时钟。固定显卡、驱动、场景、相机、分辨率和 VSync，确认绘制路径后预热。
2. 做同频对照时，先确认 Windows 开发者模式已开启。可在同一适配器上用临时 D3D12 设备调用 `SetStablePowerState(TRUE)`，检查返回值并保持设备存活。测试结束或异常退出时撤销本次请求并释放设备，复核恢复后的频率。未启用开发者模式时不要调用该接口。
3. 每段采样同步记录带时间戳的核心频率、显存频率、温度和功耗。NVIDIA 显卡可用 NVML。按实际测量窗口裁剪日志，记录样本数及频率最小值、均值、最大值。只有各组核心和显存的样本都稳定且组间相同，才标为同频。目标频率由实测确定，不沿用其他设备的 MHz 数值。
4. 若时钟不匹配、采样缺失或无法确认覆盖时段，保留原始数据并标明限制，重测后再做同频归因。无分析器、Nsight Graphics 和 Systems 各自验证，不能互相代替。把时钟日志、开关结果、逐帧 CSV 和抓帧一并归档。
