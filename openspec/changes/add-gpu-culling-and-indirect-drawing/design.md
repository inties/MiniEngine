## Context

**MiniEngine 间接绘制与 GPU 视锥剔除**

**首要验收条件**。对支持的对象，CPU 录制帧命令时只知道各阶段有哪些兼容管线批次及其容量。GPU 逐实例做视锥测试，给出可见 ID、实例数、实际绘制参数和批次命令数。图形队列直接执行这些结果。改变相机时，CPU 无需得到可见集合，也无需为每个对象选择材质或记录 Draw。

本变更取代已作废的 `add-gpu-driven-instancing` 规划。实现以[主规格](specs/gpu-culling-indirect-drawing/spec.md)、[几何共享规格](specs/shared-model-geometry/spec.md)和下述契约为准。[旧草案](../../../docs/gpu-driven-rendering.md)和 [ADR 0001](../../../docs/adr/0001-gpu-driven-indirect-batches.md)仅提供历史背景，其单模型入口、0/1 标记、逐材质分批、60 字节命令不能直接沿用。运行时重构的 `scene-rendering` 规格约束原 CPU 路径。此变更新增独立编译的 GPU 变体，明确放宽其不透明距离顺序，保留 CPU 排序和既有主画面着色策略。两项变更归档时保留此适用范围区别。

**基线**。正式入口是 `MiniEngine/MiniEngine.slnx`。当前 [EngineApp](../../../MiniEngine/Application/EngineApp.cpp) 加载固定场景、更新 CPU 姿态。[SceneRenderer::Render](../../../MiniEngine/Rendering/SceneRenderer.cpp) 上传每个模型实例的节点变换，主相机和阴影分别遍历场景。[Renderer::SubmitModel、MeshSorter](../../../MiniEngine/Rendering/Renderer.cpp) 将局部球变换到观察空间，CPU 测试、排序、绑定材质和几何，最后逐 `Mesh::Draw` 调用 DrawIndexed。当前已有视锥剔除，迁移到 GPU 本身不应减少通过同一测试的对象。

