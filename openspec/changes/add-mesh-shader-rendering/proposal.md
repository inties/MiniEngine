## Why

传统索引绘制（Indexed）按整个网格实例判断可见性，首版 Mesh Shader 在实例剔除后继续筛选更小的三角形组（Meshlet），使 Bistro 默认机位主视图在此基础上再少处理 11.78% 的三角形，但同频补测中整帧 CPU 和 GPU 分别多用 0.1623 ms 和 0.2183 ms。[分段计时](../../../profile-result/2026-12-27-Bistro-Meshlet/README.md)显示，大部分新增 GPU 时间花在绘制前组织这些小组上，所以本次首先改变提交过程，再减少绘制时的查表和顶点读取。

## What Changes

**核心决策是保留实例分组，把 Meshlet 剔除移到绘制时。** 加载场景时，渲染器已经知道哪些实例使用同一几何、哪些绘制命令可以共用同一套管线状态（PSO）。每帧只需决定哪些实例可见，以及它们各自有哪些 Meshlet 值得绘制。

- **GPU Cull** 沿用已有分组。实例剔除直接更新预先排好的命令，每个 PSO 批次只调用一次 `ExecuteIndirect`，其中可以有多条网格调度命令 `DispatchMesh`。空组保留原位，工作量为零。
- **局部剔除** 由放大着色器（AS）筛选 Meshlet，每个 AS 线程组只把结果交给自己启动的网格着色器（MS）线程组。取消逐帧展开、全局 Meshlet 可见列表和再次分批。主深度和主颜色共享实例结果，分别细剔除，阴影独立处理。对照单实例和组内跨实例两种 AS 分配方式。
- **CPU** 按排序结果逐对象绘制，对与 GPU Cull 相同的候选使用 AS 进行局部剔除，直接传入变换编号。**Indirect All** 跳过两级剔除和 AS，用于测量完整几何的绘制成本。透明物体和含蒙皮的整个模型仍由 CPU 直接启动 MS。

**第二个决策是让着色器直接读到所需数据。** 可见实例记录直接携带变换和材质编号。转换模型时按 Meshlet 连续存放顶点，把位置与其他属性分开，这样纯深度绘制可以只读位置。对象读取、几何解码与顶点处理分别维护，数值精度和三角形编码不变。

**验收要求**

 [上轮优化](../../../profile-result/2026-12-27-Bistro-Meshlet-Fusion/README.md)减少了准备时间和部分绘制指令，尚未证明整帧胜出。功能验收只核对 Bistro 中 Indexed 和 Meshlet 分别使用 CPU Culling 和 GPU Driven Culling 的四种组合。性能验收只比较其中实际启用 GPU Cull 的两组，使用同一份 Profile 可执行文件，保持同频、同画质。**Meshlet + GPU Cull 的整帧 CPU 和 GPU 耗时必须同时严格低于 Indexed + GPU Cull。** 持平、只改善一项或证据不足均不通过。

## Capabilities

### New Capabilities

- [`geometry-encodings`](specs/geometry-encodings/spec.md) 规定双编码、连续顶点布局、独立重建与兼容规则。
- [`geometry-pipelines`](specs/geometry-pipelines/spec.md) 规定两种几何与三档提交的选择、直接绘制、视图生命周期和回退。
- [`meshlet-culling`](specs/meshlet-culling/spec.md) 规定实例组间接命令、AS 细剔除、全量对照、可见性核验和整帧验收。

### Modified Capabilities

- [`forward-lighting`](specs/forward-lighting/spec.md) 规定切换几何或提交方式不改变光照。保留已有光照算法，功能验收固定使用默认的 Forward+。

## Impact

**BREAKING**　仅将 v15 文件中的 Meshlet 专用编码从 1 升至 2。旧 Meshlet 缓存需从源模型重新生成。公共文件头、Indexed 编码和 v14 读取保持兼容。无源且仅有旧 Meshlet 缓存的部署须先取得新版缓存。

改动集中在 `MiniEngine/Rendering` 的提交、着色器和诊断，`Core` 的管线创建，以及 `Model` 的转换和缓存校验。转换工具与应用共用编码实现，需要随缓存同步更新。沿用 DirectXMesh 和 DXC，保留默认 Indexed + CPU、场景语法、已有硬件回退和 Indexed 间接命令格式。

[设计](design.md)延续 [ADR 0002](../../../docs/adr/0002-gpu-pipeline-batches.md) 的按管线提交和 [ADR 0005](../../../docs/adr/0005-geometry-backends.md) 的双后端边界。[任务清单](tasks.md)区分已经交付的首版与本次待实施内容。
