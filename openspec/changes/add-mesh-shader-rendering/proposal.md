## Why

MiniEngine 只对整个网格实例做视锥测试。Bistro 的大网格即使只有一角进入主视图，深度和颜色阶段也会处理其全部索引，需要让 GPU 在实例内部进一步筛掉整组位于视锥外的三角形。

## What Changes

- 保留 Indexed 索引管线，增加 Mesh Shader 管线。Meshlet 是一组使用局部顶点编号、拥有独立包围球的三角形。两种几何分别编码、加载、上传和绑定，共享同一场景的逻辑几何身份、姿态和材质。
- 让几何选择与现有 CPU、Indirect All、GPU Cull 三档提交独立。CPU 可直接提交两种几何，GPU 可为两种几何生成间接命令。支持实例化及运行时往返切换。
- Meshlet 间接路径复用实例剔除，在实例内部再做 Meshlet 视锥剔除。按阶段和管线状态汇集不同实例、不同模型的工作，在一次调度中访问独立的模型缓冲。
- 深度和颜色共享主视图可见结果，阴影单独计算。透明与含蒙皮模型继续由 CPU 调度，使用当帧选中的几何后端。保留传统绑定、着色、光照选择和默认行为。
- 分别检查实际命令、可见集合、渲染结果、显存和耗时。成功标准是能正确减少视锥外的几何工作量，帧率收益由实测判定。

## Capabilities

### New Capabilities

- `geometry-encodings` 规定两种独立模型缓存、逻辑几何映射、版本兼容与资源生命周期。
- `geometry-pipelines` 规定两种几何和三种提交的组合、直接绘制、实例化、视图、切换和回退。
- `meshlet-culling` 规定两级可见性、跨模型间接提交、容量边界与核验。

### Modified Capabilities

- `forward-lighting` 将现有三种提交的光照兼容性覆盖扩大到两个几何后端，保留现有光照算法。

## Impact

涉及 Model、ModelConverter、Rendering、Core、Application 的构建、使用说明和诊断。沿用 DirectXMesh 与 DXC，Mesh Shader 按设备能力启用。新缓存独立发布，已有 v14 缓存仍能启动传统路径。即时切换增加几何磁盘用量和常驻显存。无需复制 Bistro 源资产或改变场景语法。

本提案延续 [ADR 0002](../../../docs/adr/0002-gpu-pipeline-batches.md) 的按管线分批原则。未归档提案中只允许 v14、仅按网格测试和仅生成索引命令的适用范围见 [设计](design.md)。不引入遮挡剔除、LOD、工作图或新的光照算法。