**阅读入口**　[执行链](#flow) · [间接协议](#abi) · [对象与组](#objects) · [分批](#bins) · [剔除](#cull) · [Wave 与命令生成](#wave) · [推演](#example) · [Bindless](#bindless) · [调度](#schedule) · [模块接口](#api) · [资产](#assets) · [验收](#accept)

## Goals / Non-Goals

- **完成边界**。主深度、主不透明颜色和太阳阴影均由 GPU 生成索引实例化命令，覆盖普通不透明与 Alpha Test。单个实例、全部可见、完全不可见、多模型和多 Draw 使用同一协议。CPU 回读只允许用于显式验证。
- **三项不同的收益**。GPU 剔除减少 CPU 遍历和排序。实例化减少同几何的实际 Draw。Bindless 与管线分批减少 CPU 材质绑定及间接调用。分别统计，禁止用其中一项代替另外两项或整帧收益。
- **首版边界**。传统 VS/PS、图形队列、固定场景拓扑、节点可运动。主视图和一个阴影视图。透明混合走 CPU。含蒙皮的模型整体回退。关闭独立深度预通过时整帧走 CPU。保留 ModelViewer、GM、性能面板、场景格式与后处理。暂不实现 HZB 遮挡、LOD、流式增删、Mesh Shader、异步计算或全局几何池。

## Decisions

<a id="flow"></a>

### 1. CPU 和 GPU 的执行边界

```text
场景加载（CPU，一次）
  共享 Model + 独立 ModelInstance → 对象表、实例组、变换区间、全局材质表
  每组每个索引范围 × 参与阶段 → 命令模板 → 按 PSO 分批并分配容量

一帧（CPU 只上传一次变换，记录以下 GPU 工作）
  主相机 CullInstancesCS ──→ main.visibleIDs + main.instanceCounts
    ├─ BuildDrawCommandsCS(Depth)  → depth.args  + depth.commandCounts
    └─ BuildDrawCommandsCS(Opaque) → opaque.args + opaque.commandCounts
  Depth 逐批 ExecuteIndirect → SSAO
  阴影 CullInstancesCS ────→ shadow.visibleIDs + shadow.instanceCounts
    └─ BuildDrawCommandsCS(Shadow) → shadow.args + shadow.commandCounts
  Shadow 逐批 ExecuteIndirect
  Opaque 逐批 ExecuteIndirect → 天空盒 → CPU 透明 → 原后处理
```

一帧正常 GPU 模式有两次逻辑 Cull、三次逻辑 Build。每次逻辑调度可按设备限制拆成多个 Dispatch。深度与颜色的 VBV、PSO 和批次排序不同，故共用一次 Cull，分别 Build。阴影相机必须独立剔除。此处只画支持的几何，混合回退和调试分支见第 9 节。

| 单位 | 含义 | 计数或索引的用途 |
|---|---|---|
| Object | 一个 ModelInstance 中的一条 Mesh 引用，可含多个 Draw | ObjectID 是按组排好后的场景对象表下标 |
| InstanceGroup | 几何和绘制范围相同、各阶段管线兼容的一组 Object | GroupID 索引该视图的可见实例数 |
| Draw 模板 | 一个组中的一条索引范围在一个阶段的候选命令 | 非空组每个模板生成一条实际命令 |
| Bin / PipelineBatch | 同阶段内可以连续执行、无需改变外部状态的命令集合 | BatchID 是阶段内下标，索引该阶段的命令数 |
| 可见实例 | 某组本视图通过测试的一个 Object | 组内位置由 SV_InstanceID 提供，映射回 ObjectID |

**两次压紧各自解决一个问题**。第一次把可见对象 ID 写成各组连续前缀，供 VS 访问。第二次把非空组的 Draw 模板写成各批连续前缀，供命令处理器执行。一个组可以跨多个 Wave，单个剔除线程不知道组的最终 InstanceCount，所以不能直接用该线程生成最终实例化命令。全局 Mask 还需构建实例映射，单一全局追加列表还需按几何重排。这里不保留两者，也不需要间接 Dispatch。

<a id="abi"></a>

### 2. 间接绘制协议

#### 2.1 图形命令签名

复用 [CommandSignature](../../../MiniEngine/Core/CommandSignature.cpp) 和 [GraphicsContext::ExecuteIndirect](../../../MiniEngine/Core/CommandContext.h)。下列为接口约定，图形根参数 0 固定为顶点阶段的 `visibleBase`。三阶段使用同一个图形根签名和命令签名。

```cpp
CommandSignature signature(4);               // 生命周期覆盖全部提交
signature[0].Constant(0, 0, 1);              // 根参数、目标 DWORD 偏移、数量
signature[1].VertexBufferView(0);            // IA slot 0
signature[2].IndexBufferView();
signature[3].DrawIndexed();
signature.Finalize(&gpuGraphicsRoot);
```

**字节协议**。CPU 模板和 GPU 输出均按 14 个 uint32、56 字节存放。推荐 `uint32_t words[14]`，用 memcpy 写入定长视图和参数，避免把未对齐的 64 位字段映射成 C++ 指针。断言 UINT 为 4 字节、VBV/IBV 各 16、DRAW_INDEXED 为 20、命令为 56。不得在根常量后按 8 字节自动填充。

| 字节偏移 | DWORD | 内容 | 来源 |
|---|---|---|---|
| 0 | 0 | visibleBase | group.firstObject，单位为 ID 元素 |
| 4、8 | 1、2 | VBV.BufferLocation 低高位 | Model 数据缓冲 GPU 地址 + 阶段顶点偏移 |
| 12、16 | 3、4 | VBV.SizeInBytes、StrideInBytes | 阶段视图 |
| 20、24 | 5、6 | IBV.BufferLocation 低高位 | 同一模型基址 + ibOffset |
| 28、32 | 7、8 | IBV.SizeInBytes、Format | ibSize、扩为 uint32 的 DXGI_FORMAT |
| 36 | 9 | IndexCountPerInstance | draw.primCount，实际为索引数 |
| 40 | 10 | InstanceCount | 模板置 0，Build 覆盖为该组可见数 |
| 44 | 11 | StartIndexLocation | draw.startIndex，单位为索引 |
| 48 | 12 | BaseVertexLocation | draw.baseVertex 的 INT 位模式，单位为顶点 |
| 52 | 13 | StartInstanceLocation | 固定 0，禁止与 visibleBase 重复相加 |

VBV、IBV 从 Mesh 范围起点开始，不二次叠加 startIndex 和 baseVertex。颜色用 vbOffset / vbSize / vbStride，深度及阴影用 vbDepthOffset / vbDepthSize，非蒙皮普通步长 12、镂空步长 16。GPU 不计算或修改几何的 64 位地址。

#### 2.2 CPU 录制边界

每阶段先设置 RT/DSV、viewport、scissor、拓扑、图形根签名、两种描述符堆、全局表和本视图 SRV/CBV。每批只改外部共享状态。参数顺序采用 MiniEngine 封装。

```cpp
for (uint32_t b = 0; b < pass.batches.size(); ++b) {
    const auto& bin = pass.batches[b];
    ctx.SetPipelineState(psos[bin.psoID]);
    ctx.ExecuteIndirect(signature, pass.args, 56ull * bin.firstCommand,
                        bin.capacity, &pass.commandCounts, 4ull * b);
}
```

`capacity` 是 MaxCommandCount，不能传入对象数或当帧可见数。每个候选批次容量大于零，即使本帧计数为零仍然录制调用。没有模板则没有批次。偏移均为 4 字节倍数，最大访问终点必须在资源内，不能依赖 API 截断掩盖越界。命令不能切 PSO 或描述符表。执行后签名所改的根常量及 VBV/IBV 会复位，后续直接绘制自行重绑。详见 [Indirect Drawing](https://learn.microsoft.com/en-us/windows/win32/direct3d12/indirect-drawing) 和 [ExecuteIndirect](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-executeindirect)。

<a id="objects"></a>

### 3. GPU 数据、分组与索引

#### 3.1 统一数据布局

以下记录是上传协议。C++ 使用固定宽度整数、普通浮点数组和偏移断言，HLSL 使用相同顺序。除特殊注明外，索引为零基 uint32，表中尺寸均为字节。`N` 为 GPU 对象数，`G` 为实例组数，`T` 为全部实例的节点数，`M` 为去重 Model 的材质总数。`Dₚ`、`Bₚ` 分别为阶段 p 的候选 Draw 数和批次数。

| 资源与容量 | 元素步长 | 字段及字节偏移 |
|---|---:|---|
| Objects[N] | 32 | 0 float4 localSphere(x,y,z,r)，16 transformIndex，20 materialIndex，24 groupID，28 保留 0 |
| Groups[G] | 8 | 0 firstObject，4 objectCount |
| Transforms[T] | 256 | 0 World 的四个 float4，64 WorldIT 的三个 16 字节向量，112 起填充，沿用 MeshConstants |
| Materials[M] | 64 | 0 float4 baseColorFactor，16 float3 emissiveFactor，28 float normalTextureScale，32 float2 metallicRoughnessFactor，40 flags，44 textureBase，48 samplerBase，52 起三个保留 uint |
| DrawItemsₚ[Dₚ] | 8 | 0 groupID，4 batchID，元素下标就是模板号 |
| Templatesₚ[Dₚ] | 56 | 第 2 节命令，全阶段按各自批次顺序排列 |
| BinRangesₚ[Bₚ] | 8 | 0 firstCommand，4 capacity，均以命令为单位 |
| VisibleIDsᵥ[N] | 4 | ObjectID，视图 v 为 Main 或 Shadow |
| InstanceCountsᵥ[G] | 4 | 每个组在该视图的可见对象数 |
| Argsₚ[Dₚ] | 56 | 完整间接命令，每批只消费有效前缀 |
| CommandCountsₚ[Bₚ] | 4 | 每个批次的实际绘制命令数 |

只读记录按上述步长经根 SRV 读，C++ 可用 ByteAddressBuffer 持有底层字节。Shader 对结构记录用 StructuredBuffer，对变换、模板和计数用 ByteAddressBuffer，写侧用 RWByteAddressBuffer。VisibleIDs 写侧按字节写，VS 可按 `StructuredBuffer<uint>` 读。Args 用 IndirectArgsBuffer。不用隐式 Append counter。原始上传源按 16 字节对齐并为 SIMD 末尾读取补齐，逻辑数不含填充。分配前用 64 位检查乘积、区间和 uint32 字节寻址上限，超限报告原因并回退，零元素跳过分配和引用。

**InstanceGroup 的生命周期**。分组期间的 CPU 记录保存代表 Mesh、所属 Model、各阶段 PSO 编号和待拼接的成员。GPU 上的 `InstanceGroup` 仅为 Groups 表中的 `{firstObject, objectCount}`。静态几何和各 Draw 已展开到 Templates，动态计数在各自视图内。`objectCount` 是容量，永不被剔除线程修改。每个视图的实例缓冲就是 `VisibleIDs`，不存矩阵，也不作为 IA 实例顶点流绑定。

```text
objectID = 组的 firstObject + 初始化时的成员序号
groupID  = Objects[objectID].groupID
slot     = Groups[groupID].firstObject + 本视图分配的组内可见序号
VisibleIDs[slot] = objectID
command.visibleBase = Groups[groupID].firstObject
command.InstanceCount = 当前视图的 InstanceCounts[groupID]
```

CPU 独有的 `PipelineBatch{uint32 psoID, firstCommand, capacity}` 与对应 BinRanges 来自同一遍扫描。PSO 索引、Model 指针和 CPU 候选引用不序列化。模型资源、实例拓扑、PSO 和描述符位置在本次场景生命周期内稳定。

#### 3.2 初始化算法

1. 按 `Scene::GetInstance(i)` 的次序累加每个 ModelInstance 的节点数，得到 `transformBase[i]`。同一 Model 的两次引用分配不同节点区间。按 Model 首次出现顺序分配 `materialBase[model]`，相同 Model 只注册一次，不能按局部材质号跨模型查找。
2. 通过 `Model::ForEachMesh` 遍历变长记录。预先按模型判断蒙皮，存在骨骼或蒙皮 Mesh 时将整份模型引用归到 CPU。其余模型的 AlphaBlend 只进 CPU 透明子集，AlphaTest 留在 GPU。保留 CPU 子集的实例序号及只读 Mesh 引用，GPU 模式下免去再次遍历完整模型筛透明。拓扑固定期间引用保持有效。
3. 为支持的 Mesh 解析三阶段实际 PSO。实例组键为 `(Model 身份, vbOffset/Size/Stride, vbDepthOffset/Size, ibOffset/Size/Format, 有序 Draw 三元组序列, Depth/Opaque/Shadow 的 PSO 身份)`。按字段比较，哈希碰撞后做完整相等判断。材质编号、节点变换、距离均不入键。节点变换不同仍能合组，不同 Model 同数值偏移绝不能合组。阶段组合共同入键让两主阶段共享列表，允许深度比理论极限多几组。
4. 用临时哈希表查找组键，首次出现分配连续 GroupID，按 ID 顺序保存各组成员和代表 Mesh。每个成员保存局部球、`transformBase[i]+mesh.meshCBV`、`materialBase[model]+mesh.materialCBV`、GroupID。禁止用裸 GPU 地址作为长期组键。
5. 按 GroupID 依次拼接成员到 Objects。`firstObject[g] = Σ(h<g) objectCount[h]`，最终下标就是 ObjectID。输入和每个视图的可见输出共用同一组边界，组内成员数之和等于 N。无需第二份候选 ID 表。每个 Object 恰属一组，多个子网格可共享一个节点变换。
6. 用每组代表 Mesh 建立各阶段模板并分批。完成后释放临时组键和成员数组，`GpuDrivenRenderer` 不保留额外诊断用 CPU 副本或对象映射表；显式诊断帧直接回读静态表并按 `SceneTransforms.transformBase` 对照当帧节点世界矩阵，正常帧不读回 GPU 结果。

<a id="bins"></a>

### 4. Binning 的分类规则与命令区间

**本方案采用 CPU 预分类、GPU 帧内按批压紧**。每个渲染阶段单独生成表。InstanceGroup 决定“一条 Draw 复用哪些实例”，Bin 决定“一次 ExecuteIndirect 能提交哪些 Draw”。实例组要求共享几何，批次允许切换几何。颜色 PSO 变化不要求阴影新增对应的材质批次。

| 阶段 | 兼容条件和实际状态 | 每条命令改变的状态 |
|---|---|---|
| Depth | 主 DSV 格式、写深度、无 RTV。普通与 Alpha Test 用相应深度布局和 Shader | 可见起点、深度 VBV、IBV、Draw 参数 |
| Shadow | 太阳阴影 DSV、阴影偏置，普通及镂空分别继承原阴影光栅状态 | 同深度，实例数来自阴影视图 |
| Opaque | 场景 RTV 和只读主 DSV、深度相等测试。按着色器变体、布局和双面状态区分 | 可见起点、颜色 VBV、IBV、Draw 参数 |

每阶段根签名、拓扑、全局堆、视口及 RT/DSV 固定，故本阶段按**实际 GPU 变体 PSO** 分批。若将来出现额外的共享状态差异，需拆分阶段或扩充批次键。PSO 以最终管线身份去重并按初次使用编号。禁止按材质、源文件、模型实例或场景分块额外拆批，禁止把 PSO 个数写死为 Bistro 的两类。

```text
for pass in Depth, Opaque, Shadow:
    rows = []
    for group in Groups:
        for drawIndex in [0, group.representative.numDraws):
            rows += (passPSO[group], group.id, drawIndex, makeTemplate(...))
    sort rows by (psoID, groupID, drawIndex)
    for each maximal run [a,e) of equal psoID:
        b = batches.size
        batches += (psoID, firstCommand=a, capacity=e-a)
        binRanges += (a, e-a)
        for i in [a,e):
            drawItems[i] = (rows[i].groupID, b)
            templates[i] = rows[i].template
```

加载时决定的是分类、固定起点和容量。每帧由 GPU 产生的 `commandCounts[b]` 决定有效前缀长度。`Σ capacity = Dₚ`，不是给每个批次各留 Dₚ 条。旧缓存中没有共享几何时，组可能都是单例，这条链路仍应正确。

**参考实现的适用范围**。本机 `E:\repos\D3D12_Research` 里有两种不同的寻址方法。

- **传统 VS**。`Resources/Shaders/ParticleSimulation.hlsl` 把存活粒子编号写入 NewAliveList，再将粒子数写入固定 DrawArgs 的 InstanceCount。`Source/Renderer/Techniques/GpuParticles.cpp` 间接执行一条非索引 Draw，`ParticleRendering.hlsl` 的 VSMain 用 `AliveList[SV_InstanceID]` 查原始记录。这里复用 ID 间接寻址，增加每组 visibleBase，并为不同索引范围分别写 DrawIndexed。粒子存活判定不等同于实例视锥测试。
- **Mesh Shader**。`Resources/Shaders/MeshletBinning.hlsl` 用 ClassifyMeshletsCS 计数、AllocateBinRangesCS 算动态偏移、WriteBinsCS 填索引。`Source/Renderer/Techniques/MeshletRasterizer.cpp` 按固定 `16 * binIndex` 提交一条 DispatchMesh，`MeshletRasterize.hlsl` 从记录的 .w 加载动态列表起点。那里几何寻址由 Mesh Shader 完成，其逐像素 Visibility Buffer 也与这里的可见对象 ID 不同。这里的传统绘制由命令处理器先读每条不同的 VBV/IBV/索引范围，CPU 录制时必须给出 ArgumentBufferOffset。采用容量前缀和固定每批起点，避免 GPU 动态起点回读，保留 GPU 动态命令数。新增材质通常只改变数据，新增不兼容 Shader 或状态才产生新批次。

<a id="cull"></a>

### 5. CullInstancesCS 的输入、测试与输出

两套 Compute 根签名单独创建，使用 `gfxContext.GetComputeContext()` 在同一图形命令列表上调度。所有 Compute 资源在 space0，根槽按表中顺序，根 CBV 通过 SetDynamicConstantBufferView 上传。Buffer 直接使用 SetBufferSRV/UAV 绑定 GPU 地址，避免切换材质堆。

| 根槽 | Cull 绑定 | Build 绑定 |
|---:|---|---|
| 0 | b0 CullConstants | b0 BuildConstants |
| 1 | t0 Objects，结构 32 | t0 DrawItems，结构 8 |
| 2 | t1 Groups，结构 8 | t1 BinRanges，结构 8 |
| 3 | t2 Transforms，原始 | t2 Templates，原始 |
| 4 | u0 VisibleIDs，原始 | t3 InstanceCounts，原始 |
| 5 | u1 InstanceCounts，原始 | u0 Args，原始 |
| 6 | 无 | u1 CommandCounts，原始 |

- CullConstants 字节 0 为四个 uint：`objectCount, dispatchBase, forceAll, 0`。字节 16 起放 4 个 float4 观察矩阵列，字节 80 起为 6 个 float4 平面，逻辑大小 176。BuildConstants 为 `uint4(templateCount,dispatchBase,0,0)`，逻辑大小 16。CPU 结构 16 字节对齐，CBV 子分配按 256 字节对齐。
- 两个入口均 `[numthreads(64,1,1)]`，`i=dispatchBase+SV_DispatchThreadID.x`，越界立即退出。每次最多 65535 个 x 组，分段基址每次增加 65535×64，最后一段向上取整。分段之间不重置计数，前后相关 UAV 访问加屏障。总数为零不调度。
- 每逻辑视图开始前清 G 个计数。可见槽按 `firstObject + localRank` 写入对象 ID，字节地址为该值乘 4。不要把 groupID、节点序号或模型内的 Mesh 序号写成 ObjectID。

**几何测试**。对应 [SubmitModel](../../../MiniEngine/Rendering/Renderer.cpp) 与 [Frustum::IntersectSphere](../../../MiniEngine/Core/Math/Frustum.h)。CPU 从各自相机取 GetViewMatrix 和 GetViewSpaceFrustum 的 Near、Far、Left、Right、Top、Bottom 六个 GetFrustumPlane，按 Vector4 原值上传，w 为带符号常数项，禁止混用世界空间平面、阴影纹理矩阵或额外归一化。

```text
affine(C, p) = C[0].xyz*p.x + C[1].xyz*p.y + C[2].xyz*p.z + C[3].xyz
W[k] = asfloat(Transforms.Load4(256*object.transformIndex + 16*k)), k=0..3
centerWS = affine(W, object.localSphere.xyz)
scale2   = max(dot(W[0].xyz,W[0].xyz), dot(W[1].xyz,W[1].xyz), dot(W[2].xyz,W[2].xyz))
radiusWS = object.localSphere.w * sqrt(scale2)
centerVS = affine(View, centerWS)
visible  = forceAll || all six planes satisfy dot(plane.xyz,centerVS)+plane.w+radiusWS >= 0
```

按 MiniEngine 的 X/Y/Z/W 基向量存储顺序直接读取，平移来自第 4 个向量。只对中心做观察变换。相切通过，不能用裁剪空间 w 代替半径。CPU 对照和 GPU 保持相同最大轴规则，含剪切的变换不在本次另改判据。阳光视图使用更新后的 ShadowCamera 的观察矩阵和视锥。该算法只判视锥，不宣称排除了被遮挡对象。

**Cull 的写入分支**。以下下标均以元素为单位。`forceAll` 只跳过六平面判定，保留与剔除模式相同的计数和写入。这里的 `i` 是带分段基址的 ObjectID。

```hlsl
if (i >= objectCount) return;
GpuObject obj = Objects[i];
uint g = obj.groupID;
InstanceGroup group = Groups[g];
bool keep = forceAll != 0;
if (!keep) keep = IntersectsViewFrustum(obj);
if (group.objectCount == 1)
{
    InstanceCounts.Store(4 * g, keep ? 1u : 0u);
    if (keep) VisibleIDs.Store(4 * group.firstObject, i);
    return;
}
if (!keep) return;
uint rank = ReserveOne(g);               // 写 InstanceCounts
VisibleIDs.Store(4 * (group.firstObject + rank), i);
```

单成员组只有一个写者，直接写入。多成员组中未通过者不参加分配，其他线程以 groupID 聚合同一计数器，用第 6 节算法返回组内相对槽。不同 Wave 通过原子预留互斥区间。最终 `0 ≤ InstanceCounts[g] ≤ Groups[g].objectCount`。

<a id="wave"></a>

### 6. Wave 聚合和 BuildDrawCommandsCS

**共同原语**。分键循环沿用参考仓库 `MeshletBinning.hlsl::WriteBinsCS` 的思路，预留逻辑对应 `WaveOps.hlsli` 的等长追加。这里一个 lane 指 Wave 中的一个执行线程。两处追加每个有效 lane 都恰好写一个元素。下例是 HLSL 伪代码，Counter 指当前阶段的 RWByteAddressBuffer。Wave 调用只统计所在分支的活跃 lane。先排除越界、不可见或空组线程，再进入此函数。若编译器不允许以这种形式传资源，可在两个入口用同一 include 展开，保持语义不变。

```hlsl
uint ReserveOne(uint key)
{
    uint slot = 0;
    bool pending = true;
    while (WaveActiveAnyTrue(pending))
    {
        if (pending)
        {
            uint chosen = WaveReadLaneFirst(key);
            if (key == chosen)
            {
                uint n = WaveActiveCountBits(true);
                uint rank = WavePrefixCountBits(true);
                uint base = 0;
                if (WaveIsFirstLane())
                    Counter.InterlockedAdd(4 * chosen, n, base);
                slot = WaveReadLaneFirst(base) + rank;
                pending = false;
            }
        }
    }
    return slot;
}
```

每轮由尚未完成的首个活跃 lane 选 key，只有同 key 的子集参与计数、前缀及广播。每次至少完成一个 key，循环次数等于本 Wave 有效输入的不同 key 数。没有跨线程组同步，无固定 Wave 宽度假设。例 `A A B C A B A C` 只做三次原子操作，A 四个写者获得连续四槽。Cull 的 key 为 GroupID，Build 的 key 为 BatchID，二者不能共用计数器。模板已将多 Draw 展开，Build 每 lane 输出一条，无需按实例数或 Draw 数做可变长原子加。若以后改为一 lane 输出多条，须将两处计数和前缀配套改成 WaveActiveSum 与 WavePrefixSum。

**每阶段构建**。先清该阶段 Bₚ 个命令计数。读取的是该视图最终的组计数，Build 不需要读取位置、材质或 VisibleIDs 的内容。视图与阶段配对固定为 Main→Depth/Opaque、Shadow→Shadow。

```hlsl
uint i = dispatchBase + tid.x;
if (i >= templateCount) return;
DrawItem item = DrawItems[i];
uint instances = InstanceCounts.Load(4 * item.groupID);
if (instances == 0) return;
BinRange bin = BinRanges[item.batchID];
uint local = ReserveOne(item.batchID);      // 写 CommandCounts
uint dst = 56 * (bin.firstCommand + local);
uint src = 56 * i;
for (uint word = 0; word < 14; ++word)
{
    uint value = (word == 10) ? instances : Templates.Load(src + 4 * word);
    Args.Store(dst + 4 * word, value);
}
```

`local < capacity` 由一模板最多输出一次、该批模板数等于容量保证。每条非空命令的实例数来自其组，不是批次的 Draw 数。跨 Wave 输出先后任意。验证时超限即失败，不能静默截断。GPU 每帧仅清计数，不必清 IDs 或 Args 的尾部。无剔除对照传 `forceAll=1`，仍走相同的组写入和模板构建，确保图形阶段完全可比。

<a id="example"></a>

### 7. 从可见 ID 到 ExecuteIndirect 的数值推演

以某一阶段为例。三个实例组、两个 PSO 批次。对象已按组连续排列。表中顺序仅为合法输出之一。

| 组 | firstObject / 容量 | 通过测试的 ObjectID | 该组 Draw | 批次 |
|---|---|---|---|---|
| G0 | 0 / 4 | 0、3 | d0、d1 | B0 |
| G1 | 4 / 2 | 无 | d2 | B0 |
| G2 | 6 / 3 | 7、8 | d3 | B1 |

```text
VisibleIDs     [3,0,−,− | −,− | 8,7,−]      组内前缀连续
InstanceCounts [2,0,2]
Templates      [d0,d1,d2 | d3]
BinRanges      [(0,3),(3,1)]
Args           [d1,d0,− | d3]
CommandCounts  [2,1]
```

B0 的参数字节起点 0，计数偏移 0，MaxCommands=3，执行 2 条。两条命令均为 visibleBase=0、InstanceCount=2，使用不同索引范围。B1 起点 `3×56=168`，计数偏移 4，MaxCommands=1，执行 1 条，visibleBase=6、InstanceCount=2。B1 的 `SV_InstanceID=0` 查询 `VisibleIDs[6]=8`，接着读 Objects[8] 的变换和材质。共 4 个可见对象、3 条命令、6 次索引范围实例绘制、2 次间接调用。下一帧若 B0 全空，只更新计数为 0，B1 的命令起点仍为 168。

<a id="bindless"></a>

### 8. Bindless 材质、图形根签名与 PSO

#### 8.1 数据来源与堆范围

[Renderer::InitializeModelResources](../../../MiniEngine/Rendering/Renderer.cpp) 已为每个模型上传 `m_MaterialConstants`，按材质分配五个纹理描述符，按寻址模式复用五个采样器。原 [MaterialConstants](../../../MiniEngine/Model/ConstantBuffers.h) 的参数有效载荷为 44 字节，CBV 步长 256，不包含纹理和采样器起点。不能把这个缓冲直接当成 64 字节的 GPU 材质表。

- 在初始化回调仍持有 `initData.materialConstants` 和 `tableOffsets` 时，将每个材质的 44 字节参数与两个解包的堆索引复制到 Model 持有的运行时材质记录数组。`GpuMaterial` 的 CPU 定义与原材质常量同放 `Model/ConstantBuffers.h`，仅供内存和 GPU 上传，不加入缓存文件头或 Mesh。避免保存加载器临时指针。原始参数按字段拷贝或断言布局后复制，金属度在前、粗糙度在后。原 CBV、Mesh.srvTable、Mesh.samplerTable 继续供 CPU 路径使用。Model::Destroy 同步释放新增记录。
- 复用当前堆。纹理堆前 8 项由 m_CommonTextures 占用，材质表从 `s_TextureHeap[8]` 起绑定（物理有效上限 4088 项）；采样器表从 `s_SamplerHeap[0]` 起绑定（物理有效上限 2048 项）。根签名中两个材质表声明为无界范围（`UINT_MAX`），与 HLSL 的 `Textures[]`、`Samplers[]` 无界数组语义保持一致。`textureBase=(offsetPair & 0xffff)-8`，`samplerBase=offsetPair >> 16`，先检查纹理堆索引 ≥ 8 再相减。统一用描述符个数作单位。公共区固定在开头且宽度为 8 是本设计的显式断言。每次读槽 k∈[0,4] 要求 base+k 落在物理上限内且属于已分配记录。
- 缺省贴图仍由原初始化逻辑填充。全局材质表在场景建立时按 Model 去重拼接上传一次。Shader 编译不依赖材质总数。物理容量有上限，保留现有模型加载器的容量报错。Bindless 不提供自动扩堆。
- 使用 [SM 5.1 起的描述符数组语义](https://learn.microsoft.com/en-us/windows/win32/direct3d12/resource-binding-in-hlsl)，沿用项目的 SM 6.0/6.2 编译设置，不直接使用需要 SM 6.6 的 ResourceDescriptorHeap。初始化用 CheckFeatureSupport 检查 D3D12_OPTIONS.ResourceBindingTier ≥ 2、OPTIONS1.WaveOps 和实际编译目标所需 Shader Model。按[设备限制](https://learn.microsoft.com/en-us/windows/win32/direct3d12/hardware-support)不在低于要求的设备建立新管线。原程序自身的最低设备要求仍适用。

#### 8.2 图形根参数表

下表是新签名唯一的槽位顺序。C++ 与 HLSL 的定义必须相符。固定 ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT，沿用 Common.hlsli 的 s10、s11、s12 三个 space0 静态采样器及 C++ 对应设置。所有大表均为直接绑定的 GPU 描述符句柄。

| 根槽 | 类型和寄存器 | 可见性 | 绑定内容 |
|---:|---|---|---|
| 0 | 1 个 32 位根常量 b0 space0 | VS | visibleBase，每命令覆盖 |
| 1 | CBV b1 space0 | ALL | GlobalConstants，按当前视图重填 |
| 2 | SRV t0 space2 | VS | `StructuredBuffer<GpuObject>` |
| 3 | SRV t1 space2 | VS | ByteAddressBuffer Transforms |
| 4 | SRV t2 space2 | VS | `StructuredBuffer<uint>` VisibleIDs |
| 5 | SRV t3 space2 | PS | `StructuredBuffer<GpuMaterial>` |
| 6 | SRV 表 t0 space1，无界（`UINT_MAX`） | PS | `Texture2D<float4> Textures[]`（绑定起点 `s_TextureHeap[8]`，物理有效上限 4088） |
| 7 | Sampler 表 s0 space1，无界（`UINT_MAX`） | PS | `SamplerState Samplers[]`（绑定起点 `s_SamplerHeap[0]`，物理有效上限 2048） |
| 8 | SRV 表 t10 space0，8 项 | PS | m_CommonTextures，沿用 t10、t11 环境，t12 SSAO，t13 阴影等 |

**Core 的最小适配**。单纯调用 SetDescriptorTable 无法绕过 [SetRootSignature](../../../MiniEngine/Core/CommandContext.h) 的两次 ParseGraphicsRootSignature。[DynamicDescriptorHeap.h](../../../MiniEngine/Core/DynamicDescriptorHeap.h) 每类暂存上限 256，[解析过程](../../../MiniEngine/Core/DynamicDescriptorHeap.cpp) 会先累计全部表尺寸。首选设计是在 [RootSignature::Finalize](../../../MiniEngine/Core/RootSignature.cpp) 增加默认 0 的 `uint32_t directTableMask`，新图形签名显式传 `(1u<<6)|(1u<<7)|(1u<<8)`，仅对这三个表跳过动态位图注册与 `m_DescriptorTableSize` 累加（避免无界范围 `UINT_MAX` 参与动态暂存尺寸计算）。保留原生 D3D12 参数、哈希中的范围和尺寸信息，校验掩码仅含实际表槽位。旧签名和 CS 按原样解析。直接表禁止通过 SetDynamicDescriptors/Samplers 暂存，切堆后须重绑。由于 CommandContext 以原生签名指针判断是否已绑定，同一原生签名不得混用两种缓存策略，新增签名独占上述布局。不得通过扩大动态缓存、关闭断言、直接操作原生命令列表绕过引擎状态缓存来规避。此处是提案中需要重点评审的跨模块改动。

#### 8.3 顶点、深度和像素取数

在 Rendering/Shaders 中引入 GpuScene.hlsli 定义共享记录和访问函数。按现有宏包装文件模式创建独立 `GPU_DRIVEN` 入口，原入口仍编译原路径。新变体不要同时声明旧的 b0 MeshConstants 或 MaterialConstants。绑定槽位和编译目标以本节及第 5 节为准。

```hlsl
uint objectID = VisibleIDs[visibleBase + instanceID];  // instanceID 来自 SV_InstanceID
GpuObject obj = Objects[objectID];
uint a = obj.transformIndex * 256;
float4 x = asfloat(Transforms.Load4(a));
float4 y = asfloat(Transforms.Load4(a + 16));
float4 z = asfloat(Transforms.Load4(a + 32));
float4 w = asfloat(Transforms.Load4(a + 48));
float4x4 world = transpose(float4x4(x, y, z, w));
float3 worldPos = mul(world, float4(position, 1)).xyz;
```

- DefaultVS 和 DepthOnlyVS 共用同一位置计算和 `mul(ViewProjMatrix,float4(worldPos,1))` 顺序，确保深度相等测试一致。世界法线矩阵用 a+64、80、96 三个 float4 的 xyz 按相同列约定恢复 3×3，按原逻辑变换 normal、tangent。不要在上传和读取两端各做一次额外转置。
- DefaultVS 和启用 Alpha Test 的深度 VS 将 `nointerpolation uint materialID : TEXCOORD4` 传给对应 PS。纯深度不需要材质读取。镂空深度 VS 仍传 uv0。相同组内允许不同材质，只要三阶段 PSO 兼容。
- PS 读取 `m=Materials[input.materialID]`。槽位 0..4 依次为基础色、金属粗糙、遮蔽、自发光、法线。统一采样 `Textures[NonUniformResourceIndex(m.textureBase+k)].Sample(Samplers[NonUniformResourceIndex(m.samplerBase+k)],uv)`。按原格式取 rgba、bg、r、rgb、rgb。UV 选择使用 flags 的低五位，无第二套 UV 时均用 uv0。ComputeNormal 等辅助函数也须获取当前材质及参数，不能残留旧全局变量引用。保留原法线尺度、因子、IBL、SSAO 和 [DefaultPS](../../../MiniEngine/Rendering/Shaders/DefaultPS.hlsl) 的太阳阴影采样关闭分支。
- CutoutDepthPS 沿用原规则，基础色贴图 uv0 的 alpha 小于 `f16tof32(m.flags >> 16)` 才 discard。主深度和阴影一致，不顺带改变因子或阈值。Shader 中的动态数组索引与 Wave 聚合是两件独立的事。

#### 8.4 管线创建与变体数量

复用 [Renderer.cpp](../../../MiniEngine/Rendering/Renderer.cpp) 中已有 PSO 描述，按值复制 CPU 对应 GraphicsPSO，再换新根签名和 Shader，单独 Finalize，不修改原对象。原 CPU 深度索引为普通 0、镂空 1，阴影对应 4、5。颜色复制原独立深度路径 `sm_PSOs[mesh.pso+1]`，保留 DepthStateTestEqual、双面标志、布局及目标格式。将上述源 PSO 选择与 MeshSorter::AddMesh 共用同一规则，只在源 PSO 解析处使用原编号约定。GPU PSO 注册到独立的稳定索引集合，不能假设 GPU 变体也有 +1 / +4 邻接关系，避免受 `GetPSO` 的 8 位返回值限制。旧 Mesh.pso 存储为 16 位，SortKey.psoIdx 占 12 位，不能混为同一上限。

| 输入 | GPU 编译变体 |
|---|---|
| 普通深度、阴影 | DepthOnlyVS，保留无 PS |
| 镂空深度、阴影 | CutoutDepthVS + CutoutDepthPS，继承对应的双面和阴影偏置 |
| 颜色 | 同 GetPSO 的切线有无 × 第二套 UV 有无四种 Default VS/PS 配对，复用 NO_TANGENT_FRAME、NO_SECOND_UV |

现有无 UV0 布局会从 IA slot 1 取缺省值。新命令只改 slot 0，进入阶段前显式清空 slot 1，保证不继承前一绘制的数据。实际不兼容的新顶点流不能被静默塞进此签名。编译变体使用不同文件名，避免 Build.props 的 `g_p%(Filename)` 和生成头文件重名。将 Shader 及创建 GPU PSO 的实现放在 Model.vcxproj 已有编译范围，应用层不直接 include 其他工程生成的头文件。

<a id="schedule"></a>

### 9. 逐帧调度、资源状态与回退

#### 9.1 模式和 CPU 子集

Renderer 调试菜单新增枚举 `Drawing Mode`，值 0 CPU（默认）、1 Indirect All、2 GPU Cull。与 Separate Z Pass 一样在帧开始读取一次。实际模式或回退原因改变时用现有日志输出，计时标记区分路径。模式 1 与 2 共用新图形链路，唯一算法差异是 Cull 的 forceAll。下面按优先级决定归属。

| 条件 | 主相机 CPU | 阴影 CPU | 间接路径 |
|---|---|---|---|
| 模式 0、全局能力不足、SeparateZPass=false 或无 GPU 对象 | 原完整收集和排序 | 原完整收集，排除混合透明 | 跳过 |
| 支持模式，某模型有蒙皮 | 该模型全部 Mesh | 该模型非混合透明 Mesh | 此模型跳过 |
| 支持模式，其余模型 | 仅 AlphaBlend | 无 | 普通与 AlphaTest |

初始化按 `m_NumJoints`、Mesh.numJoints 和 kHasSkin 判定模型级回退。主视图 CPU 候选必须进同一个 MeshSorter，透明跨模型按原距离反序，不能按模型先后分别绘制。阴影 CPU 子集排除所有 AlphaBlend。GPU 帧不得先执行一次完整的 CPU SubmitModel 再过滤。默认模式原排序和 ModelViewer 的原入口均可用。

#### 9.2 阶段顺序

1. Scene::Update 只推进一次动画。SceneRenderer 按 `transformBase` 将所有节点填入一份帧内上传分配。使用 `ReserveUploadMemory(256*T)` 和 `CopyBufferRegion`，源偏移取返回的 Offset，复制到场景变换缓冲。原 CPU 路径和透明子集以 `sceneTransformVA + 256*(transformBase[i]+mesh.meshCBV)` 绑定 CBV。每帧只填充和上传一次，保留独立 ModelViewer 原有分配方式。已知性能限制：`LinearAllocator` 的 CPU 上传池页大小为 2 MB（对应 8,192 个 256 字节节点），单份 Bistro（6,006 节点）可复用池页；若多实例场景总节点数 `T > 8,192`，单次分配会落入 `AllocateLargePage` 并每帧创建与释放临时上传缓冲，首版保持单次分配设计并将其记录为已知限制。
2. 按原流程更新相机、世界边界、太阳阴影相机、抖动视口及全局常量，准备主视图 CPU 子集。模式 1/2 执行主 Cull、Build Depth、Build Opaque。若 SSAO::DebugDraw 跳过颜色，则可省略 Opaque Build。主深度转写入并只清一次，先 GPU 深度再 CPU 子集 kZPass。保持原 SSAO 调用和同步。
3. 非调试分支内准备 Shadow Cull、Build Shadow 和 CPU 阴影子集。阴影目标转 DEPTH_WRITE，只清一次。按原阴影视口及内缩裁剪区绘制 GPU 和 CPU，再将阴影图转为 PIXEL_SHADER_RESOURCE。默认主颜色不采样阴影，必须单独检查阴影深度。
4. 主颜色清目标一次，绑定场景 RTV、只读深度、SSAO，恢复主相机全局常量和 main.visibleIDs。GPU Opaque 后执行 CPU kOpaque。随后原天空盒、统一 CPU kTransparent。保留 SSAO 调试分支、运动矢量、粒子及后处理原顺序。
5. 每个 GPU 阶段都显式恢复图形根签名、三角形列表、两种描述符堆、根表、公共常量和视图资源。先切堆再设表。使用 UpdateGlobalDescriptors 更新视图相关 SRV。当前 MeshSorter::RenderMeshes 会修改 globals 中的相机字段，禁止阴影视图值泄入主颜色。每次使用视图专属副本并从公共函数设置 IBLRange、IBLBias。无 CPU Draw 时 GPU 路径也必须有完整状态。

**阴影边界**。现有 MeshSorter::RenderMeshes 内部负责转写、清屏、默认视口和最终转读。将这对阶段操作提取为 Renderer 共享函数。SceneRenderer 混合路径对整阶段调用一对，CPU 子集只执行中间绘制部分。原 RenderMeshes 保留包裹调用，独立 ModelViewer 不受影响。主视图 CPU 排序器仍按 kZPass → kOpaque → kTransparent 推进一次，避免重复消费。

#### 9.3 缓冲状态序列

| 资源 | 写入及同步 | 消费与复用 |
|---|---|---|
| 模型几何、Objects、Groups、DrawItems、BinRanges、Templates、Materials | 初始化上传完转 GENERIC_READ，静态数据不再写入 | 分别供 IA、CS、VS、PS，使用期间保持有效 |
| Transforms | 每帧 COPY_DEST → GENERIC_READ | 同步供 CBV、CS 和 VS 使用 |
| InstanceCounts | 每视图 FillBuffer 清 4×G 字节，COPY_DEST → UAV。Cull 完成转 NON_PIXEL_SHADER_RESOURCE | 供所有关联 Build 读取 |
| VisibleIDs | Cull 前转 UAV，完成转 NON_PIXEL_SHADER_RESOURCE | VS 读取。主相机结果直到 Opaque 完成均不可覆盖 |
| CommandCounts | 每阶段 FillBuffer 清 4×Bₚ 字节，COPY_DEST → UAV | Build 后转 INDIRECT_ARGUMENT |
| Args | Build 前转 UAV，不清数据区 | Build 后转 INDIRECT_ARGUMENT，直到该阶段 ExecuteIndirect 完成 |

使用 CommandContext 的 FillBuffer 零值走拷贝路径，不从其他堆临时取清零描述符。根 SRV/UAV 在转入相应状态后设置。不同状态的生产消费由 transition 排序，同 UAV 的相依 Dispatch 之间用 InsertUAVBarrier。首个消费者前确保屏障已刷出。同一图形队列顺序复用每帧输出，主视图与阴影分开分配。切回 CPU 再切入 GPU 时重新清计数。帧内上传使用上下文的分配及栅栏回收，禁止覆盖仍在使用的上传区。显式诊断回读时，处于 `GENERIC_READ` 的静态缓冲直接通过 `CopyBufferRegion` 复制（不引入冗余状态转换），动态输出缓冲转 `COPY_SOURCE` 复制完立即恢复原消费状态。

<a id="api"></a>

### 10. 模块边界与最小接口

#### 10.1 所有权与调用约定

- `Scene`、`SceneLoader`、`EngineApp` 继续管理场景、姿态、加载和应用生命周期。SceneNode 不持有图形状态。Model 持有几何、纹理引用、原材质 CBV 和用于建立材质表的运行时记录。ModelInstance 保持 CPU 世界矩阵和骨骼，原 GPU 成员供旧入口需要时使用。
- `SceneRenderer` 管理帧、相机和目标，拥有场景变换缓冲、每实例变换起点及一个 GPU 绘制器，并注册 Backspace 调试菜单的 `Renderer/Drawing Mode` 与 `Renderer/Verify GPU Frame`（不额外新增命令行参数）。正式场景不再同时调用旧的逐实例 InitializeInstanceBuffers / UploadModelInstance。即使只运行 CPU 也能按基址访问这一份上传。旧独立入口仍调用原 API。
- 新增 `Rendering/GpuDrivenRenderer.h/.cpp` 与独立的 `Rendering/GpuDrivenDiagnostics.h/.cpp`，均归属 Application 工程。`GpuDrivenRenderer` 持有对象表、材质表、组表、CPU 子集索引、主/阴影视图输出及分阶段输入输出，不包含跨帧诊断状态、`ReadbackBuffer` 或栅栏等待逻辑，仅提供只读性质的 `GetDiagnosticResources()` 供诊断模块按需访问。`GpuDrivenDiagnostics` 独占单帧诊断拷贝、栅栏同步、CPU 参考比对与摘要打印，便于独立维护或整块移除。`Rendering/Renderer.h/.cpp` 仍在 Model 工程，负责根签名、编译产物、PSO 和共享模型绑定。依赖从应用指向 Model，禁止 Model 工程反向引用 Scene 或 Application。无需增加独立的场景数据库、全局单例注册表或底层资源分配框架。

接口草案如下。名称可依项目惯例调整，参数语义、依赖方向和调用时机应保持。`SceneTransforms` 只包含 ByteAddressBuffer 和按实例序号的节点起点数组，按场景初始化时确定的布局生成。`Pass` 只有 Depth、Opaque、Shadow，视图由 Pass 唯一决定。

```cpp
enum class DrawingMode { CPU, IndirectAll, GpuCull };
enum class Pass { Depth, Opaque, Shadow };

class GpuDrivenRenderer {
public:
    bool Initialize(const Scene&, const SceneTransforms&, std::wstring& errorOut);
    DrawingMode ResolveMode(DrawingMode requested, bool separateZPass) const;
    void SubmitCpuSubset(Renderer::MeshSorter&, const Scene&,
                         const SceneTransforms&, bool shadow) const;
    void PrepareMain(GraphicsContext&, const Math::BaseCamera&,
                     const SceneTransforms&, DrawingMode, bool needColor);
    void PrepareShadow(GraphicsContext&, const Math::BaseCamera&,
                       const SceneTransforms&, DrawingMode);
    void Draw(GraphicsContext&, Pass, const Math::BaseCamera&,
              const SceneTransforms&, const GlobalConstants&);
    DiagnosticResources GetDiagnosticResources();
    void Shutdown();
};
```

- `Initialize` 在场景加载、IBL 或默认贴图设置与变换区间确立后调用。能力不足、容量不支持或无对象是可报告的禁用状态，返回成功并令 ResolveMode 选择 CPU。资产无效、初始化契约破坏要走既有 errorOut，不能伪装成对照成功。保留 Renderer 原有的模型与堆容量错误。ResolveMode 每帧一次，菜单和日志归 SceneRenderer。
- `SubmitCpuSubset` 只在两种间接模式下调用。引用项为 `{instanceIndex, const Mesh*}`。抽取 Renderer::SubmitModel 内单网格的 CPU 测试与 AddMesh 到共用函数，输入为 sorter、model、mesh、该实例变换 GPU 起址、节点世界矩阵及骨骼。全 CPU 模式复用同一函数遍历所有网格，ModelViewer 旧调用用自身缓冲起址转接。保留原 AddMesh 的阶段生成、距离键和描画顺序。
- `PrepareMain/PrepareShadow` 是对 `Cull(view) + Build(pass)` 的薄调度，内部共用实现。needColor=false 时禁止读取未准备的颜色输出。Draw 仅接收已准备的阶段，内部选视图、绑定第 8 节状态并逐批间接提交，绝不再次剔除、清屏或结束视图。SceneRenderer 负责每个目标的写入状态、RT/DSV、viewport 和 scissor。
- `Renderer` 负责原有管线和材质规则。`Pass` 的定义放在 Renderer 命名空间，与其图形管线接口共用。上例的 Pass 即 Renderer::Pass。`DrawingMode` 和 `SceneTransforms` 归应用侧。两个工程之间只传单个模型、单个实例、图形资源及简单参数，避免让 Renderer 认识 Scene。
- 应用关闭时沿用 GPU 完成栅栏，确保在途提交完成后先销毁场景级引用，再 Scene::Clear，最后 Renderer::Shutdown。初始化中途退出和重复 Shutdown 均可安全释放。Core 的 CommandSignature::Reset/Destroy 不会清掉 finalized 标记，签名随拥有者创建和销毁，重建使用新对象。

**Renderer 提供的最小操作**。以已有 ModelInstance 的 `GetModel()`、`GetNodeWorldTransforms()`、`GetSkeleton()` 访问路径为基础。下面的函数均不接受 Scene，初始化得到的 PSO 下标跨帧稳定。无需为每个表再设一个管理类。

| 操作 | 输入、输出和副作用 |
|---|---|
| `SupportsGpuDrawing(reasonOut) → bool` | 缓存设备能力及禁用原因。成功后才建立新签名和计算管线，场景为空时不分配场景级输出 |
| `ResolveGpuPSO(pass, const Mesh&) → uint32` | 仅在初始化对支持的 Mesh 调用。按第 8 节寻找或创建 GPU 变体。缓存以阶段和实际源 PSO 身份区分，返回 GPU 管线集合下标。模板和批次只保存编号，不保存 vector 的元素地址 |
| `GetGpuPSO(id)`、`GetGpuGraphicsRoot()`、`GetCullPSO()`、`GetBuildPSO()` | 返回只读引用。计算签名取自对应 PSO 的 GetRootSignature。`GpuDrivenRenderer` 自持一份第 2 节的 CommandSignature，因 ExecuteIndirect 需传入非 const 引用 |
| `FillNodeConstants(const ModelInstance&, MeshConstants* dst)` | dst 已指向该实例的首节点，顺序写 model.m_NumNodes 项。每项取 `Matrix4(nodeWorlds[j])` 和 `InverseTranspose(world.Get3x3())`。不分配、不提交也不推进动画，供两种上传入口复用 |
| `IntersectMeshSphere(localBounds, nodeWorld, viewMat, viewFrustum, outDistance) → bool` | 从 `SubmitModel` 抽取的无状态单球视锥测试函数，按最大轴缩放规则变换到观察空间并与六平面相交测试（相切通过）。供 `SubmitMesh` 和 `GpuDrivenDiagnostics` 共用，避免维护两套 CPU 判据 |
| `SubmitMesh(sorter, model, mesh, instanceCBV, nodeWorlds, skeleton)` | instanceCBV 已含该实例的 transformBase 字节偏移，nodeWorlds 是该实例的首节点指针。函数只再用 mesh.meshCBV 作一次局部索引，复用 `IntersectMeshSphere` 测试，仅通过后调用 AddMesh。CPU 材质 CBV 仍用模型局部索引 |
| `FillViewConstants(globals, camera)` | 在调用者提供的副本中更新 ViewProjMatrix、CameraPos、IBLRange 和 IBLBias，保留 SunShadowMatrix、SunDirection、SunIntensity |
| `BeginShadow`、`EndShadow` 和 `MeshSorter::RenderPreparedMeshes` | Begin 接收上下文、DSV 所属深度缓冲及视口和裁剪区，沿用当前默认矩形 `(1,1,width-2,height-2)`。End 负责最后转读。Prepared 与原 RenderMeshes 参数相同，绑定 CPU 绘制状态并推进排序器，不清阴影也不转读。独立入口和混合入口共享同一个绘制循环 |

#### 10.2 对应文件及责任

| 路径（相对 MiniEngine） | 必要变化 |
|---|---|
| Rendering/SceneRenderer.h、.cpp | 场景变换区、初始化与清理、模式与诊断菜单、多视图与回退调度、帧末诊断钩子 |
| Rendering/GpuDrivenRenderer.h、.cpp（新增） | 分组、模板、批次、可见压紧、阶段资源、间接提交与诊断资源视图 |
| Rendering/GpuDrivenDiagnostics.h、.cpp（新增） | 单帧诊断回读、帧末栅栏同步、CPU/GPU 逐组逐批核对与摘要输出 |
| Rendering/Renderer.h、.cpp | 材质注册、能力查询和新管线、单球测试与单网格提交、统一阴影边界及全局常量填充 |
| Rendering/Shaders/GpuScene.hlsli、CullInstancesCS.hlsl、BuildDrawCommandsCS.hlsl（新增） | 共享结构及两个计算入口 |
| Rendering/Shaders/Common.hlsli、DefaultVS/PS、DepthOnlyVS、CutoutDepthPS 及对应包装入口 | 根签名、共享位置变换、索引材质访问，保持旧路径变体 |
| Core/RootSignature.h、.cpp | 第 8 节直接绑定表的位图处理，无需修改 ExecuteIndirect |
| Model/Model.h、.cpp、ConstantBuffers.h | 材质运行时记录、清理和必要的共享布局断言，不改变磁盘 ABI |
| Model/ModelConvert.cpp、MeshConvert.cpp 及必要声明 | 第 11 节重复几何和边界，限定处理本机制涉及的多范围复制 |
| Application/MiniEngine.vcxproj、Model/Model.vcxproj 及对应 filters | 分别注册依赖 Scene 的源文件与 Renderer、FxCompile 入口，保持 ModelViewer 可单独链接 |
| Application/README.md | 实现后更新模式、回退、重建、诊断菜单触发及已知性能限制 |

<a id="assets"></a>

### 11. 实例化的资产前提与资源变化

[ModelLoader](../../../MiniEngine/Model/ModelLoader.cpp) 已按规范化路径复用 Model，但 [ModelConvert.cpp](../../../MiniEngine/Model/ModelConvert.cpp) 的 WalkGraph 对每个引用节点调用 CompileMesh，导致同源几何在 `m_DataBuffer` 内有不同偏移。单改运行时分组无法让这些范围自动相等。

1. BuildModel 的一次调用内持有 `const glTF::Mesh* → {firstMesh, meshCount}`，按引用传给递归 WalkGraph。只在同一源资产内对非蒙皮源网格使用，缓存的是 Mesh 指针列表的下标范围，禁止存 vector 元素地址或跨资产复用。
2. 首次调用 CompileMesh 前后取列表长度。后续引用按该范围逐条分配并复制 `sizeof(Mesh)+(numDraws-1)*sizeof(Mesh::Draw)` 字节，用新的 curPos 替换 meshCBV，保留局部球、所有 Draw、材质、三个视图范围。每条记录独立释放，禁止向列表重复压入同一分配指针。重复引用不向 geometry 字节数组追加。
3. [MeshConvert.cpp](../../../MiniEngine/Model/MeshConvert.cpp) 中位置读取与模型空间边界计算依赖 localToObject。提取同一个按原始位置求界的辅助过程。首次编译复用已读取的位置。重复节点只重读源 POSITION，沿用 Accessor 的 stride 和格式。每个 Primitive 的局部球心为 `(minPos+maxPos)/2`，经当前节点 localToObject 变换得到模型空间球心。对每个变换后的顶点累计最大距离平方，最后开方求半径，同时更新模型空间包围盒，沿用原 Union/AddBoundingBox。禁止复用首次节点的模型空间边界或只变换局部 AABB 代替原逐顶点边界。节点图、动画索引及蒙皮编译照旧。
4. `ModelConvert.cpp::CompileMesh` 内同组多 Draw 的现有拷贝将顶点和索引计数当成字节偏移，深度流的组内偏移也没有递增。为保证有效源几何可被实例化，限定校正该循环。以组内累计 `vbBytes, depthBytes, ibBytes` 分别偏移三个 memcpy 目的地址，逐次加各流实际字节数。`baseVertex=vbBytes/vertexStride`，`startIndex=ibBytes/(index32?4:2)` 在本条拷贝前计算。核实深度与颜色此前顶点数一致，保留原组间 IB 对齐。禁止改用字节数作为绘制参数。使用真实多范围输入核对，既有损坏缓存不会自行修复。
5. 维持 .mini 版本和文件布局。有效旧缓存继续按其实际区间分组，不做运行时几何哈希推测。需要共享收益的场景使用现有 `-rebuild 1`。转换后的 CPU 全绘制是后续间接路径的对照基线。

**按场景而非永久固定的容量**。首版 Scene 拓扑固定。节点变换和相机变化只更新变换与可见输出。若未来引入流式加载，潜在对象、已驻留对象、当帧通过测试者必须分开。只把已就绪的对象纳入当前场景表。资源集变化时先重建受影响的对象区间、材质引用、模板、批次容量及 GPU 地址，再在帧边界切换整套一致数据，旧资源等栅栏后回收。兼容管线可以跨资源块合批。新增不兼容状态才需要新批次。动态压紧不会自动管理驻留、回收或扩容。本次不创建流式接口。

## Risks / Trade-offs

- **先后顺序变化** → GPU 只保证阶段依赖和管线兼容，不保证全局或组内距离顺序。检查共面内容、双面几何、深度相等和过度绘制。透明混合保持原 CPU 距离序。
- **重复小组与原子竞争** → 单例直接写，其他按 GroupID 连排，模板按 BatchID 连排。Wave 跨多个 key 时循环开销仍可能较大，用真实场景核对耗时，不能由理论原子次数推算加速。
- **资源兼容性** → 直接表适配限于新签名。CPU 原 8 位 PSO 编号限制和原模型加载器的堆上限仍在。设备能力不足回退与输入本身无法加载是两件事。
- **两条路径并存** → 必须保持单次姿态上传、统一阴影清理和跨模型透明排序。主画面目前不采样太阳阴影，视觉截图无法单独证明阴影正确。
- **大节点数上传退化（已知性能限制）** → `SceneTransforms` 采用单次 `ReserveUploadMemory(256*T)`，受 `LinearAllocator` 2 MB（8,192 节点）页上限约束；当多实例场景总节点数 `T > 8,192` 时，会落入 `AllocateLargePage` 导致每帧创建和释放临时上传缓冲。单份 Bistro（6,006 节点）不受影响；更大规模场景的优化留待后续改为分块拷贝或持久环形上传缓冲。

<a id="accept"></a>

## Migration Plan

### 12. 实施顺序与验收依据

首先在支持的设备上用实际模型建立签名、模板和固定区间。无剔除模式可先把 `VisibleIDs[i]=i`、`InstanceCounts[g]=objectCount[g]` 作为初始数据来调试同一个 Build 和图形提交。引入 Cull 后统一为 forceAll 分支，删除临时初始化逻辑。单例组也必须能通过这条路径，资产去重完成前即可验证间接绘制。随后整合主视图、阴影和回退，最后验证重建缓存的实例化收益。任何阶段都可切回默认 CPU。有效共享缓存仍能由旧绘制路径使用。

**模式间的对照口径**。三个模式用同一份已加载资源、场景变换和视图。CPU 模式运行原测试与排序。Indirect All 的参考集合是所属组的全部对象，即使位于视锥外也进入命令，之后仍由图形管线裁剪。GPU Cull 的参考集合才是 CPU 视锥通过者。模式 1 和 2 的透明与蒙皮 CPU 子集始终照常做视锥测试。

**验证数据与独立诊断模块**。显式诊断逻辑归属独立的 `Rendering/GpuDrivenDiagnostics.h/.cpp`，仅由 Backspace 调试菜单的 `Renderer/Verify GPU Frame`（`CallbackTrigger`）触发单帧校验，不增加命令行参数。常规帧仅检查一次布尔标志，零分配、零拷贝、零等待；若触发帧实际运行在 `CPU` 模式，则直接打印跳过原因并结束，不执行回读。触发帧在 `Indirect All` 或 `GPU Cull` 模式下按单帧局部对象执行，不引入跨帧状态机：

1. 在当帧全部 GPU 阶段录制完毕后、`gfxContext.Finish()` 之前，调用局部对象的 `RecordCopies` 将静态表与动态输出缓冲拷贝到局部 `ReadbackBuffer` 并恢复动态缓冲状态；若 `SSAO::DebugDraw` 跳过了阴影与颜色阶段，则仅采 `Main` 视图与 `Depth` 阶段，不触碰未准备的 `Shadow`/`Opaque` 缓冲。
2. 执行 `const uint64_t fenceValue = gfxContext.Finish()` 后，立即调用局部对象的 `WaitAndVerify` 等待该单帧栅栏完成；按 `SceneTransforms.transformBase` 组装当帧节点世界矩阵并复用 `Renderer::IntersectMeshSphere` 收集各视图每组 CPU 参考集合 `S(v,g)`（`Indirect All` 取所属组全量对象，`GPU Cull` 取视锥通过者）。
3. 离线 `Map` 并按以下等式逐一核对，不能用相同总数掩盖错误分组；同时向 `Utility::Printf` 与 `stderr` 输出结构化摘要（模式、`SSAO::DebugDraw` 状态、`PASS`/`FAIL`、静态对象/组数、各视图可见实例与非空组数、各阶段模板/候选批次/非空批次/实际命令/间接调用/PSO 切换数，失败时附首个不匹配的视图或阶段、组号/批次号/对象号/模板号及期望与实际值），随后退出作用域自动释放全部临时 `ReadbackBuffer`。

- `InstanceCounts[v,g] = |S(v,g)|`，实际前缀去重前后元素数相同且集合相等。所有 ID 均落在所属组区间内。
- `CommandCounts[p,b] = Σ(模板 i 属于 b) [InstanceCounts[v,group(i)] > 0]`。每批实际命令的多重集合等于各有效模板仅替换 DWORD 10 后的多重集合，逐字段核验跨组、跨 Wave 和多 Draw。顺序不参与比较。
- 对每条命令验证 `visibleBase+InstanceCount ≤ N`，最后一个有效 VS 实例映射到所属组。所有命令位于所属区间，容量和前缀计数分别验证。核对 CPU 没有继续为支持对象提交 Draw、没有每帧回读或等待 GPU 计数。
- 以 GPU 捕获检查主深度、阴影深度、颜色、天空盒与透明叠加。固定相机、时间、抖动和历史。边界差异先比较单个实例的矩阵和有符号平面距离，不能静默放宽 CPU 判据。共面差异逐处说明。任何漏绘、错材质、残留计数、状态错误或重复提交均阻止通过。

**真实端到端**。按 [应用说明](../../../MiniEngine/Application/README.md) 构建 Debug、Release、Profile。Bistro 从实际部署目录对照旧缓存、重建缓存和复用重建结果。在同一份重建缓存下用 Backspace 调试菜单切换三档，使用同一相机路线。另以真实模型构成多节点共享、不同模型、透明交叠、蒙皮回退、主相机外阴影投射、多 Primitive、首尾部分可见及全空场景。缺少真实资产时列为未覆盖，不能用只测单条 Draw 的结果代替。检查独立 ModelViewer、SSAO 调试、关闭独立深度、切换模式和退出时调试层消息。

**性能**。Profile 下给变换上传、CPU 收集/排序、两视图 Cull、各阶段 Build 和间接绘制分别加 ScopedTimer。整帧采用原面板和 CSV，在相同设置下预热并比较相同路线的 CPU/GPU/帧间隔分布。另在诊断帧记录对象、组、模板、可见实例、实际 Draw、执行批次数和 PSO 切换。CPU 对 GPU 剔除模式评价整体收益。全绘制参照用于检查间接链和被剔除的工作量，三档本身不能单独归因每项优化。记录硬件、编译配置、场景与回退条件。验收不设未经测量的加速门槛，不自动变更默认模式。
