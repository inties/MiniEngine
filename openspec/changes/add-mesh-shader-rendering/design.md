## Context

[提案](proposal.md) 的目标是降低部分可见网格的几何工作量。基线为 `c9b4a881`。下文未标为现状的接口、格式、数值和执行顺序是本次提案的实施约定。路径相对 `MiniEngine/`。

| 现状 | 对实现的约束 |
|---|---|
| `Model/MeshConvert.cpp::OptimizeMesh` 同时做索引优化、属性补齐和传统 VB/IB 打包。`ModelConvert.cpp::CompileMesh` 按材质、索引宽度及属性分组。`BuildH3D.cpp` 也调用它 | 必须在打包前分流，保持分组顺序、切线计算和共享节点关系 |
| `ModelLoader` 按规范化路径去重，`EngineApp` 经 `TakeGeometryUploads()` 仅交接一次。`RenderScene::RegisterGeometry` 用 VB/IB 偏移和 Draw 数组推断身份 | 新缓存直接保存逻辑几何编号。上传所有权按编码分离，运行中不持有加载器 |
| `CpuRenderer` 负责全量或直接子集的排序和绑定。`GpuDrivenRenderer` 在重排后的对象数组内按组压紧可见 ID，按实际 PSO 构造模板 | 共享可见性算法，各后端独立解析管线。对象下标在重排后不等于场景绘制项下标 |
| `SceneRenderer` 先画主深度，再画阴影，随后回到主颜色和透明。主颜色通常使用深度相等测试 | 阴影不能覆盖主视图结果。深度与颜色对位置和镂空 UV 必须一致 |

[ADR 0002](../../../docs/adr/0002-gpu-pipeline-batches.md) 的 CPU 按管线状态对象（PSO）分批、GPU 决定工作量与材质查表继续生效。[ADR 0003](../../../docs/adr/0003-scene-point-lights.md) 和 [0004](../../../docs/adr/0004-clustered-forward-plus.md) 的灯光数据和分层列表不变。主规格尚未收录 [separate-rendering-submission-paths](../separate-rendering-submission-paths/proposal.md) 与 [add-gpu-culling-and-indirect-drawing](../add-gpu-culling-and-indirect-drawing/proposal.md)。本案取代其中“只读写 v14”的限制，把“每组每索引范围一条命令”和“可见性止于网格实例”限定在 Indexed。旧提案归档时须合并这些差异，避免恢复旧限制。

## Goals / Non-Goals

**Goals**

- 同一份逻辑场景支持两个后端各自单独启动，也可双驻留即时切换。同一后端的 CPU 和 GPU 共享几何。删除一套几何资源后，另一套不读取其缓存、对象表、PSO 或绘制结果。
- 四条执行路径和六个运行组合都可实测。Meshlet 间接路径能跨模型合批，保留传统索引路径作为对照。

**Non-Goals**

- 只做主视图及太阳阴影的视锥剔除，不引入 Hi-Z、背面锥剔除、LOD、Amplification Shader、Visibility Buffer、Work Graph、异步计算或场景流式增删。
- 不转换天空盒、粒子和后处理，不改场景语法、材质模型、点光算法、动画求值或默认绘制模式。不新建通用渲染框架。

## Decisions

### 1. 数据身份和模块边界

`SceneRenderer` 管理视图、清空、目标、分流和每帧选择。`CpuRenderer` 保留一次收集与排序，`GpuDrivenRenderer` 复用已有的实例组构建和剔除。将已有的索引管线资源和命令实现留在 Indexed 专属代码中。Meshlet 新增几何资源、管线、直接与间接提交代码。下表定义责任，可用现有文件内函数承载短逻辑，无需四份调度器或按目录搬迁所有旧文件。

| 所有者 | 数据及接口契约 |
|---|---|
| `Model` | 公共节点、材质、动画、骨骼、`GeometryMetadata[]`、`MeshInstance[]`。`ModelInstance` 仍仅提供各自姿态和骨骼 |
| `ModelLoader` | `Load(path)` 的场景入口保持不变。`TakeGeometryUploads()` 返回按 `const Model*` 去重的移交表。每项有可独立缺省的 `IndexedUpload` 和 `MeshletUpload`，各持有本编码描述数组、字节数与独占的 `UploadBuffer`。不把几何绑定塞进 Model |
| `RenderScene` | 生成场景级 `geometries[]` 和 `items[]`，管理变换、材质、纹理及每模型的基址。将各编码移交给 `SceneRenderer` 持有的两套资源。先完成场景映射，再用同一映射初始化各后端 |
| `IndexedGeometryResources` | 每模型原始几何缓冲，按场景几何编号查 `colorVB/depthVB/ib` 和自己拥有的 Draw 数组。保留传统绑定、命令签名和 Shader |
| `MeshletGeometryResources` | 每模型原始字节缓冲及 SRV、场景 GPU 几何描述表、用于直接提交的范围元数据。由此后端独占描述符区段 |
| `CpuRenderer / GpuDrivenRenderer` | 初始化传入场景只读数据和各自的后端资源。按有效几何选择一次提交实现。只有所选后端生成当帧列表并记录命令，固定功能状态选择共用，实际根签名和 PSO 缓存隔离 |

