# Indexed 与 Meshlet 几何后端的模块重构

## Why

[ADR 0005](../../../docs/adr/0005-geometry-backends.md) 将传统顶点与索引绘制（Indexed）和基于网格小块的 Mesh Shader 绘制（Meshlet）定义为并列后端，但目前只有 Meshlet 拥有独立的图形管线和间接提交模块。修改 Indexed 命令格式需要进入公共调度器，修改 Meshlet 核验资源还要追踪核验器和提交器双方，因此一次后端内的改动容易影响另一条路径。

## What Changes

- 保留场景、CPU 直接绘制和 GPU 间接绘制三层现有调度职责。分别提取 `IndexedPipeline` 和 `IndexedSubmission`，与现有 Meshlet 模块并列。两个后端的直接绘制各有独立函数，继续共用收集和排序。
- 用带类型的几何资源引用初始化后端。公共管线选择保留完整顶点属性，后端自己决定哪些属性参与管线缓存。集中重复的像素着色器选择，保留各自的顶点输入、命令布局与着色器特化。
- 分清实例分组输入、GPU 缓冲和核验借用数据的生命周期。只对 Meshlet 几何表修正末尾复制的字节范围，消除核验器对提交器的反向控制。
- 以本地 `6a3ccc7d` 为基线，对每条路径分别核对调用顺序、绘制命令和整帧成本。重构不得增加普通帧的资源分配、场景遍历、逐对象分派、GPU 工作或同步等待。保留两条间接路径各自的算法和性能优化。

## Capabilities

### New Capabilities

无。该变更只调整已有代码的职责和内部接口，按纯重构配置 `skip_specs: true`。验收条件见 [设计](design.md) 和 [任务](tasks.md)。

### Modified Capabilities

无。几何选择、绘制模式、回退、光照、单帧核验、模型缓存兼容性及 GPU 数据格式保持现状。[光照主规格](../../specs/forward-lighting/spec.md) 和 [Mesh Shader 在途规格](../add-mesh-shader-rendering/specs/geometry-pipelines/spec.md) 仍提及已由 `19987399` 移除的 Indirect All。本变更只覆盖本地 CPU 与 GPU Cull 两档，旧规格的协调另行处理。

## Impact

| 范围 | 主要影响 |
| --- | --- |
| `MiniEngine/Rendering` | 调整 SceneRenderer 初始化、RenderScene 上传、CpuRenderer 和 GpuDrivenRenderer 的职责。提取 Indexed 管线与提交，收窄 Meshlet、诊断和公共数据接口。更新 Rendering 工程及筛选器。 |
| `MiniEngine/Model` | 不改动。模型上传接口统一移出此次重构，保留已有资源交接和分配时机。 |
| 应用及验证 | 保持现有菜单、日志、计时区间和场景运行方式。用 Profile 和 Bistro 对照重构前后的同一路径。 |

不新增运行时框架、第三方依赖或着色器入口。缓存重建失败时的回退、缺少 UV1 时的采样、放大着色器的 Wave 假设、核验管线创建失败策略以及模型转换峰值内存均单列为原评审遗留项，详见设计中的范围说明。
