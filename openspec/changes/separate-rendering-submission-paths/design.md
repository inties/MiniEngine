# MiniEngine 公共渲染数据与两条独立提交路径

## Context

PR #4 的基线为 `0b5e6aa0`。当前一份 Mesh 在转换时写入资产，在加载时又被写入 CPU 描述符和管线编号。[GPU 初始化](../../../MiniEngine/Rendering/GpuDrivenRenderer.cpp#L229-L258) 检查 CPU 管线数组，[GPU 管线创建](../../../MiniEngine/Rendering/Renderer.cpp#L436-L522) 复制 CPU 管线，GPU 模块还持有并提交 CPU 子集。Shader 中同一份材质被两套采样和法线代码解释。现有依赖使单独替换任一提交器都要修改另一方。

本文给出目标工程、类型、调用顺序与数据约定。代码块是接口草图，省略包含、访问修饰和无关成员。索引所指数组、所有权、有效期、错误处理、缓冲步长和调用顺序属于实现约束。行为验收见 [模型资产](specs/model-asset-cache/spec.md) 和 [绘制提交](specs/render-submission/spec.md)。

### 既有约束的取代范围

| 尚未归档的变更 | 本次取代 | 保持有效 |
|---|---|---|
| [运行时重构](../restructure-miniengine-runtime/specs/scene-rendering/spec.md) 的 scene-rendering、static-scene、engine-application | 保留原显存布局、禁止修改 HLSL、继续支持独立 ModelViewer | 当前版本缓存复用、场景文件、独立姿态、跨模型透明排序 |
| [共享几何](../add-gpu-culling-and-indirect-drawing/specs/shared-model-geometry/spec.md) 及其任务 7.3 | 原样读取 v13 缓存 | 共享重复几何、节点变换独立 |
| [间接绘制](../add-gpu-culling-and-indirect-drawing/specs/gpu-culling-indirect-drawing/spec.md) 及其设计 | 复制 CPU 管线、256 B 变换、两份材质常量、Model 工程承载渲染、查看器兼容 | 三模式、逐视图压紧、实例化、兼容分批、单帧核验 |

## Goals / Non-Goals

**Goals:**

- 公共层定义绘制对象、阶段参与条件、几何视图、材质语义、视图参数与管线状态规则。CPU 和 GPU 各自维护资源绑定、可见性结果和命令提交。删除任一路径时，另一条路径的内部代码无需修改。
- 固定拓扑下，一次加载、一次对象分类、一次静态上传。每帧只推进一次姿态、上传一次节点表。切换模式不重载资产、不新建管线、不重建命令模板。
- 新增一项剔除输入只触及 GPU 路径和对应计算 Shader。修改法线解码只触及公共计算。新增现有类别内的管线变体无需修改资产记录或命令格式。

**Non-Goals:**

- 五纹理 PBR 材质、绘制阶段（Pass）、管线状态对象（PSO）类别与有效 Shader 组合继续手工定义。无材质图、任意运行时换材质、Shader 反射生成、自动排列组合或 Render Graph。
- 不扩展 GPU 蒙皮、遮挡剔除、流式拓扑、通用间接命令格式和跨平台接口。不修改主画面的既有光照策略、GM 接口或归档资源。

## Decisions

### 1. 工程边界与文件职责

箭头表示编译依赖。Application 负责组装，Scene 和 Model 均不能反向引用 Rendering。新建 Scene 与 Rendering 两个静态库，沿用解决方案的配置、平台映射、公共属性表和 DXC 编译设置。

```text
Application ──→ Rendering ──→ Scene ──→ Model ──→ Core
    ├────────→ Scene           └──────→ Core
    ├────────→ Model
    └────────→ Core、GM
Rendering ───→ Model、Core
ModelConverter → Model、Core
```

| 拟修改或新增的文件 | 最终职责及迁移来源 |
|---|---|
| `MiniEngine.slnx`、各 `.vcxproj` 和 `.filters` | 新建 `Scene/Scene.vcxproj`、`Rendering/Rendering.vcxproj`。Application 移出 Scene 和渲染源文件，Model 移出 Renderer 与所有渲染 Shader。每份编译单元只有一个所属工程 |
| `Application/EngineApp.cpp` | 选择输入、建立加载会话、交付资源、处理失败和退出。保留现有相机覆盖、性能面板和 GM 顺序 |
| `Scene/Scene.*`、`SceneLoader.*`、`SceneNode.h` | 加载节点、持有实例、相机和环境、推进姿态。保留 SceneLoader 的加载接口，无渲染资源成员 |
| `Model/Model.*`、`Material.h`、`ModelLoader.*` | 模型资产、纹理引用、姿态、加载缓存与临时上传所有权。材质源类型从 ModelLoader.h 和 ConstantBuffers.h 收拢到 Material.h |
| `Model/MeshConvert.*`、`ModelConvert.cpp`、`BuildH3D.cpp`、`ModelH3D.*`、`ModelConverter/ModelAssimp.cpp` | 统一 v14 读写和几何共享。转换函数及其类型从 Renderer 命名空间移至 ModelConversion，调整调用者 |
| `Rendering/Renderer.*` | 设备级公共描述符堆、静态采样器设置、IBL、公共视图资源、天空盒。接管 LightManager、ParticleEffects 和 FillLightGrid Shader 的工程归属，不重写其算法 |
| `Rendering/RenderScene.*`、`RenderTypes.h` | 模型渲染资源、公共表、节点上传、几何视图与球体测试。公共枚举、视图参数及替代原 Model/ConstantBuffers.h 的渲染布局 |
| `Rendering/MeshPipeline.*` | 阶段规则、顶点布局、固定状态和变体选择。无 CPU 或 GPU 管线容器，无路径槽位 |
| `Rendering/SceneRenderer.*` | 组装两条路径，分流、回退、视图准备、目标切换、阶段调度与按需核验 |
| `Rendering/CpuRenderer.*` | 从 Renderer、MeshSorter 和 SubmitCpuSubset 收回直接提交。负责 CPU 管线、可见项、排序函数、绑定与 DrawIndexed |
| `Rendering/GpuDrivenRenderer.*`、`IndirectDrawLayout.h` | GPU 能力、私有管线、对象分组、命令模板、Cull、Build 和 ExecuteIndirect。诊断仍在 `GpuDrivenDiagnostics.*` |
| `Rendering/Shaders/` | 共同入口、宏壳文件、资源访问、材质求值及两支计算 Shader。生成头由 Rendering 工程消费 |