```text
模型内 geometryID  = 首次出现的独立几何组编号，重复刚性节点复用
场景 geometryIndex = geometryBase[model] + geometryID
itemIndex          = RenderScene.items 内的绘制项编号
transformIndex     = transforms.base[sceneInstance] + nodeIndex
materialIndex      = materialBase[model] + localMaterial
objectID           = 当前后端按组重排后的 GpuObject 下标
meshletID          = 当前 Geometry 内从 0 开始的局部编号
```

`RenderItem` 保留现有 `geometryIndex/materialIndex/transformIndex/instanceIndex/startJoint/numJoints`。`instanceIndex` 仍指向 Scene 的模型实例，多个网格可以共享节点。后文候选里的 `instanceID` 明确等于 `objectID`。严禁用模型实例号、变换号或另一个后端的对象下标代替。诊断保留 `objectID → itemIndex` 的 CPU 映射。

### 2. 公共转换与两种编码

1. 从 `OptimizeMesh` 提取按图元产生的短期数据。保留原有三角形列表校验、无索引输入补顺序索引、16/32 位输入处理、`OptimizeFaces` 顺序及法线切线生成。共同输入为位置、法线、可选切线、两套 UV、关节和权重、三角形索引、材质与局部界。将索引解释为顶点编号，`primCount` 在现有代码中是**索引数**，三角形数为其除以 3。处理当前网格后释放临时数组。
2. 按现有 `(materialIdx, index32, vertexFlags)` 的有序分组保留逻辑边界，`index32` 由最大顶点编号决定。组内按源图元顺序保留范围。`WalkGraph` 缓存首次编译的刚性网格对应的有序几何 ID 列表，重复节点只增加引用。蒙皮沿用原有骨骼范围解析。`BuildH3D` 和 glTF/GLB 走同一分流入口。
3. Indexed 编码保留原顶点交错压缩、深度流、16/32 位索引以及每段 `(indexCount, startIndex, baseVertex)`。后两项分别以索引和顶点为单位。不修改既有顶点顺序、顶点格式和索引优化策略。
4. Meshlet 编码直接消费步骤 1 的属性和索引。每个原始范围独立构建，禁止跨材质或范围。对不透明和镂空几何调用现有 DirectXMesh 的 `ComputeMeshlets`，显式设上限 **64 顶点、126 三角形**，输入统一成 uint32 范围内索引，`nFaces = indexCount / 3`。将返回的唯一顶点字节流按 uint32 读取，写出时加该范围在几何内的顶点基址一次。局部三角形只索引组内映射。若从切片取输入，先按 startIndex 切索引，再与该范围局部顶点配套，不重复加 baseVertex。
5. 透明几何以和 Indexed 相同的优化后三角形顺序连续分组。按三角形依次插入，下一面会突破任一上限就结束当前组，清空局部映射再继续。禁止重新排列各组或组内图元。这样保持物体内部的混合次序，场景级透明仍沿用原有远到近排序。
6. 每组对映射引用的位置计算局部 AABB 中点及最远顶点距离，半径向外舍入，保证覆盖。包围球与描述符一一对应。保留蒙皮顶点属性，变形几何不以静态 Meshlet 球作细剔除。比较编码前后按范围还原的三角形多重集，保留绕序、重复次数及有效属性。透明还要对比顺序。若库跳过退化面导致原索引不能完整还原，该范围改用步骤 5 的连续分组。

两套编码均可单独生成。选择独立文件是为了允许单独更新，并避免 Meshlet 构建依赖传统 VB 解码。代价是两份文件均含公共数据。

### 3. 文件协议和加载

**命名与识别。** 对 `bistro.gltf` 使用 `bistro.indexed.mini` 与 `bistro.meshlet.mini`。原 `bistro.mini` v14 只作为 Indexed 旧输入，保持可读且不覆盖。新文件头使用 `MINI`、版本 15 和显式类型。独立工具保留 `input output`，`*.meshlet.mini` 输出 Meshlet，`*.indexed.mini` 和普通 `*.mini` 输出 Indexed。运行时探测同基名三处位置，普通 `*.mini` 也按头识别；显式类型后缀与头冲突要报错。工具及应用共用编解码，场景继续引用原模型路径。纹理名称相对缓存目录解析。

**布局。** 新文件为小端，按表内字段顺序写入，整数默认 uint32，全部偏移和大小在转窄前用 uint64 校验。文件不写指针、平台位域、运行时 ID 或未初始化填充。新头按现有 `FileHeader` 的字段顺序写入至 `maxPos[3]`，版本改为 15。旧头中的 `numMeshes` 为节点网格引用数，`meshDataSize` 为下表公共几何记录总字节数，`geometrySize` 为该编码原始几何区字节数。其后顺序追加 `kind(1=Indexed, 2=Meshlet), encodingVersion(首版 1), geometryCount, descriptorBytes, sourceKey[32 字节]`。公共头共 140 字节。两种 kind 各自验证 encodingVersion。

| 头后顺序 | 格式 |
|---|---|
| 1 公共节点 | 原 v14 的 `GraphNode[numNodes]` |
| 2 公共几何 | `GeometryMetadata[geometryCount]`，每项 `float4 localSphere, uint attributeFlags` 共 20 字节。随后 `MeshInstance[numMeshes]`，每项 `uint geometryID,nodeIndex,materialIndex,startJoint,numJoints` 共 20 字节 |
| 3 专用描述区 | Indexed 每个几何依次为 `vbOffset,vbSize,vbDepthOffset,vbDepthSize,ibOffset,ibSize,vbStride,depthStride,ibFormat,drawCount` 十个 uint32，再接 drawCount 条 12 字节 Draw。Meshlet 每个几何为第 4 节 GPU 描述去掉运行时 bufferIndex 的其余字段，按顺序写入 |
| 4 专用几何区 | 对应后端的原始字节。各描述的字节偏移从本区起算。先校验再交给上传缓冲 |
| 5 公共余项 | 与 v14 从材质常量开始的部分顺序及长度相同，含材质贴图记录、字符串、选项、关键帧、曲线、动画、关节索引与逆绑定矩阵 |

`sourceKey` 用 Windows CNG 的 SHA-256 对公共转换输入作一致性标识。依次输入公共节点与几何记录、公共余项、按 geometryID 和范围顺序的属性及 uint32 索引，每个变长块先写入 uint64 字节长度，清零填充，排除编码专属布局。一次转换同时生成两份时只算一次。单独重建时相同输入仍可配对。该标识只用于核对同源性；读入时还要核对公共表、数量、范围和引用。v14 无此标识，不与独立新缓存强行配对。v14 适配器在加载边界复用原 `RegisterGeometry` 的范围和内容等价规则生成逻辑编号，随即转换为公共记录和 Indexed 上传项。

**发现、校验和失败语义。**

- 保留 `NormalizeCacheKey` 的会话去重和主源时间戳策略。源可读时补建缺失、过期或校验失败的新编码。`-rebuild 1` 重建两份。若现有两份身份不符，重新从同一输入生成并只替换不匹配的数据。沿用临时文件关闭成功后原子替换。发布中断后重新验证配对，不以两个文件均存在推断可切换。
- 先按头和区长校验文件实际剩余大小、总数、溢出和 4 字节对齐。沿用节点、字符串、材质、关节、动画、顶点步长和索引范围检查。Meshlet 另查映射、每个局部角、每区起止、球有限且包住位置、描述记录与流长度精确匹配。无效项在取得 GPU 地址前排除，报告路径、编码、记录编号和原因。
- 无源时只使用完整的新缓存，缺少新 Indexed 时允许有效 v14 单独运行。无源且两份新缓存失配时优先保留新 Indexed，禁用该模型的 Meshlet 并报告。仅有有效 Meshlet 文件时允许支持设备单独使用它。公共数据只实例化一次。场景就绪条件为所有有几何的模型至少共享一个可运行后端。空场景保持原 CPU 行为。硬件不支持的后端不创建 GPU 资源。
- `TakeGeometryUploads` 仍一次转交所有已选资源，移交后清空。校验成功才发布模型与缓存项。缺少某后端不允许在运行时悄悄拼接残缺模型。初始化失败释放尚未消费的上传、已建专用资源及描述符，场景退出沿用现有 GPU 完成边界再销毁。

### 4. 显存布局与寻址

`IndexedGeometry` 保留 `D3D12_VERTEX_BUFFER_VIEW colorVB, depthVB`、`D3D12_INDEX_BUFFER_VIEW ib` 和原 Draw 列表。现有调用改从 `indexed[geometryIndex]` 取得这些值，共用元数据中的包围体和属性标记。传统路径不绑定以下新表。

以下为 Meshlet 端 C++/HLSL 共享字段顺序。`uint` 为 32 位，字节大小与关键偏移在 C++ 中断言，HLSL 不直接映射 C++ 位域。