仅迁移工程项仍会留下 [H3D 对全局纹理堆的引用](../../../MiniEngine/Model/ModelH3D.cpp#L300-L307)。保留 H3D 文件读取、CPU 顶点和索引、材质路径、包围盒与转换，移除旧查看器专用 GPU 上传、六槽纹理表及仅供其使用的访问器。直接读入已拥有的 CPU 数组，保证失败时 Clear 能安全清理。ModelConverter 仍能通过 BuildModel 和 SaveModel 转换。归档源码与另一工作副本的 Sponza 文件无需删除。

### 2. 模型资产、文件格式和交付

#### 2.1 v14 唯一磁盘布局

保留当前文件头顺序、独立几何块、节点块、变长 Mesh、两块材质数组、纹理名和选项、动画及骨骼块。版本号改为 14。删除旧 Mesh 的 pso、srvTable、samplerTable，取消 PSOFlags 混合语义。以下字段按声明顺序存放，定宽类型沿用现有 Windows ABI。

```cpp
struct Mesh {
    float bounds[4];                         // 局部球，xyz 和半径
    uint32_t vbOffset, vbSize;
    uint32_t vbDepthOffset, vbDepthSize;
    uint32_t ibOffset, ibSize;
    uint8_t vbStride, ibFormat, depthStride, vertexFlags;
    uint16_t transformIndex, materialIndex;  // 模型局部索引
    uint16_t numJoints, startJoint;
    uint16_t numDraws;
    struct Draw { uint32_t primCount, startIndex, baseVertex; };
    Draw draw[1];
};
```

- Draw 起点为 56 B，numDraws 后有 2 B 对齐空隙，写出前清零。单项字节数统一为 `offsetof(Mesh, draw) + numDraws × sizeof(Draw)`。用静态断言锁定偏移与 12 B Draw。检查非零范围数和剩余块长度后才能前进，生产、克隆、统计、写盘、读取和 ForEachMesh 共用该公式。primCount 沿用现有含义，即索引数。
- vertexFlags 仅含 Position、Normal、Tangent、UV0、UV1、Skin。深度流实际步长由转换器写出，位置 12 B，镂空增加 4 B UV，蒙皮增加 16 B。颜色与深度顶点数及各 Draw 的 baseVertex 一致。读取时按实际步长建视图，不能在绘制端再从材质状态猜步长。
- Primitive 分组显式比较顶点特征、索引宽度、材质编号，替换原 15 位材质编号拼接。非蒙皮源网格复用时只替换局部 transformIndex，保留完整 Draw 列表并重算节点对模型边界的贡献。蒙皮继续完成 startJoint 和 numJoints 的映射。局部索引和数量在窄化前检查可表示范围。
- `MaterialConstantData` 仍为 44 B，按基础色、发光、法线缩放、金属度、粗糙度和 flags 排列。`MaterialTextureData` 保留五个 uint16 纹理索引、缺省值 0xffff 与每槽 4 位的寻址模式。保留 glTF 与 H3D 的材质语义。flags 的低五位选择 UV，位 5、6、7 表示双面、镂空、混合，高 16 位保存半精度裁切阈值。材质特征由此解码，删除转换端对 256 B 常量缓冲的断言。

版本不符、源较新、缺失缓存或源可用且指定 `-rebuild 1` 时按现有机制重建。有效 v14 在无源时仍可使用。需重建却无源则报告源路径并失败。无 v13 解析、旧字段占位或双写。

#### 2.2 取消渲染初始化回调

现有 [ModelLoader::Load](../../../MiniEngine/Model/ModelLoader.cpp#L226-L322) 用局部 UploadBuffer 和数组构造借用指针。删除 `ModelRenderInitData`、`ModelResourceInitFunc`、构造注入、回调空值检查及 `Renderer::InitializeModelResources`。职责按数据有效期拆开。

```cpp
// Model 层。键只用来关联同一加载会话返回的 Model。
using GeometryUploads =
    std::unordered_map<const Model*, std::unique_ptr<UploadBuffer>>;

class ModelLoader {
public:
    explicit ModelLoader(bool forceRebuild = false);
    std::shared_ptr<const Model> Load(const std::wstring& path,
                                      std::wstring* error = nullptr);
    GeometryUploads TakeGeometryUploads();
    void ClearCache();
private:
    std::unordered_map<std::wstring, std::shared_ptr<const Model>> cache;
    GeometryUploads pending;
};
```

模型与实例的读取面向资产语义。以下是保留或新增的关键成员，层级、动画和骨骼源数组沿用原存储。

```cpp
class Model {
public:
    uint32_t m_NumNodes, m_NumMeshes, m_NumJoints;
    uint32_t geometryBytes;
    bool hasSkin;                             // 加载时推导，不序列化
    std::unique_ptr<uint8_t[]> m_MeshData;
    std::vector<MaterialConstantData> materialConstants;
    std::vector<MaterialTextureData> materialTextures;
    std::vector<TextureRef> textures;
    template<class Func> void ForEachMesh(Func&& fn) const;
};
class ModelInstance {
public:
    const Model* GetModel() const;
    const Math::AffineTransform* GetNodeWorldTransforms() const;
    const Joint* GetSkeleton() const;
    void UpdatePose(float deltaTime);
private:
    std::shared_ptr<const Model> m_Model;
};
```

两个材质数组按相同的局部材质编号排列。读取每个唯一资产时，从模型骨骼数、各 Mesh 的骨骼范围及 Skin 属性推导 hasSkin，任一成立即为真。纹理选项、源目录和名字仅在加载期间使用。ModelLoader 沿用原 DDS 转换与 TextureManager 加载路径，保存 TextureRef。缺省槽由公共渲染资源填充。移除 Model 的 m_DataBuffer、m_MaterialConstants 和 m_GpuMaterials，以及 ModelInstance 的 GPU 上传缓冲、friend 和绑定接口。Joint 仍为姿态数据，保留在 Model，骨骼的绑定方式由 CpuRenderer 决定。

```cpp
// EngineApp::Startup 的核心顺序，错误均交给 FailStartup 后返回。
Renderer::Initialize();
ModelLoader loader(forceRebuild);
if (!SceneLoader::Load(scenePath, loader, scene, error)) { /* 失败退出 */ }
// 保留相机覆盖和初始姿态校验。
if (!sceneRenderer.Initialize(scene, loader.TakeGeometryUploads(), error))
    { /* 失败退出 */ }
// 成功后再初始化控制器、性能面板及 GM。
```

| 时点 | 所有权与失败行为 |
|---|---|
| 首次 Load | 文件直接读入唯一 UploadBuffer。解析、索引与纹理检查通过后才同时登记模型缓存和非空 pending 项。缓存命中直接返回同一只读 Model |
| 场景加载成功 | Scene 实例通过 shared_ptr 持有 Model。TakeGeometryUploads 一次性移出整张表并清空 pending。其键是稳定模型身份，值独占缓冲。一次加载会话只交付一次，不再用该会话创建第二份场景。ClearCache 同时清除未交付项 |
| SceneRenderer 初始化 | 按值接收表，传给 RenderScene 消费。每个有几何的唯一 Model 必须命中一次且大小吻合。按实例首次出现顺序建资源，不依赖哈希迭代顺序。空模型不创建零长度缓冲 |
| 上传结束 | 现有 [同步初始化拷贝](../../../MiniEngine/Core/CommandContext.cpp#L593-L606) 完成后立即移除对应项。渲染器不能长期保存加载器或上传缓冲指针。重复实例直接查已创建的模型资源 |
| 中途失败 | 未交付项由 loader 析构，已交付的剩余项由初始化调用释放。已创建的场景显存按第 10 节逆序释放。错误携带资产路径或实例和局部索引。必需资源错误不能降级成 CPU 回退 |

这种交接保留 SceneLoader 接口和一次读入。代价是多模型的待上传数据可能同时占用内存。长期把 UploadBuffer 放入只读 Model 会让已完成的上传与资产同寿命，继续使用初始化回调则把渲染顺序留给加载器，两者均不采用。

### 3. RenderScene 的数据模型

```text
Scene 持有 ModelInstance ─→ 只读 Model（Mesh、Draw、材质资产、TextureRef）
            │ 每实例每个 Mesh
            ▼
       RenderItem[i] ─ geometryIndex ─→ Geometry ─→ 模型几何缓冲与 Draw 列表
            ├──────── materialIndex ─→ RenderMaterial 与显存 Materials 同下标
            ├──────── transformIndex → 本帧节点表 Transforms
            └──────── instanceIndex ─→ 姿态、骨骼及节点起点
```

```cpp
struct ModelRenderResources {
    ByteAddressBuffer geometryBuffer;
    uint32_t materialBase;
};

struct Geometry {
    D3D12_VERTEX_BUFFER_VIEW colorVB, depthVB;
    D3D12_INDEX_BUFFER_VIEW ib;
    uint8_t vertexFlags;
    Math::BoundingSphere localBounds;
    const Mesh::Draw* draws;           // 借用只读 Model，连续 drawCount 条
    uint32_t drawCount;
};

enum class AlphaMode { Opaque, Mask, Blend };
struct RenderMaterial {
    AlphaMode alpha;
    bool twoSided;
    uint32_t textureTable, samplerTable;  // 描述符堆绝对下标
};

struct RenderItem {
    uint32_t geometryIndex, materialIndex;
    uint32_t transformIndex, instanceIndex;
    uint16_t startJoint, numJoints;
};

struct SceneTransforms {
    std::vector<uint32_t> base;        // 按 Scene 实例编号
    uint32_t nodeCount;
    ByteAddressBuffer buffer;
};

struct RenderScene {
    std::vector<std::unique_ptr<ModelRenderResources>> models;
    std::vector<Geometry> geometries;
    std::vector<RenderMaterial> materials;
    std::vector<RenderItem> items;
    ByteAddressBuffer materialBuffer;
    SceneTransforms transforms;

    bool Initialize(const Scene&, GeometryUploads&, std::wstring& error);
    void UploadTransforms(GraphicsContext&, const Scene&);
    void Shutdown();
};
```

模型资源使用稳定地址，避免复制 GPU 资源包装对象。Draw 指针仅指向 Scene 持有的只读 Model 的固定网格块。初始化后冻结数组，提交器只接收只读场景数据。场景内不保存另一份纹理引用、全量世界包围球表或通用实例缓冲。

#### 3.1 建表顺序与去重条件

1. 按 Scene 实例顺序累计节点数，`base[i]` 为第 i 个实例之前的节点数。用 64 位检查总字节数再交给 Core。每实例有独立节点区间，引用同一 Model 也不共用姿态。
2. 初始化临时表以 `const Model*` 找到模型资源序号和局部 Mesh 到 Geometry 的映射。首次出现才上传几何、分配材质并计算映射。
3. 同一模型内以两套顶点范围、步长、布局、索引范围与格式、完整有序 Draw 三元组判断几何相等。相同范围的局部球来自相同源几何。复用前核对其一致性。不同模型的相同字节偏移不能合并。创建视图时一次性把 GPU 地址加上对应字节偏移。Draw 的 startIndex 与 baseVertex 始终相对视图，不再加缓冲偏移。
4. 每个实例的每条 Mesh 记录产生一项 RenderItem。按下式换算局部索引。模型材质起点等于首次追加该模型前的全局材质数。验证局部编号、几何块范围、蒙皮范围和全局加法后才写表。

```text
item.geometryIndex  = meshToGeometry[model][localMeshOrdinal]
item.materialIndex  = models[modelId]->materialBase + mesh.materialIndex
item.transformIndex = transforms.base[instanceIndex] + mesh.transformIndex
localNode           = item.transformIndex - transforms.base[item.instanceIndex]
```

5. RenderScene::Initialize 返回前释放临时映射。CPU 剔除从对应实例的 GetNodeWorldTransforms()[localNode] 取仿射变换，不能用全局编号下标访问实例内数组。蒙皮绘制绑定 `GetSkeleton() + startJoint` 开始的 numJoints 条记录。

同一节点的车身和玻璃可以指向不同 Geometry 和材质，但共享一个 transformIndex。两只轮胎可共享 Geometry 而拥有不同 transformIndex。局部球属于 Geometry，逐 RenderItem 剔除。GPU 将局部球复制到 GpuObject，以便只读对象表和变换表就能完成剔除。

#### 3.2 两条路径共享的显存记录

```cpp
struct TransformData {
    float world[4][4];       // 按列，偏移 0
    float worldIT[3][4];     // 逆转置矩阵三列，偏移 64，每列 w 清零
    float padding[4];        // 偏移 112
};
struct GpuMaterial {
    MaterialConstantData values;       // 44 B
    uint32_t textureBase, samplerBase; // 偏移 44、48
    uint32_t reserved[3];
};
```

| 共享数据 | 构造和更新 | 直接绑定 | 间接绑定 |
|---|---|---|---|
| Transforms，128 B/节点 | RenderScene 从每个实例读取一次姿态，写世界矩阵和逆转置矩阵 | 根 SRV 字节偏移 `128 × transformIndex`，VS 读第 0 项 | 绑定整表，Cull 和 VS 读 `obj.transformIndex` |
| Materials，64 B/材质 | 初始化时按模型材质顺序构造一次、整表上传一次，随后释放临时打包数组 | 根 SRV 字节偏移 `64 × materialIndex`，PS 读第 0 项 | 绑定整表，PS 读 VS 传入的全局材质索引 |

C++ 用现有 ByteAddressBuffer 分配资源，通过 [SetBufferSRV](../../../MiniEngine/Core/CommandContext.h#L527-L531) 绑定 GPU 地址。HLSL 按 `StructuredBuffer<TransformData>` 和 `StructuredBuffer<GpuMaterial>` 解释，不使用该包装类的原始视图，避免 Core 的 StructuredBuffer 额外创建 UAV 计数器。用 sizeof、offsetof 锁定 C++ 布局。HLSL 变换记录使用 4 个 float4 世界列、3 个 float4 法线列和 1 个 float4 填充。保留当前按列重建矩阵的乘法方向。两端共同消除原 256 B 常量步长和手写 Load 偏移。

每帧所有节点共用一次 ReserveUploadMemory 和 CopyBufferRegion，尊重返回分配的 Offset，再转入 GENERIC_READ。空表不分配或绑定。128 B 比 112 B 多出 16 B，便于每项根地址按记录步长对齐，且无需为直接绑定保留 256 B 的 CBV 间距。每帧动态骨骼仍由 CPU 路径另行绑定。

#### 3.3 纹理及采样器

TextureManager 缓存实际纹理，Model 的 TextureRef 保证它们在场景内存活。Renderer 管理原来的两个 shader-visible 堆、公共区和采样器组合缓存。RenderScene 只保存表位置。公共资源接口集中到 Renderer，向提交器提供堆绑定操作、各表的起始句柄和已填好的视图参数，禁止公开堆变量或替提交器决定根槽号。

- 纹理堆 4096 项，前 8 项按原序保留给环境、SSAO、阴影和灯光。采样器堆 2048 项，起点 0。材质槽依次为基础色、金属度与粗糙度、遮蔽、自发光和法线，默认依次白、白、白、黑透明和默认法线。按 addressModes 复用整组采样器。
- 分配前核对所有唯一模型的纹理索引、纹理总数与去重后的新采样器组合。CPU 用 RenderMaterial 的绝对下标绑定两张五槽表。GPU 把纹理表绑定到堆下标 8，故 `textureBase = textureTable - 8`，`samplerBase = samplerTable`。所有下标单位均为描述符个数。只在构造 GpuMaterial 时转换一次，先检查减法及末槽范围。
- 保留 IBL 更新和 SSAO、阴影资源版本变化时的描述符刷新。每个提交器在切换根签名后先绑定两种堆再设置表，不依赖前一个阶段遗留的绑定。

#### 3.4 公共接口的收缩

```cpp
namespace Renderer {
    void Initialize();
    void UpdateGlobalDescriptors();
    void FillViewConstants(GlobalConstants&, const Math::BaseCamera&);
    void BindSceneHeaps(GraphicsContext&);
    DescriptorHandle TextureHandle(uint32_t absoluteIndex);
    DescriptorHandle SamplerHandle(uint32_t absoluteIndex);
    void DrawSkybox(GraphicsContext&, const Math::Camera&);
    void Shutdown();
}
bool IntersectMeshSphere(const Math::BoundingSphere& localBounds,
    const Math::AffineTransform& nodeWorld, const Math::AffineTransform& view,
    const Math::Frustum& viewFrustum, float* distance = nullptr);
```

`Renderer::BindSceneHeaps` 只设置两个堆。提交器从公共函数取得句柄，在自己的根槽中调用 SetDescriptorTable。原 IBL 和 BeginShadow、EndShadow 接口继续可用。FillViewConstants 只改本视图的相机和环境字段，调用方提供同一帧的太阳参数与阴影矩阵。`IntersectMeshSphere` 随 RenderScene 的公共几何计算实现，诊断用同样的局部球类型。

| 从 Renderer.h 移除 | 接替者 |
|---|---|
| `InitializeModelResources`、`FillNodeConstants` | 加载器读取资产，RenderScene 初始化和上传，公共堆由 Renderer 分配 |
| `InitializeInstanceBuffers`、`UploadModelInstance`、`SubmitModel`、`SubmitModelInstance` | 删除旧单实例入口，不提供兼容调用 |
| `MeshSorter`、`SubmitMesh`、`GetPSO`、`sm_PSOs`、直接绑定根槽 | CpuRenderer 的 Prepare、Draw 和私有缓存，阶段目标交给 SceneRenderer |
| `SupportsGpuDrawing`、`ResolveGpuPSO`、`GetGpuPSO`、各 GPU 签名和计算 PSO 访问器、`BindGpuGraphicsDescriptorTables` | GpuDrivenRenderer 的能力查询、私有绑定和提交函数 |

### 4. 公共阶段规则和 PSO 选择

```cpp
enum class RenderPass { Depth, Opaque, Shadow, Transparent, Count };
enum class ViewId { Main, Shadow };
enum class DrawingMode { CPU, IndirectAll, GpuCull };
enum class ShaderFamily { DepthOnly, CutoutDepth, Default };
enum class DepthMode { Write, Equal, ReadOnly };

struct MeshPipelineKey {
    RenderPass pass;
    uint8_t vertexFlags;
    ShaderFamily shader;
    DepthMode depth;
    bool twoSided;
};

bool SelectPipeline(RenderPass pass, bool separateZ,
                    const Geometry&, const RenderMaterial&, MeshPipelineKey& out);
void ConfigureMeshState(GraphicsPSO&, const MeshPipelineKey&);
const D3D12_VERTEX_BUFFER_VIEW& SelectVertexView(const Geometry&, RenderPass);
```

`SelectPipeline` 在初始化时使用，返回 false 表示该项不参加该阶段。它只输出语义，不引用已创建的管线。`ConfigureMeshState` 配置输入布局、拓扑、光栅化、深度、混合、颜色和深度目标格式。`SelectVertexView` 只在 Depth 和 Shadow 返回 depthVB。索引视图和 Draw 列表不变。

| 阶段 | 参与条件 | 顶点与着色器 | 固定功能状态 |
|---|---|---|---|
| Depth | 非混合，且开启独立深度或属于镂空材质 | 位置流，镂空增加预选 UV 并使用 CutoutDepthPS，纯深度无 PS | 主深度写，零颜色目标。沿用普通默认剔面、镂空双面 |
| Shadow | 所有非混合对象 | 与 Depth 共用几何与变体 | 阴影深度格式和偏置，普通与镂空分别用原阴影剔面规则 |
| Opaque | 所有非混合对象 | 完整颜色流及 Default VS/PS | 有深度预写时 Equal，其他 Write。关闭混合，按材质双面标志剔面 |
| Transparent | 仅 Blend，CPU 提交 | 完整颜色流及 Default VS/PS | 只读深度、预乘 Alpha，按材质剔面，跨模型从远到近 |

主视图对应 Depth、Opaque、Transparent，阴影视图只对应 Shadow。天空盒为单独的固定管线，仍在不透明之后、透明之前。条件中的“预写”对镂空始终成立。关闭 Separate Z Pass 时，仍执行镂空深度。CPU 准备这一配置下普通不透明颜色的写深度变体。

#### 4.1 预定义、创建、查找和绑定

1. 编译时由壳文件确定字节码。深度族的键只保留位置、蒙皮及镂空所需信息，忽略颜色切线和 UV1。颜色族保留实际输入布局，Shader 选择索引为 `(hasTangent ? 2 : 0) | (hasUV1 ? 1 : 0)`。是否有 UV0 影响输入槽，即使字节码相同也不能混用错误布局。材质编号与节点编号不进入键。
2. 设备初始化时创建公共天空盒和公共资源。CPU 与 GPU 模块各自拥有私有根签名、编译字节码表和管线集合，按设备生命周期复用。先检查设备能力，再创建 GPU 专属签名、Cull 与 Build 计算管线。根签名对象地址在关联 PSO 存活期内稳定。
3. 场景初始化时，CPU 为全部对象解析两种独立深度策略。GPU 只为候选解析开启策略的三个可能阶段。各模块私有的 `ResolvePSO(key)` 先查其键到 uint32 编号的映射，缺失时从空 GraphicsPSO 应用公共状态，装入本路径签名和变体后 Finalize，复用 Core 缓存。同一路径最终为同一原生管线的键复用编号，避免额外分批。格式取本次设备固定的颜色、主深度和阴影格式。
4. 场景级结果只存编号。CPU 以 RenderItem 下标取得各阶段编号，GPU 以实例组取得各阶段编号。无效编号为 UINT32_MAX，0 为有效管线。禁用复制对方 PSO、读取对方数组、8 位返回、`+1` 或 `+4` 邻接约定。使用过程中不持有可扩容容器的元素地址。
5. 帧内只选择预建列表和绑定编号，不调用管线创建。以同一片镂空树叶为例，深度和阴影共用裁切字节码，但目标格式与偏置不同，颜色另用相等深度。三者各有管线，直接和间接又使用各自的资源布局。无需枚举全部理论组合。

绑定模式通过两套私有集合区分，公共键无需重复加入路径标志。通用 PSO 工厂或反射生成器会增加另一套状态描述，当前显式规则已足够。

### 5. SceneRenderer 与两条提交路径

```text
SceneRenderer ─┬─ 持有 RenderScene、CPU 专属索引、两个视图和模式状态
               ├─ 调用 CpuRenderer       ─┬─ 只读 RenderScene
               └─ 调用 GpuDrivenRenderer ─┴─ 复用 MeshPipeline 与公共设备资源
GpuDrivenFrameVerifier ─→ 只借用诊断资源和公共视图，不调用 CpuRenderer
```

```cpp
struct RenderView {
    ViewId id;
    const Math::BaseCamera& camera;
    GlobalConstants globals;           // 独立副本，含该视图的相机参数
};
struct FrameOptions {
    DrawingMode mode;                  // 已解析的实际模式
    bool separateZ, needColor;
};

class SceneRenderer {
public:
    bool Initialize(const Scene&, GeometryUploads uploads, std::wstring& error);
    void Render(const Scene&);
    void Shutdown();
    static void ShutdownDeviceResources();
private:
    RenderScene data;
    std::vector<uint32_t> directOnly;
    CpuRenderer cpu;
    GpuDrivenRenderer gpu;
    // 保留当前主视口、裁剪、阴影相机、模式及回退原因日志状态
};
```

RenderView 在 Render 调用内有效，两个提交器不得跨帧保存 camera 引用。Renderer::FillViewConstants 由 SceneRenderer 对主视图和阴影视图各填一次。公共层保存当前阶段的视口和目标，提交器不接收可修改的目标或视口列表。

#### 5.1 初始化分流

```text
RenderScene.Initialize(scene, uploads)
cpu.Initialize(data)                           全量项，两种深度策略
gpu.QuerySupport(reason)                       只检查设备，不创建 PSO
若支持，按实例顺序遍历 items 一次
    若模型含蒙皮，或材质为 Blend       → directOnly
    否则                              → candidates
gpu.Initialize(data, candidates, error)         候选非空时建立专属资源
释放 candidates
```

分流时检查 `scene.GetInstance(item.instanceIndex).GetModel()->hasSkin` 和 `data.materials[item.materialIndex].alpha`。整模型标记覆盖同一模型中的刚性 Mesh，避免部分走间接提交。支持时两份索引互斥且覆盖全部 RenderItem。候选保持原序，GPU 内部自行重排。CPU 模式不保留全量索引副本。

| 选择和条件 | CPU 准备范围 | GPU 准备范围 |
|---|---|---|
| CPU（默认） | items 全集 | 无 |
| Indirect All | directOnly | 所有候选，跳过六面判定，仍按组压紧和生成命令 |
| GPU Cull | directOnly | 分视图测试候选 |
| 整帧回退 | items 全集，即使 directOnly 为空 | 无，保留可用静态资源供恢复 |

能力要求沿用 Resource Binding Tier 2、WaveOps、x64 SM 6.2 或 ARM64 SM 6.0。设备不支持时不初始化间接管线。无候选、间接专属表或命令容量超限时标记不可用，释放部分专属资源并保留原因。Separate Z Pass 关闭仅影响当帧选择，不能在初始化时永久跳过候选构建。公共几何、材质、节点索引损坏或必需资源失败直接按初始化错误退出。每帧一次读取开关，按请求模式、实际模式和原因变化记录日志。

#### 5.2 CPU 直接提交

```cpp
struct CpuItemPipelines {
    uint32_t depth, shadow;
    uint32_t opaqueWrite, opaqueEqual, transparent;
};
struct CpuDrawItem {
    uint32_t itemIndex, psoIndex;
    float distance;
};

class CpuRenderer {
public:
    bool Initialize(const RenderScene&, std::wstring& error);
    void Prepare(const Scene&, const RenderScene&, const RenderView&,
                 const FrameOptions&, const std::vector<uint32_t>& directOnly);
    void Draw(GraphicsContext&, const Scene&, const RenderScene&,
              const RenderView&, RenderPass);
    void Shutdown();
    static void ShutdownDeviceResources();
private:
    std::vector<CpuItemPipelines> pipelinesByItem;
    std::array<std::vector<CpuDrawItem>, size_t(RenderPass::Count)> draws;
    // 私有直接绑定根签名、PSO 与编号缓存
};
```

- `pipelinesByItem[i]` 对应 `items[i]`。只建立该项可能用到的管线，其他字段初始化为无效编号。镂空总使用 opaqueEqual，普通项按 separateZ 选择 opaqueEqual 或 opaqueWrite。Blend 只有 transparent。公共规则生成的结果决定哪些字段有效。
- Prepare 只重置本视图的列表。主视图重置 Depth、Opaque、Transparent，阴影只重置 Shadow。准备阴影不能破坏稍后还要使用的主颜色和透明列表。CPU 模式遍历全量，间接模式只遍历 directOnly。**空子集表示没有直接绘制，不能解释为全量。**
- 两种范围都调用同一个收集函数。跳过没有活动阶段的项，以公共 IntersectMeshSphere 测试局部球，沿用世界矩阵最大轴尺度和视空间球心求半径与距离。距离取 `max(0, -centerVS.z - radius)`。主视图一次可见判定向多个列表写项，阴影另测。
- 内部排序函数按距离升序排列深度、阴影和不透明，透明按距离降序跨模型排序。等距依次比较 PSO 编号、原始 RenderItem 编号。保留完整 uint32 索引，删除 MeshSorter 类、位域排序键与当前阶段游标。
- Draw 只消费指定阶段列表。绑定自己的图形根签名、公共堆表和视图参数，逐项绑定变换与材质、定长纹理和采样器表、可选骨骼、实际 PSO 与几何视图。对每个 Draw 调用 DrawIndexed。空列表立即返回，不替其他路径设置状态。

#### 5.3 GPU 间接提交

```cpp
enum class GpuInitResult { Ready, Unavailable, Error };
class GpuDrivenRenderer {
public:
    static bool QuerySupport(std::wstring& reason);
    GpuInitResult Initialize(const RenderScene&,
        const std::vector<uint32_t>& candidates, std::wstring& reason);
    void Prepare(GraphicsContext&, const RenderScene&,
                 const RenderView&, const FrameOptions&);
    void Draw(GraphicsContext&, const RenderScene&,
              const RenderView&, RenderPass);
    DiagnosticResources GetDiagnosticResources();
    void Shutdown();
    static void ShutdownDeviceResources();
private:
    ByteAddressBuffer objects, groups;
    ViewBuffers mainView, shadowView;
    PassBuffers depth, opaque, shadow;
    // 私有图形、Cull、Build 根签名和 PSO，私有 CommandSignature
};
```

Initialize 返回 Ready 才允许 Prepare 和 Draw。Unavailable 由 SceneRenderer 统一回退，Error 携带错误明细终止启动。Prepare 在主视图执行 Cull、Build Depth 和按需 Build Opaque，阴影视图执行独立 Cull 与 Build Shadow。Draw 只消费同一视图的已准备阶段。GPU 不接受 Scene、MeshSorter、骨骼数组、CPU 管线或 CPU 子集。删除原有 SubmitCpuSubset、ResolveMode 与独立 m_MaterialsBuffer。

两条路径的 PSO 缓存和根签名按设备创建和释放，存放在各自实现文件的私有状态。场景实例的 Shutdown 只清列表、关联编号及实例缓冲。设备结束时由上层分别调用两条路径的设备清理函数，先清 PSO 和命令签名，再销毁对应根签名。保留显式调用，避免为不同的 Prepare 参数设计共同虚基类。

### 6. GPU 数据、命令与诊断

```cpp
struct GpuObject {                       // 32 B
    float localSphere[4];
    uint32_t transformIndex, materialIndex, groupID, reserved;
};
struct InstanceGroup { uint32_t firstObject, objectCount; };
struct DrawItem      { uint32_t groupID, batchID; };
struct BinRange      { uint32_t firstCommand, capacity; };
struct PipelineBatch { uint32_t psoID, firstCommand, capacity; };
struct GroupKey {
    uint32_t geometryIndex;
    std::array<uint32_t, 3> passPSO;     // Depth、Opaque、Shadow，缺席为无效编号
};
struct ViewBuffers {
    ByteAddressBuffer visibleIDs, instanceCounts;
};
struct PassBuffers {
    ByteAddressBuffer drawItems, binRanges, templates, commandCounts;
    IndirectArgsBuffer args;
    std::vector<PipelineBatch> batches;
    uint32_t templateCount;
};
```

固定一份间接阶段枚举表 `{Depth, Opaque, Shadow}`。以上 3 从该表长度取得，分组、哈希、模板、诊断均遍历同一表。公共 Transparent 不分配间接缓冲，也不能直接用公共 Count 代替有效间接阶段数。

1. **分组。** 对每个候选取得 Geometry 和分阶段 GPU 管线编号。按 GroupKey 分组，逐元素比较和哈希。transformIndex 和 materialIndex 只写入对象，材质不同且几何与各阶段状态兼容时可合组。按组连续拼接对象，firstObject 为组大小前缀和，ObjectID 是拼接后下标。临时组成员与键在上传后释放。
2. **建模板。** 每个参与阶段内，每组每条 Draw 生成一个模板。用公共几何视图和原 Draw 范围，按管线、组、Draw 序号排序。相同实际管线的连续段形成 PipelineBatch 与 BinRange。每批 capacity 等于最坏情况下的模板数，firstCommand 为容量前缀和。当前阶段内签名、堆、拓扑和目标一致才能只按 PSO 分批。
3. **Cull。** 每视图 visibleIDs 容量为候选数，instanceCounts 长度为组数。清计数后转 UAV，按现有 wave 聚合写到 `firstObject + 组内排名`。空组不产生实例。完成后两表转 NON_PIXEL_SHADER_RESOURCE。主视图结果保留到 Opaque 完成。
4. **Build。** 每阶段独立清 commandCounts，其长度为批次数。args 容量为模板总数。实例数为零时跳过，其他模板按 batchID 聚合预留位置，拷贝模板并只回填 InstanceCount。两次计算均保留 64 线程组、dispatchBase 分段及分段间 UAV 屏障。结束后 args 和 commandCounts 转 INDIRECT_ARGUMENT。有效计数以外的历史记录不会执行。
5. **Draw。** 每批设置实际 PSO，执行 `ExecuteIndirect(signature, args, firstCommand × 56, capacity, commandCounts, batchID × 4)`，偏移按 64 位字节数计算。VS 经 `VisibleIDs[visibleBase + SV_InstanceID] → Objects[objectID]` 取得变换和材质索引。没有模板的阶段不分配、不调度。

#### 6.1 固定的间接命令布局

| 参数顺序 | DWORD 起点 | 字节起点 | 大小 |
|---|---:|---:|---:|
| 写入图形根参数 0 的 visibleBase | 0 | 0 | 4 B |
| VertexBufferView，IA 槽 0 | 1 | 4 | 16 B |
| IndexBufferView | 5 | 20 | 16 B |
| DrawIndexed | 9 | 36 | 20 B |

visibleBase 取 firstObject，StartInstanceLocation 为 0。InstanceCount 是 DrawIndexed 内偏移 4 B 的字段，即整条命令第 10 个 DWORD（从 0 计）。`IndirectDrawLayout.h` 以 C++ 和 HLSL 均能包含的整型常量给出字偏移、14 个 DWORD 及派生步长。CPU 模板使用 DWORD 数组按偏移复制，避免自然对齐插入空隙。签名构造与模板打包放在同一实现文件，按原生参数大小及 offsetof 校验。Build 和诊断引用同一布局。新增普通材质字段无需改变命令。

#### 6.2 单帧核验

```cpp
// GpuDrivenFrameVerifier，保留栈上单帧实例
void RecordCopies(GraphicsContext&, const GpuDrivenRenderer::DiagnosticResources&,
                  bool includeShadowAndColor);
bool WaitAndVerify(uint64_t fenceValue, const Scene&, const SceneTransforms&,
                   const Math::BaseCamera& mainCamera,
                   const Math::BaseCamera& shadowCamera, DrawingMode effectiveMode);
```

SceneRenderer 只在 Verify GPU Frame 请求时构建临时验证器。GetDiagnosticResources 借出对象、组、活动视图和阶段的缓冲及批次信息。先预检所有来源再录制拷贝，保留原资源状态恢复。Finish 后用该帧栅栏等待一次，按相机和同帧姿态复算可见对象集合及命令多重集合。允许 wave 输出顺序不同。CPU 模式报告跳过。SSAO 调试仅核验主视图和 Depth。常规帧不读回。诊断使用公共球体测试，不经 CPU 绘制列表，不保留跨帧回读资源。

### 7. Shader 变体与绑定

#### 7.1 文件及调用关系

沿用 `.vcxproj` 按入口文件编译为不同的字节码头。保留 `GpuDefaultNoTangentVS.hlsl` 这类壳文件，内容仅为 `#define GPU_DRIVEN 1`、必要的特征宏和 `#include "DefaultVS.hlsl"`。直接路径不定义 GPU_DRIVEN。凡使用存在性判断的宏，关闭时均不定义。壳文件不声明资源，也不实现 main。

| 切线 | UV1 | 变体下标 | 颜色文件名前缀 |
|---|---|---:|---|
| 无 | 无 | 0 | DefaultNoTangentNoUV1 |
| 无 | 有 | 1 | DefaultNoTangent |
| 有 | 无 | 2 | DefaultNoUV1 |
| 有 | 有 | 3 | Default |

直接路径为前缀接 VS、SkinVS 或 PS，间接路径在前缀前加 Gpu，只有 VS 和 PS。DepthOnly 仅需 VS，CutoutDepth 有 VS 和 PS。两者沿用同样的蒙皮和 Gpu 命名规则。`ENABLE_SKINNING` 只影响直接顶点变体，`NO_TANGENT_FRAME` 等布局宏保留。天空盒及计算 Shader 各自独立。无需增加自动变体生成步骤。

```text
DefaultVS / DepthOnlyVS / CutoutDepthVS
    → ObjectAccess.hlsli → 公共顶点变换 → 位置及本阶段要传给 PS 的属性
DefaultPS      → MaterialAccess.hlsli → MaterialEvaluation.hlsli → SurfaceProperties → PBR / IBL
CutoutDepthPS  → MaterialAccess.hlsli → MaterialEvaluation.hlsli 中的 Alpha Test
CullInstancesCS → 共享 TransformData 及取矩阵函数，独立的可见性计算
BuildDrawCommandsCS → IndirectDrawLayout.h 与 GPU 专属批次记录
```

- `Common.hlsli` 仅保留公共采样器和通用工具。共享记录及矩阵读取从 `GpuScene.hlsli` 提取到 `SceneData.hlsli`。GpuScene 只保留间接对象、组和计算所需记录。直接变体不引入无界数组或 wave 函数。
- `ObjectAccess.hlsli` 封装实例输入和材质编号传递。`LoadObject(instanceID)` 在直接路径返回两个零下标，间接路径用 visibleBase、VisibleIDs 和 Objects 解析。`LoadTransform(index)` 返回相同的节点记录。Default 和 Cutout 通过配对的 VS 输出和 PS 输入传递 `nointerpolation uint materialIndex`，直接路径恒为 0。纯深度无需传材质。三个 VS 共用位置变换，保持蒙皮和矩阵运算顺序，颜色 VS 另算切线和法线。
- `MaterialAccess.hlsli` 统一声明材质表。`LoadMaterial(index)` 返回所选记录。按槽提供 `SampleBaseColor(m, uv)` 等五个原始采样函数，直接变体访问固定寄存器，间接变体对纹理和采样器的 `base + slot` 分别用 NonUniformResourceIndex。绑定模式判断只在两个 Access 文件内出现，入口壳文件只负责定义宏。
- `MaterialEvaluation.hlsli` 统一 UV 选择、因子相乘、金属度与粗糙度的 .bg、遮蔽的 .r、发光、切线空间法线解码和缩放。无切线时返回归一化顶点法线。颜色入口只消费求值结果，保留既有 PBR、IBL 和太阳光行为。裁切函数仅比较基础色纹理原始 Alpha 和 flags 高 16 位解码的阈值，低于阈值才丢弃。深度流已由 MeshConvert 选好基础色 UV，不再二次选 UV，也不乘基础色因子。主深度和阴影共用该函数。

#### 7.2 根签名与资源槽位

表中参数按从 0 开始的根槽顺序排列。未注明时寄存器在 space0。两个图形提交器各自在实现文件定义槽位枚举、根签名、字节码表与绑定函数。计算签名也在 GpuDrivenRenderer 内。完整描述仅由 C++ 维护，删除模型、天空盒、Cull、Build 的 HLSL 根签名字符串及属性，保留资源的 register 声明。Core 其他 Shader 不变。

| 签名 | 根参数顺序与寄存器 | 可见性及表绑定 |
|---|---|---|
| CPU 图形 | 0 全局 b1，1 节点 t1 space2，2 材质 t3 space2，3 纹理 t0–4，4 采样器 s0–4，5 公共 t10–17，6 骨骼 t20 | b1 全阶段，节点及骨骼仅 VS，材质和三张表仅 PS。直接表掩码置位 3、4、5 |
| GPU 图形 | 0 visibleBase 一个 DWORD b0，1 全局 b1，2–4 对象、节点、可见编号 t0–2 space2，5 材质 t3 space2，6 纹理 t0 space1，7 采样器 s0 space1，8 公共 t10–17 | 0、2–4 仅 VS，1 全阶段，5–8 仅 PS。6、7 为无界表。直接表掩码置位 6、7、8 |
| 天空盒 | 0 VS b0，1 PS b0，2 公共 t10–17 | 两个 b0 按阶段隔离，表仅 PS，直接表掩码置位 2。由 Renderer 单独持有 |
| Cull | 0 b0，1–3 对象、组、节点 t0–2，4–5 可见编号、组计数 u0–1 | 计算根描述符。常量含对象数、dispatchBase、forceAll、填充、四列视图矩阵、六个平面 |
| Build | 0 b0，1–4 绘制项、批次范围、模板、组计数 t0–3，5–6 命令及批计数 u0–1 | 计算根描述符。常量含模板数、dispatchBase 和两个填充字 |

模型图形签名共用 s10 默认、s11 阴影比较、s12 环境采样器的配置，天空盒保留所需静态采样器。堆表由调用方设置句柄，按根参数号生成 directTableMask，避免交给动态堆复制。遵守 Core 当前 16 项表大小数组限制。CPU 与 GPU 的 b1 都来自同一 RenderView。根槽号变化不影响公共场景数据，若变动 visibleBase 槽必须同步更新命令签名。

### 8. 每帧调用顺序与资源状态

EngineApp 在更新阶段推进 Scene 姿态。`SceneRenderer::Render` 只读取已经更新的场景，取一次开关并确定 FrameOptions。以现有 GraphicsContext 录制，保留性能标记。下表中的双路径绘制按 GPU 在前、CPU 在后执行，只有实际模式为间接时才调用 GPU。每个提交器自行绑定本阶段所需完整根状态，均不得清空目标或修改视口。

| 顺序 | SceneRenderer 的工作 | 提交器使用的数据 |
|---|---|---|
| 1 公共准备 | 更新主视口、裁剪、环境、粒子和阴影相机。上传一次节点表，填充各视图常量，固定本帧主相机抖动 | 两条路径使用同一帧、同一视图的姿态和矩阵 |
| 2 主视图准备 | CPU Prepare(Main)，按模式调用 GPU Prepare(Main) | 主视图可见结果供 Depth 和 Opaque，保留 CPU 透明列表 |
| 3 Depth | 主深度转 DEPTH_WRITE，清一次，绑定仅深度目标及主视口，双路径绘制。无深度项仍执行清空 | 仅使用深度流。之后运行 SSAO |
| 4 Shadow | 仅 needColor 时准备 Shadow。BeginShadow 设置并清空阴影目标，双路径绘制，EndShadow 恢复供读取的状态 | 使用独立相机、可见性和批次，不复用主视图输出 |
| 5 Opaque | 主颜色转 RENDER_TARGET 并清一次。SSAO 转 PS 可读。恢复主视口和裁剪。独立深度开启时绑定 DEPTH_READ 及只读 DSV，关闭时绑定 DEPTH_WRITE 及可写 DSV | 双路径使用主视图准备结果。关闭时只有 CPU，普通项写深度，镂空项仍用 Equal |
| 6 天空盒、Transparent | 将主深度置为只读状态，绑定只读 DSV 和颜色目标。调用 Renderer::DrawSkybox，再调用 CPU Draw(Transparent) | 天空盒使用独立签名，透明重新绑定 CPU 签名和表 |
| 7 后处理与结束 | 保留速度缓冲、时域处理、粒子、景深或运动模糊。按需录制诊断拷贝，所有分支只 Finish 一次 | 核验请求按第 6.2 节处理 |

SSAO 调试显示时 `needColor = false`，只准备主深度，跳过第 4–6 步及其 CPU 收集、排序与命令生成。恢复显示的首帧重置各活动阶段的计数，不能执行旧命令。BeginShadow 和 EndShadow 是公共目标操作，由调度层调用一次。天空盒函数不再隐式改变主视口。CPU 或 GPU 列表为空不影响本表中的清空和转换。

### 9. 后续扩展的修改范围

| 变化 | 必须同步的地方 | 保持稳定的地方 |
|---|---|---|
| Cull 新增一项独有输入 | GPU 资源和生命周期、Cull 私有槽位、绑定和计算 Shader，必要时更新核验参考 | CPU、模型资产、图形管线及 Build 命令格式 |
| 修改法线解码或裁切算法 | 公共材质求值和相应结果验收 | 两套取数函数、场景布局和提交器 |
| 在现有顶点格式内增加颜色变体 | 公共选择规则、有效壳文件和编译项、支持该变体的路径字节码表 | 模型无需存管线编号，组和模板仍按实际 PSO 分批 |
| 增加一个磁盘材质参数 | 资产版本、转换和加载、公共打包记录及 HLSL 布局、求值函数。仅引入新资源时才改相应绑定 | 既有两个提交器均读共享表，无需另建一份直接常量 |
| 新增 Pass | 显式增加参与条件、状态、调度与视图归属，按需增加 CPU 列表或 GPU 阶段资源和核验 | 不要求每个 Pass 支持两条路径，现有索引绘制命令可继续使用 |

这次仍有明确的手工维护边界。新增不兼容的间接参数时，需要同时审查签名、打包、Build、诊断和批次兼容条件。若同一阶段需要不同根签名或外部状态，单一管线编号不足以描述整批的执行条件。当前没有第二种格式，因此不建立命令描述语言或通用注册系统。

### 10. 失败、退出和清理

1. 场景所有必需数据、CPU 管线和实际可用的间接资源就绪后，SceneRenderer 才返回成功。不可用原因沿第 5.1 节回退。初始化失败时，先清理已创建部分，再由 EngineApp::FailStartup 停止后续启动。Shutdown 可在部分初始化或已清理后调用。
2. 保留 EngineApp::Cleanup 中 GM、性能面板和控制器的结束顺序。沿用应用退出时的 GPU 空闲保证。任何提前释放在途资源的路径都须先等相关命令结束。GpuDrivenRenderer 和 CpuRenderer 的 Shutdown 释放场景级资源及列表，之后清 directOnly、RenderScene、环境引用，最后 Scene::Clear 释放 ModelInstance、Model 和 TextureRef。
3. 在设备关闭阶段，由 SceneRenderer 的静态 `ShutdownDeviceResources()` 依次调用两条路径同名静态函数，释放私有设备对象。EngineApp 随后调用 Renderer::Shutdown 释放天空盒、公共堆和缓存，再交还 Core。设备清理函数不读取已经释放的 Scene。资源未创建时直接跳过。

## Risks / Trade-offs

- **缓存和峰值内存** → v14 需要源资产。延后上传会同时保留多模型临时缓冲，逐模型复制结束即释放。当前 2 MiB 上传页在 128 B 步长下可容纳 16,384 个节点，超过时沿用大页，不修改分配器。
- **共享布局同时出错** → 两种模式画面相同仍可能共同偏离旧版。以改造前相同相机、姿态、曝光和时间采样的画面为基准，重点核对矩阵方向、非均匀缩放、UV、裁切边缘、透明和跨模型索引。
- **根槽与 Shader 不一致** → 去掉 Shader 内嵌签名后，由开发者按第 7 节同步两端。通过编译有效变体、实际创建管线和检查调试层验证。只加载 Bistro 无法覆盖所有顶点布局，尤其无法覆盖蒙皮。
- **核验范围** → 参考结果仍会使用已有模板，签名与模板同时出错时可能漏报。另用实际帧检查参数缓冲、命令签名及最终绘制。模板借用固定地址，重新加载资源或改变拓扑需要等旧命令完成并重建场景数据。

## Migration Plan

1. 在更换缓存前记录旧程序的真实场景结果。确认共享 Bistro 源文件、二进制和纹理可读，辨明部署目录联接。按 [任务](tasks.md) 完成工程拆分和资产边界调整。
2. v14 生产端、消费端和交接接口一起切换。共享布局与两个提交器、Shader、诊断一起接通。任务按依赖拆解，涉及同一接口的生产者和消费者在同一轮集成，无需增加中间格式、回调适配器或保留 MeshSorter。
3. 通过正式应用启动、缓存复用、三种模式、回退和单帧核验后再更新运行说明。若需撤回，配套恢复旧程序、转换器与 Shader，由源资产重建旧缓存。不同工作副本共用 Bistro，切换版本可能再次重建。无需双读或迁移脚本。