```cpp
struct GpuMeshletGeometry {                   // 48 B
    uint bufferIndex, vertexOffset, vertexCount, vertexStride;
    uint meshletOffset, meshletCount, meshletVertexOffset, vertexIndexCount;
    uint meshletTriangleOffset, triangleCount, meshletBoundsOffset, attributeFlags;
};
struct MeshletDesc {                          // 16 B
    uint vertexFirst, vertexCount, triangleFirst, triangleCount;
};
struct MeshletBounds { float3 center; float radius; };  // 16 B
struct MeshletCandidate { uint instanceID, meshletID; }; // 8 B
```

- `GeometryTable[geometryIndex]` 中的 `bufferIndex` 是本次绑定的几何 SRV 数组的相对序号。每个唯一 Model 分配一个 Meshlet `ByteAddressBuffer`，不复制到全场景大缓冲。独立文件中 11 个 uint 共 44 字节。`attributeFlags` 与公共属性一致。几何区各流按表中顺序放置，4 字节对齐。所有 `*Offset` 是该模型原始缓冲起点算起的字节数，`*First` 是本几何对应数组的元素下标。
- 顶点流按位置 float3、法线 R10G10B10A2_UNORM、可选同格式切线、按存在性依次写入 UV0/UV1 半精度二元组、可选关节 R16G16B16A16_UINT 和权重 R16G16B16A16_UNORM。沿用压缩算术，独立写入，Meshlet 不存 DepthVB。深度只取位置和所需的 UV、关节。解码时法线和切线按原 VS 从 UNORM 映射到 [-1,1]，缺省属性遵守现有 Shader 变体。
- `desc = buffer.Load4(meshletOffset + 16*m)`。局部顶点 j 的全几何编号为 `buffer.Load(meshletVertexOffset + 4*(desc.vertexFirst+j))`，顶点地址为 `vertexOffset + vertexStride*编号`。字节缓冲的 Load4 读取四个 uint32，Load 读取一个 uint32。每个局部三角形用一个 uint32 的低 30 位顺次存三个 10 位角编号，高两位置零，读取地址 `meshletTriangleOffset + 4*(desc.triangleFirst+t)`。保留原绕序。`meshletBoundsOffset + 16*m` 直接读局部球，细剔除无需读取绘制描述、三角形或顶点。
- Meshlet 几何描述表按全场景 `geometryIndex` 排列。`Renderer::PreflightMaterialTables` 之后依据材质实际占用核算几何描述符。保持原 4096 项堆的公共和材质起点、采样器及相对偏移，几何 SRV 连续占用该堆未使用的尾部，绝不与材质分配重叠。先检查材质能独立放下。仅几何表空间不足时禁用 Meshlet 间接路径，直接路径使用单模型根 SRV，不影响 Indexed 容量。释放场景时归还区段。参考 `D3D12_Research/Source/Renderer/Renderer.cpp` 的 `MeshData.DataBuffer` 寻址方式，本仓库保持每份模型一个缓冲。

### 5. 模式、调用关系与帧生命周期

`RenderTypes.h` 增加 `GeometryPipeline { Indexed, Meshlet }`。新增 `Renderer/Geometry Pipeline`，原 `Renderer/Drawing Mode` 继续表示提交档位，保持枚举值、菜单和默认。`FrameOptions` 增加实际几何选择，仍传 `mode, separateZ, needColor`。`SceneRenderer` 保存请求和上次生效组合，能力表按后端保存 `directReady, indirectReady` 和各自原因。每帧开始只解析一次。

| 顺序 | 生效规则 |
|---|---|
| 1 几何 | 优先使用请求的、能覆盖所有模型的直接后端。缺失则用另一完整后端。两者都不可用则初始化失败 |
| 2 提交 | CPU 始终可以使用所选后端直接绘制。间接要求该后端间接就绪、存在候选、独立深度预绘制开启且容量检查通过。否则同后端整帧 CPU。保留请求，恢复时重新解析 |
| 3 对象 | CPU 帧收集全部适用项。间接帧中 `model.hasSkin || alpha == Blend` 的并集由所选后端 CPU 直绘，其余为间接候选。分流在场景初始化时做一次，单个对象不重复分配 |
| 4 视图 | 主视图执行 Depth 和需要时的 Opaque、Transparent。Shadow 单独准备。仅显示 SSAO 调试时只准备主深度相关数据。保持天空盒等既有调用位置 |

`Initialize` 预建可用后端的几何、根签名、PSO、组表和可见性资源。前置查询可预见的不支持条件，禁止不支持的 API 进入原有断言式初始化。对声明支持却构建失败的路径报告实际 API 与 HRESULT，不伪装成能力不足；公共资源错误停止启动。`Shutdown` 先释放提交资源，再释放几何和场景共享资源。切换不重建、重读、清空未完成 GPU 工作或改变动画。

```text
Scene::Update → 更新节点和骨骼
SceneRenderer::Render → 解析组合 → UploadTransforms 一次 → 沿用点光准备
  Prepare(Main) → CPU 收集适用子集 + 可选 GPU Prepare(Main)
  Draw(Depth) → 已选后端间接部分 + 同后端直接部分
  沿用光照建表和 SSAO
  needColor 时
    Prepare(Shadow) → Draw(Shadow)
    Draw(Opaque) → 天空盒 → Draw(Transparent，仅直接)
  现有后处理及按需核验
```

每次 Draw 从所选实现绑定完整根签名、描述符堆、全局常量、对象数据和 PSO，不依赖另一提交器留下的状态。只由调度层设置视口、目标和清空。`CpuRenderer::Prepare` 传入“全量或显式子集”的选择，空子集为零项。`m_Draws` 保持逐阶段，准备阴影只清阴影，不能清主颜色和透明。GPU 保存两份视图结果及三份阶段命令。仅在实际模式或原因变化时打印请求、实际几何、提交、视图限制和原因。

### 6. 管线、资源绑定和直接实例化

**Core。** `GraphicsCore` 保留基础设备。Meshlet 直接路径要求 OPTIONS7 MeshShaderTier 至少 1、SM 6.5、`ID3D12Device2` 和图形 `ID3D12GraphicsCommandList6`。`CommandContext` 为直接队列命令列表缓存可选的 List6 引用，Reset 复用，销毁释放。新增 `GraphicsContext::DispatchMesh(x,y,z)`，与 Draw 相同地刷新资源屏障和两类动态描述符表，再调用 List6。`CommandSignature` 新增 DispatchMesh 参数及 12 字节步长处理，不动 Indexed 命令。`PipelineState` 增加继承现有 PSO 基类的 Mesh 管线，使用 Device2 管线流，MS 加可选 PS，不提供传统顶点着色器、输入布局和流输出。缓存按完整根签名、实际 Shader 和固定状态隔离。[D3D12 Mesh Shader 规范](https://microsoft.github.io/DirectX-Specs/d3d/MeshShader.html) 限制每维最多 65535 组且总计不超过 2²²。

**管线选择。** `MeshPipeline.cpp` 中 `SelectPipeline` 的几何输入改为语义标记。提取现有光栅、混合、深度、目标格式规则，保持阴影偏移、镂空双面规则和所有既有变体。只有 Indexed 调用 `SetInputLayout`。`Rendering.vcxproj` 为新增 MS 单独配置 DXC `ms_6_5`，新增 CS、入口及生成头一并注册，不提高旧 VS/PS/CS 的最低版本。C++ 定义根签名，已有静态采样器和公共贴图表继续使用。

| 路径 | 几何和对象绑定 | 材质、命令 |
|---|---|---|
| Indexed CPU | 原 VBV、IBV、逐项变换与关节 | 原逐材质绑定及 DrawIndexed |
| Indexed 间接 | 原 visibleBase、VisibleIDs、VBV、IBV 和 DrawIndexed 参数 | 原 Bindless 查表，`IndirectDrawLayout.h` 保持 14 字、56 字节 |
| Meshlet CPU | 单模型原始根 SRV、几何表、CPU 排序后上传的变换编号列表、全局变换和可选关节 | 逐材质绑定，直接 DispatchMesh |
| Meshlet 间接 | 全场景几何表、模型 SRV 数组、对象、组和分批结果 | Bindless 查表，ExecuteIndirect 消费 DispatchMesh |

**Meshlet 根参数与 Shader 输入。** 以下寄存器独立于旧 VS 根签名。共有 `b1` 全局常量、`t1 space2` 变换、`t3 space2` 材质、`t10..17 space0` 公共表、`t0 space3` 几何表。`b0 space3` 为 MS 根常量。直接使用 `t1 space3` 单模型字节缓冲、`t2 space3` 变换编号、`t20 space0` 关节和现有 `t0..4/s0..4 space0` 材质贴图与采样器。间接使用 `t0 space2` 对象、`t3/t4/t5 space3` 组映射、可见对、批次索引，`t0 space4` 起的模型字节缓冲数组及原 `space1` 材质数组。细剔除 CS 的同一 Wave 可包含多个模型，模型索引经 `NonUniformResourceIndex` 访问。间接 MS 每组只由 `firstIndex + SV_GroupID.x` 选一对，以 `uint2` 一次取得实例和局部 Meshlet 编号。全组访问同一模型，可直接用组内一致的索引选取缓冲。变换、几何和关节对 MS 可见，间接镂空需要的材质数据对 MS 和 PS 可见，材质贴图只给 PS。手工绑定表纳入 `directTableMask`。CS 需要的几何表和模型数组使用同一索引定义，单独绑定计算根签名和对应堆。

`ObjectAccess.hlsli` 的 `SV_InstanceID/visibleBase` 读取只供 Indexed。把不依赖对象读取的变换和蒙皮函数从该包含关系中分离，使 MS 能复用 `TransformPosition`、法线矩阵、关节权重和 `ColorVaryings`，复用 `DefaultPS` 与 `CutoutDepthPS` 的对应直接/间接变体。每组 64 线程，统一确定有效组和输出数量，在写输出前统一调用一次 `SetMeshOutputCounts`，依线程号跨步写顶点和三角形。间接 MS 使用每组最多 126 个三角形的上限展开两轮，每轮保留实际数量检查。主深度和颜色用同一解码及变换表达式。镂空深度和阴影用材质 flags 位 0 选择基础色 UV，并沿用原采样和阈值。直接 PS 材质 SRV 指向当前记录，输出 materialID=0。间接传全场景 materialIndex。

**CPU。** 沿用 `IntersectMeshSphere` 的距离定义、近到远的不透明排序和远到近的透明排序。保留 Indexed 排序。Meshlet 透明同距时沿用相同的语义管线顺序和 itemIndex，不能用另一后端的运行时 PSO 号。按排序结果只合并**相邻、同几何、同材质、同 PSO、无蒙皮且不透明或镂空**的项。传 `{geometryIndex, firstMeshlet, firstInstance, baseColorUV}` 根常量，`DispatchMesh(M,N,1)`，x 选局部 Meshlet，y 选 `transformIDs[firstInstance+y]`。按 x 最多 65535、y 最多 `min(65535,floor(2²²/M))` 分块并更新两个起点，零维跳过。透明及含蒙皮模型逐项调度，透明以递增 x 保序。关节按当前对象的 startJoint 和 numJoints 从该模型实例取得，沿用原有动态关节 SRV 和位置、法线计算。直接路径无需 GPU 可见性表。

### 7. GPU 两级剔除和间接提交

**共享边界。** 两个后端复用 `GroupKey = (geometryIndex, passPSO[Depth,Opaque,Shadow])` 的分组算法，各自用本后端 PSO 建表。每个后端均有独立的组、对象和视图输出。`GpuObject` 保持 32 字节，`InstanceGroup` 保持 8 字节，不修改 Indexed 的 reserved 字段。只有 Meshlet 增加 `GroupInfo { uint geometryIndex, depthBin, opaqueBin, shadowBin }`，无效阶段填 UINT32_MAX。每阶段对实际 PSO 去重得到该阶段的 bin，即共享一套管线状态的一批工作。通过 `Objects[candidate.instanceID].groupID` 查 GroupInfo。此映射替代在每个候选中重复存储几何和材质编号。两种间接路径都检查现有绑定 Tier 2、WaveOps 和各自最低着色器版本，不能把 Indexed 的初始化结果当作 Meshlet 的能力标志。

**容量。** 设第 g 组有 N[g] 个实例，每实例 M[g] 个 Meshlet。加载时用 64 位计算 `C = Σ N[g] × M[g]`。每视图最多 C 对候选和 C 对可见项，各 8 字节。每阶段每批容量为属于该批的组的上述乘积之和，按批次前缀和得到 `first`。每阶段分配最多 C 个 uint 可见索引和每批一个 uint 计数。每批按 65535 项切成固定段，段数为 `ceil(capacity/65535)`。无需对每种 PSO 分别分配 C，也无需分配每个 Meshlet 一条间接命令。创建前检查总字节、各数组乘积、32 位寻址和描述符。按实施时用户确认，保留现有 GpuBuffer 和 UploadBuffer 的创建失败行为，不新增底层分配失败回退。预检发现间接专属资源容量不足时丢弃该路径整个未完成的资源集合并回到同后端 CPU。零容量不建缓冲。

**每视图执行顺序。** 全部在当前图形队列完成。每个新增 CS 的普通 SRV、UAV 按该行输入输出出现顺序分别从 t0、u0 连续编号，模型数组沿用 space4，常量 b0。展开使用 u0 数据、u1 计数。细剔除同时分批，u0/u1 写可见对和计数，u2/u3 写深度或阴影索引和计数，u4/u5 写颜色索引和计数。参数生成为 u0 参数、u1 命令计数。只读几何始终处于可读状态，阶段间先完成写入再读取。

| 顺序与入口 | 输入与执行 | 输出 |
|---|---|---|
| 1 `CullInstancesCS` | 保留 64 线程、Objects、Groups、Transforms、观察矩阵与六平面。每个网格实例经包围球测试。单实例组直接写计数，多实例组使用原 `WaveReserveOne` | `VisibleIDs[group.firstObject+rank] = objectID` 与 `InstanceCounts[groupID]` |
| 2 `ExpandMeshletsCS` | Objects、Groups、VisibleIDs、InstanceCounts、GroupInfo、GeometryTable。按对象数组的每个**槽位**发一组 64 线程。用 `Objects[slot].groupID` 找组，若 `slot-firstObject >= InstanceCounts[g]` 全组退出。否则从 `VisibleIDs[slot]` 取真实 objectID | 线程 0 向 CandidateCount 原子预留 M[g] 项，经组共享和同步后各线程跨步写 `Candidates[base+m]={objectID,m}`。禁止用只预留一项的 Wave 函数分配可变长区间 |
| 3 `BuildComputeArgsCS` | CandidateCount。分别按下述一维分块公式为细剔除准备计算调度参数 | 12 字节 `D3D12_DISPATCH_ARGUMENTS` 数组，供计算 ExecuteIndirect |
| 4 `CullMeshletsCS` | Candidates、CandidateCount、Objects、GroupInfo、Transforms、GeometryTable、深度或阴影 BinRanges、颜色 BinRanges、模型数组。每线程读一对，在正确模型内读取第 4 节球并按实例变换测试 | 通过项用 Wave 前缀与每 Wave 一次原子加紧凑写 `VisibleMeshlets[]` 和 `VisibleCount`。同一线程按组查各有效阶段的 bin，用 `WaveReserveOne` 分配位置，写 `BinnedIndices[first+rank]=visibleIndex`。跳过无效 bin |
| 5 `BuildMeshDispatchArgsCS` | BinCounts、固定段表 `{bin,offsetInBin}`。每段一线程，`n = count > offset ? min(65535,count-offset) : 0` | 每段写 `Args = {n,1,1}` 及 `CommandCount = uint(n>0)`，包括清空上帧非空段 |
| 6 `Draw` | CPU 按阶段切 PSO，按该批固定段设置 `b0 space3 = first + offsetInBin`。对段 s 调用 `ExecuteIndirect(signature, args, 12*s, 1, commandCounts, 4*s)`（按项目封装参数顺序） | 命令签名仅含 DISPATCH_MESH。MS 以 `BinnedIndices[段起点+GroupID.x]` 选可见对，按对象找变换、材质、所属 Geometry 和独立模型缓冲 |

每视图先清 InstanceCounts、CandidateCount，细剔除前清 VisibleCount 和全部有效阶段的 BinCounts。passIndex 为本视图最后一个有效阶段（0 仅深度，1 深度和颜色，2 仅阴影）。单阶段时 t7、u4、u5 绑定同阶段的有效资源，着色器不访问这些槽位。融合内核使用 16 个根参数。数据尾部无需清零。Indirect All 令第 1、4 步 forceAll，保留压紧、展开、分批和命令生成。开启 GPU Cull 后相同几何的不同实例可能只剩不同的局部子集，不能再按 `M×N` 的规则读取。例中可见对 `(7,0),(7,3),(12,3)` 对应同批三个组，既保留两次局部 3，又没有假定实例 12 可见局部 0。不同模型同 PSO 可以进入同一批。

**计算调度分块。** 直接发出的实例、展开、段表 CS 复用当前 dispatchBase 方式，按每批最多 65535 组拆分，展开的 base 以槽位计。对步骤 3，令 `L=65535×64`。按 C 预留 `ceil(C/L)` 份计算参数，每段 base 为 `s*L`，每段组数为 `count>base ? ceil(min(count-base,L)/64) : 0`，y=z=1。CPU 对静态段设置 base，使用已有计算间接签名。空段令该段命令计数为 0，非空为 1。有效线程用 `base + SV_DispatchThreadID.x` 并检查实际计数。所有计数和索引只限定在本帧、该视图与对应阶段。首版显式展开便于核验，暂不引入隐式工作队列。

**状态。** `FillBuffer` 后切 UAV。每个写入者结束后，后续 CS/MS 要读的缓冲从 UAV 转 NON_PIXEL_SHADER_RESOURCE，参数及命令计数转 INDIRECT_ARGUMENT。相同 UAV 在不同分块间继续读改写时插入 UAV barrier。下一帧重复利用计算参数前从 INDIRECT_ARGUMENT 转回 UAV。图形绘制前提交屏障并重新绑定场景堆，下一帧写入前恢复目标写状态。主视图可见对、主颜色索引与参数至少活至主颜色消费结束。常规帧禁止 CPU 读回计数。

**边界测试。** 观察空间单位平面为 `(n,d)`。球心按 `view × world` 变换，令 A 为局部到观察空间的线性变换，s 为 A 的最大列长。Meshlet 路径的实例测试和细剔除统一使用 `radius = r × max(s, length(transpose(A) × n))`，其中 r 为局部半径。正交缩放时与原尺度一致，剪切时由平面支撑半径补足低估。将该式放在 Meshlet 的 CS 变体和直接路径的球测试中，排序距离仍用原定义。只在 `dot(n,center)+d+radius < -epsilon` 时排除，相切和不确定项保留。两级、直接绘制及 CPU 核验统一 `epsilon = 1e-5 × max(1, abs(dot(n,center)), abs(d), radius)`。Indexed 保留现有公式及阈值，分别核验各自集合。法线锥和遮挡不参与测试。

### 8. 核验接口与实施验收

保留 `Renderer/Verify GPU Frame`。`GpuDrivenDiagnostics` 按当前后端选择数据格式。Indexed 保留原 14 字命令核对。Meshlet 在请求帧复制该视图的组内有效 ID 与计数、展开对、可见对、有效阶段的批次范围、索引、段参数和计数。静态几何球和描述通过核验时的只读副本或同帧 GPU 复制取得，不长期保留第二份顶点。保存实际相机平面、变换和对象映射快照。按既有 RecordCopies → 恢复状态 → 提交 → 等待本次 fence → WaitAndVerify 执行。CPU 帧报告跳过。

- CPU 从场景候选逐项遍历，独立计算实例和局部球可见性，按 `(itemIndex,meshletID)` 对比多重集。批次依据各阶段真实管线重算。按命令实际覆盖区间逆查对，检查重复、遗漏、越界、空段、参数、材质和变换。报告第一个差异及期望和实际值。GPU 原子追加顺序无需一致。
- 每视图分别报告候选和可见实例、实例通过后的候选 Meshlet 及三角形、细剔除后留下的 Meshlet 及三角形。用描述的 triangleCount 求和。另按阶段报非空批数、有效间接命令数、调度组数和三角形数，避免把深度和颜色相加当成一次可见性收益。
- 以真实 Bistro 默认机位和大网格横穿视锥边缘的机位验收。至少一个机位满足 `细剔除后三角形 < 实例剔除后三角形`，且确认最终命令消费了减少后的集合。全量帧与 CPU 绘制、两种后端之间固定姿态与抖动，检查主深度、阴影深度和后处理前颜色。只接受可定位到浮点、量化或同深度边界的差异。缺面、错误 UV、漏灯、混合逆序和残帧均失败。
- 仓库自带场景只有一个 Bistro Model，不能覆盖跨模型绑定和蒙皮。验证时在 `tmp/<任务>/` 引用真实独立模型、重复节点和真实蒙皮动画，补充多范围及透明重叠。使用实际引擎加载并核对命令。若资产或设备不可用，逐项标为未验证，禁止把回退帧算作 Meshlet 通过。
- Profile 计时沿用现有标记，分开记录实例、展开、细剔除与分批合计、参数生成、深度、阴影、颜色及总帧。列出两套资产字节、各自常驻显存、共享显存与临时上限。相同条件下比较 Indexed GPU Cull 与 Meshlet GPU Cull，另用同后端全量帧和候选统计解释差异。按 [时钟规则](../../../memory/gpu-clock-comparison.md) 分开报告默认和同频结果。单次核验、分析器和无分析器采样分离。

## Risks / Trade-offs

- [双驻留] → 两份独立缓存和缓冲增加磁盘与显存。只按模型保存一次，两种提交共享同后端数据，不缓存所有模型的 CPU 顶点副本。
- [显式候选开销] → 视锥内占比高时多次计算和写入可能抵消收益。先对照实际三角形数与 GPU 时间，不以历史离线估算或命令条数作提速承诺。
- [绑定及设备限制] → 独立检查直接和间接能力，几何表容量、Wave 与绑定级别仅限制需要它们的路径。保持传统路径的资源布局和功能。
- [透明、蒙皮范围] → 本案按完整双后端交付，将这两类对象的 Mesh Shader 直接提交包含在内。透明连续分组会降低填充率，蒙皮没有细剔除收益。两者不进入 GPU 无序列表。

## Migration Plan

1. 以 Indexed 当前可见集合和绘制命令为基线，先分离逻辑身份、传统资源和旧输入适配器，再接通两份新缓存。转换工具与运行时同步使用新协议。
2. 在支持设备上先验证 Meshlet CPU 与单独缓存启动，再接间接全量、两级剔除、切换和核验。保留现有默认组合。任务完整顺序见 [tasks.md](tasks.md)。
3. 运行时可切回 Indexed。回退程序版本时旧版仍读取原 `.mini`，不识别新后缀。若需删除新缓存，先确认有对应源文件或备份。实施时同步应用说明和新 ADR，保留此前决策的适用边界。
