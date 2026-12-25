## Context

[提案](proposal.md) 的实现基线为 [inties/MiniEngine master 79a078f1](https://github.com/inties/MiniEngine/commit/79a078f16d1bcff8c380c333fc51a30b798a58de)。以下路径以仓库根为起点，`Shaders/` 指 `MiniEngine/Rendering/Shaders/`。行为契约见 [场景点光源](specs/scene-point-lights/spec.md) 和 [Forward 光照](specs/forward-lighting/spec.md)。

| 已核对的调用关系 | 对本次改造的影响 |
|---|---|
| `EngineApp::Startup` 先初始化 Renderer，再加载 Scene，最后初始化 SceneRenderer | 设备初始化时还没有场景。先分配光源容量，场景加载后再核对数量 |
| `SceneLoader::Load` 经解析进入 `BuildScene`，以拓扑序建立运行时节点。`ReadDescription` 和 `WriteDescription` 也调用描述校验 | 解析、写回、校验和构建均需接通。只修改读取入口会在保存时丢灯 |
| `EngineApp::Update → Scene::Update → UpdateTransformsAndPose`，随后 `SceneRenderer::Render` 上传模型变换 | 本帧世界变换已有唯一来源。光源与模型在同一帧更新 |
| `Renderer::Initialize` 调用 `Lighting::InitializeResources` 并绑定公共表。`SceneRenderer` 没有调用随机灯生成或光源剔除 | 现有网格未参与正式画面，旧示例的固定分组不能用于 95 盏同类型灯 |
| `CpuRenderer::Draw` 和 `GpuDrivenRenderer::Draw` 均绑定公共表及视图常量。`GpuDefaultPS.hlsl` 定义 `GPU_DRIVEN` 后包含 `DefaultPS.hlsl` | 共享一套像素着色逻辑，保留 [ADR 0002](../../../../docs/adr/0002-gpu-pipeline-batches.md) 的批次及材质表设计 |
| 主视图绘制深度、SSAO、太阳阴影、主颜色、天空盒、透明，再做时域和后处理 | 太阳参数和阴影阶段存在，默认像素着色器的太阳直接光分支被 `#if 0` 禁用。两阶段均保留这一基线 |

## Goals / Non-Goals

**Goals**

1. 第一阶段构建可信的全量 Forward 参照。先证明 JSON、灯位、单位、材质响应正确，独立完成 0、1、95 灯验收。
2. 第二阶段只改变候选灯的取得方式。Forward+ 对可见不透明及镂空表面保守剔除，支持同一进程切换并证明画面一致。按同帧剔除与主颜色着色的合计 GPU 时间选型，整帧成本和波动另行验收。
3. Scene 的灯光定义、世界空间 GPU 记录及单灯计算不依赖几何提交路径或 Tile，可供未来 Deferred 和 Visibility Buffer 复用。

**Non-Goals**

不改模型导入、动画系统、`.mini` 缓存、几何剔除、材质表、间接命令、GM 协议、粒子或后处理。排除动画点光、聚光灯、点光阴影、太阳光恢复、透明专用列表、动态场景增删、Clustered、异步光源剔除及新的渲染框架。无局部阴影意味着半径内隔墙受光仍可能存在，这与两种模式间漏掉光源要分开判断。

## Decisions

### 1. 第一阶段的场景契约

**存储选择**　围绕已有节点增加可选属性。单独在根级保存灯位会重复维护变换，根级列表引用 ID 又需要跨表校验。加载时收集成紧凑列表，避免逐帧扫描所有节点，也无需独立组件框架。

`Assets/Scenes/Bistro.scene.json` 中的真实单灯示例，父节点 2 是 Bistro 模型。

```json
{
  "id": 14,
  "name": "PointLight_011",
  "parent": 2,
  "position": [-24.3688, 3.9981, 13.2709],
  "pointLight": {
    "color": [1.0, 1.0, 1.0],
    "intensity": 300.0,
    "range": 7.75
  }
}
```

在 `MiniEngine/Scene/SceneLoader.h` 沿用 `SceneAnimationDesc` 的可选值风格。在 `Scene.h` 采用和模型实例类似的节点索引关联。以下为新增声明约定。

```cpp
struct ScenePointLightDesc
{
    bool specified = false;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float intensity = 1.0f;
    float range = 0.0f;
};
// SceneNodeDesc 的字段
ScenePointLightDesc pointLight;

struct ScenePointLight
{
    uint32_t nodeIndex;
    Math::Vector3 color;
    float intensity;
    float range;
};
// Scene 的只读访问接口与私有存储
const std::vector<ScenePointLight>& GetPointLights() const;
std::vector<ScenePointLight> m_PointLights;
```

- `SceneLoader.cpp / ParseNodeJson` 允许模型和点光共存，也允许无模型节点。仅字段缺失表示没有灯。显式 null、非对象、非数值、错误长度都拒绝。沿用 `ReadFloatArray` 和有限浮点检查。`specified=true` 时必须给出 `range`。
- `ValidateDescription` 统一检查 RGB 各分量、强度有限且非负，半径有限且大于零，`range²` 在 float 中有限且非零，`color × intensity` 有限。错误包含路径、节点 ID 与字段。写文件前校验，`WriteDescription` 只对已声明灯写出三个属性。只保存描述和局部变换，不从运行时反推文件。
- `BuildScene` 在 `src = desc.nodes[order[runtimeIdx]]` 的同一循环内追加一条记录，保存 `runtimeIdx`。该顺序也是稳定的 GPU 光源编号。不得使用 JSON 下标、节点 ID 或模型内部索引代替。只有带模型的节点计入实例及几何包围范围。`Scene::Clear` 一并清空灯表。
- 灯位等于 `scene.GetNode(light.nodeIndex).worldTransform.GetTranslation()`。父缩放参与位置变换，半径、强度不缩放。构建时已有初始姿态更新，后续沿用 `SetNodeLocalTransform` 和每帧层级更新，不缓存第二份可变世界位置。

**Bistro 数据来源**　按 [源资产说明](../../../../Assets/Bistro/README.md) 固定的 [glTF 版本](https://github.com/zeux/niagara_bistro/blob/2bdb6a410f8ebd475d3737e7c8e038ed2b00b02e/bistro.gltf) 一次性提取。`prepare.py` 已删除扩展，所以只读 `source/bistro.gltf`，不能从 `prepared` 反推。按活动场景遍历节点，以节点 `extensions.KHR_lights_punctual.light` 索引根扩展的定义，按实例计数。排除方向光及自身或祖先受动画驱动的灯，核对 97 个引用中 95 静态点光、1 个动画点光 `Bike_MenuStand_Funk_Light`、1 个 Sun。

95 个静态灯均为带平移的根节点。当前模型变换为单位变换，模型转换直接使用原平移，故按源光源索引 1…95 升序，使用节点 ID 3…97、父 ID 2，保留名称和原平移，无轴翻转或单位缩放。保留模型、初始相机、太阳和环境。强度范围 30…300 cd、半径 2.45…7.75 m 仅作核对，不作为引擎取值限制。只交付场景节点与说明，不把提取脚本、源资产或缓存写入变更。

### 2. LightManager 的复用边界和阶段顺序

保留 `MiniEngine/Rendering/LightManager.h/.cpp` 的 `Lighting` 命名空间、设备级生命周期、`m_LightBuffer` 和 `m_LightGrid` 资源角色。Scene 只依赖场景数据，Rendering 从 Scene 读取，不增加管理器。原 `LightData` 的世界位置、半径平方、RGB 语义继续使用，精简为点光专用记录。

| 原有部分 | 第一阶段 | 第二阶段 |
|---|---|---|
| `InitializeResources / Shutdown`、公共描述符 | 创建并释放 128 条点光记录的缓冲。取消旧局部阴影数组、临时深度和矩阵分配。保留太阳阴影 | 增加实际尺寸的网格和剔除计算管线，随设备销毁 |
| `CreateRandomLights`、固定 CPU 灯数组、`m_FirstCone*` | 删除生成器、灯型边界及相关声明和引用。由 Scene 按实际数量上传 | 沿用同一缓冲和计数 |
| `FillLightGrid`、`LightGrid.hlsli`、计算入口 | 不创建旧网格或剔除 PSO，移除依赖已删资源的旧 C++ 调度体和声明。保留现有 CS 入口及其编译所需的旧结构，禁止将旧步长绑定到新缓冲 | 在原函数和文件中接通 16×16 与 32×32 对照入口，替换旧数据定义，保留分块、线程组归约、球体测试及列表寻址 |
| `Lighting.hlsli`、旧分组与位掩码 | 保留文件与工程项，用以下内容替换原示例实现，承载共享的点光数据与计算。旧 `b0` 材质接口不接入正式 PS | 移除 CS 的锥灯数组、位掩码原子写入、第二 UAV 与旧 GPU 掩码资源，移除依赖固定灯型分组的旧 Wave 着色路径。新 CS 的 Wave 对照共用标准列表 |
| 工程配置 | 保证本阶段单独构建成功，不让未调度的旧 CS 引用已删除的字段 | `Rendering.vcxproj` 与 `.filters` 同步清理 8/24 入口及对应文件、PSO 和旧维度菜单。保留 16/32 入口做第 8 节对照，实测后收敛 |

第一阶段将新 `GpuPointLight` 放在可被 PS 与 CS 包含的 `LightGrid.hlsli` 中，与临时保留的旧 `LightData` 分名。第二阶段移除旧定义。该头仅含数据与寻址，图形资源声明及依赖材质的函数放在 `Lighting.hlsli`，在 `DefaultPS.hlsl` 的表面类型和 BRDF 函数之后包含，避免 CS 引入材质或图形寄存器。其余未参与此路径的历史示例不改动。

### 3. 第一阶段的 GPU 接口和上传

`Lighting::MaxLights = 128` 是当前渲染器的场景级点光容量，独立于文件语法和太阳。`SceneRenderer::Initialize` 在创建场景绘制资源前检查 `scene.GetPointLights().size()`，超限用 `errorOut` 返回实际值和上限，并使初始化失败。不可截断，也不可回退到同样受此上限约束的 Forward。零强度仍占一条。

```cpp
struct GpuPointLight
{
    float positionWS[3];
    float rangeSq;
    float intensityRGB[3];
    float padding;
};

uint32_t Lighting::UploadPointLights(GraphicsContext& context, const Scene& scene);
```

HLSL 结构对应 `float3, float, float3, float`，偏移 0、12、16、28，步长 32 字节。C++ 用 `sizeof/offsetof` 断言，禁止把对齐到 16 字节的数学向量直接当成压紧的 float3。写入世界位置、半径平方、线性颜色乘强度、零填充。95 条为 3,040 字节，128 条为 4,096 字节。

- `SceneRenderer::Render` 在 `m_Data.UploadTransforms` 后、主视图颜色使用前，若 `options.needColor` 则在当前 GraphicsContext 打包一次，返回值只赋给 `mainView.globals.PointLightCount`。阴影视图保持零。无灯返回 0，不分配、不拷贝、不读取旧尾部。
- 仿照 `RenderScene::UploadTransforms` 由 `ReserveUploadMemory` 取一段，`CopyBufferRegion` 复制有效前缀并将目标从 COPY_DEST 转到 GENERIC_READ，供 CS 与 PS 读取。队列内顺序保证下一帧写入晚于前一帧消费。不在帧内用 `InitializeBuffer` 的 `Finish(true)`，不为每盏灯分配或单独提交。增加 `Upload Point Lights` 计时区间。
- `Renderer.cpp` 公共 SRV 表保持 8 项。`t10/t11` 为 IBL，`t12` 为 SSAO，`t13` 为太阳阴影，`t14` 为点光 StructuredBuffer，`t16` 为第二阶段的 ByteAddressBuffer。`t15/t17` 和第一阶段空闲的 `t16` 填入已有有效占位描述符，Shader 不访问。图形根签名、材质纹理起始偏移和两种绘制路径的绑定不改。
- `RenderTypes.h` 的 `alignas(256) GlobalConstants` 和 `ModelShaderInterface.hlsli` 的 `b1` 同步追加以下字段。保留 `SunIntensity` 后的 HLSL `_pad`，既有 `IBLRange/IBLBias` 偏移为 176/180。新字段使用 `uint32_t/uint`，以静态断言及编译反射核对偏移和 C++ 总大小 256。

| 字段 | 字节偏移 | 填充值 |
|---|---:|---|
| PointLightCount | 184 | 第一阶段开始使用，0…128 |
| UseLightGrid | 188 | 第二阶段仅已生成本帧网格的主不透明颜色 Pass 为 1 |
| TileCountX | 192 | 渲染宽度向上除以当前 TileDim |
| TileDim | 196 | 当前计算入口的 Tile 像素边长，16 或 32 |

### 4. 第一阶段的着色规则

`DefaultPS.hlsl` 和全部 CPU、GPU、缺少切线或第二套 UV 的变体走同一个材质入口。`EvaluateMaterial` 只调用一次。保留原自发光、现有 IBL 及其材质遮蔽和 SSAO 计算，单独用未乘遮蔽的表面计算点光。零灯时保持原运算顺序和结果，禁止直接打开太阳的 `#if 0` 分支。

**共享单灯函数**　`float3 EvaluatePointLight(SurfaceProperties surface, float3 worldPos, GpuPointLight light)` 仅消费参数，返回线性 HDR 直接光。`surface` 使用现有世界法线、视线及金属度和粗糙度约定，漫反射色为 `baseColor.rgb × (1 − 0.04) × (1 − metallic)`，镜面 F0 为 `lerp(0.04, baseColor.rgb, metallic)`。环境遮蔽仅作用于原有环境光部分。

1. 按 [KHR_lights_punctual](https://github.com/KhronosGroup/glTF/blob/main/extensions/2.0/Khronos/KHR_lights_punctual/README.md) 使用线性 RGB、坎德拉和米。`D = positionWS − worldPos`，`d² = dot(D,D)`。`d² ≥ rangeSq` 返回零，`d² = 0` 时方向未定义也返回零。正常方向用真实距离归一化，`N·L ≤ 0` 提前返回。
2. `A = saturate(1 − (d²/rangeSq)²) / max(d², 1e−6)`，分母下限单位为平方米。禁止沿用旧示例的额外半径平方增益、随机强度、逐模式曝光或额外 4π 换算。
3. 复用现有 Burley、GGX 分布、Schlick 菲涅耳和 Hable 可见性近似。点光漫反射用 `Diffuse_Burley / π`。现有 `Specular_BRDF` 采用 Hable 形式，点光镜面使用 `D_GGX × F × 0.25 / max(lerp((L·H)², 1, roughness⁴ × 0.25), 1e−6)`，只对点光应用该归一化。`L+V` 长度平方小于 1e−12 时镜面置零，漫反射用 `L·H=0`，避免对零向量归一化。视线退化时点光分量置零。保留原环境光和太阳函数的既有行为。
4. 贡献为 `intensityRGB × A × saturate(N·L) × (漫反射 + 镜面)`。在 FP32 中累加，最终与原颜色相加。透明混合材质依据已有 `kMaterialAlphaBlend` 对应位，仅将新增贡献乘一次 `surfaceSample.baseColor.a` 以匹配 `BlendPreMultiplied`。原有 RGB、输出 Alpha、镂空测试和排序不调整。检查写入 HDR 目标的结果可表示，不能以逐灯截色或降低灯强掩盖溢出。

Forward 依次访问 `[0, PointLightCount)`，即使场景几何走 GPU Cull 也不裁掉关联模型不可见的灯。第二阶段共用单灯函数和累加流程，仅将全局序号改为从候选列表解引用。优先使用按 Pass 一致的分支，避免增加 PSO 组合。

### 5. 第二阶段的帧顺序及模式选择

`SceneRenderer.cpp` 沿用 `EnumVar`，在 Backspace 菜单增加 `Renderer/Lighting Mode = Forward | Forward+`，默认 Forward。`Renderer/Drawing Mode` 仍独立控制 CPU、Indirect All、GPU Cull，保留其原有回退。每帧开头读取请求，只有光照请求、生效状态或回退原因变化时记录日志。零灯及无颜色阶段记为跳过，不计作已执行 Forward+。

```text
世界变换与点光上传 → CPU/GPU 几何准备 → 主深度预绘制
    → [仅有效 Forward+ 执行 FillLightGrid]
    → SSAO → 太阳阴影 → 主颜色（Opaque、Mask）
    → 天空盒 → 透明（全量 Forward）→ 既有后处理
```

- 默认清零 `UseLightGrid`。仅当请求 Forward+、需要颜色、有点光、`separateZ` 开启且网格覆盖主深度和颜色目标时，在 `draw(mainView, RenderPass::Depth)` 后、`SSAO::Render` 前调用一次 `Lighting::FillLightGrid`。成功录制后才允许主颜色读取。没有灯、Forward、阴影和 SSAO Debug Draw 均不调度。
- `MeshPipeline.cpp` 在关闭独立深度时仅保留必要的镂空预绘制，无法代表全部不透明像素。深度不完整或网格容量不足时使用全量 Forward 并说明原因，不擅自打开深度预绘制。保持请求值，条件恢复即重新计算。
- 两种几何提交共享同一主视图常量。`RenderPass::Transparent` 前将 `mainView.globals.UseLightGrid` 置 0，利用 `CpuRenderer::Draw` 每次重新绑定的常量。透明物体没有写入不透明深度，玻璃附近的灯可能不影响后方墙面，所以始终全量。保留 CPU 排序、只读深度和既有混合。只对材质区分预乘，不用两套透明光照模型。
- 使用 `gfxContext.GetComputeContext()`，与主绘制共用图形队列。主深度从 DEPTH_WRITE 转 NON_PIXEL_SHADER_RESOURCE，以 `GetDepthSRV()` 读取。网格转 UAV，Dispatch 完成后转 PIXEL_SHADER_RESOURCE，并在使用前提交屏障。保留随后 SSAO 与颜色 Pass 的深度状态管理，直接绘制前沿用原有堆和根表重绑。无新增异步队列和 CPU 等待。

### 6. 第二阶段的剔除和列表协议

**布局与生命周期**　保留 `m_LightGrid` 的原始字节缓冲和 `GetTilePos / GetTileIndex / GetTileOffset`。`T = TileDim`，`TileCountX = (W+T−1)/T`、`TileCountY = (H+T−1)/T` 为整数除法，W/H 使用主渲染尺寸。按 `TileCountX × TileCountY × 516` 字节分配，先用 64 位检查乘积与 GPU 缓冲限制。T=16 时，1080p 共 8,160 块，约 4.02 MiB，4K 共 32,400 块，约 15.94 MiB。以 4 字节为单位创建 ByteAddressBuffer，元素数为字节数除以 4。按当前分辨率预建，避免原先按 4K、8 像素最小块分配，也避免每帧动态分配和全局原子分配器。

`Lighting::InitializeResources` 初始化网格及计算 PSO，`Renderer::UpdateGlobalDescriptors` 在已有分辨率变更处理点检查网格尺寸。`Display::SetNativeResolution` 已在重建主缓冲前等待 GPU 空闲，复用该安全时机，在新一帧首次使用前按需重建并刷新 `t16`，避免被原来只检查 SSAO 和太阳阴影版本的提前返回跳过。禁止在仍被在途帧引用时改写描述符。切换光照模式不创建资源。`Shutdown` 对称释放。

**计算接口**　保留 `Lighting::FillLightGrid`，签名调整为 `bool FillLightGrid(GraphicsContext&, const Math::Camera&, const D3D12_VIEWPORT&, uint32_t pointLightCount)`。视口取本帧 `m_MainViewport`，不重新求抖动。返回值表示当前帧是否已为该视口录制有效网格生成命令。调用前检查尺寸、非零灯数和容量，失败不读取旧网格。由 `LightManager` 在设备初始化时选定可用计算 PSO 和它的 Tile 边长。通过 `Lighting::GetTileDim()` 及 `Lighting::TileCountX(width)` 提供该值和列数，分配、调度和主视图常量统一取值。线程组大小不进入 PS 接口。

| 计算根参数 | 内容 |
|---|---|
| `b0` 第 0 行 | `uint Width, Height, TileCountX, PointLightCount` |
| `b0` 第 1 行 | `float2 ViewportOrigin`、`float2 ProjectionScale`，后者取投影矩阵 X、Y 对角元 |
| `b0` 第 2 行 | `float Q1, Q2` 和两个零填充，取当前投影的深度系数 |
| `b0` 偏移 48 | `float4x4 View`，沿用现有世界到视图矩阵约定，常量有效大小 112 字节 |
| `t0, t1` | 同一份点光缓冲、主视图 D32_FLOAT 深度 SRV |
| `u0` | 唯一的原始字节网格 UAV。C++ 根签名和 HLSL 内嵌根签名都从两个 UAV 改为一个 |

#### 6.1 每块一次视锥构造与组内协作

原 `FillLightGridCS_16.hlsl` 和 `_32.hlsl` 的 `WORK_GROUP_SIZE_X/Y` 定义像素覆盖范围，实际 `numthreads(8,8,1)` 在 `FillLightGridCS.hlsli` 内。拆开两种含义，两个入口仅给出 `TILE_DIM`，公共实现用编译常量 `GROUP_X/GROUP_Y` 声明 `numthreads`。记 `T = TILE_DIM`，`N = GROUP_X × GROUP_Y`，`i = SV_GroupIndex`。Dispatch 为 `(TileCountX, TileCountY, 1)`，一个线程组只负责一个 Tile。先落地 `T=16、8×8 线程、无 Wave` 的参照实现，最终选择见第 8 节。

每组共享四个单位侧平面法线 `side[4]`、设备深度极值 `zMinBits/zMaxBits`、正向距离 `nearD/farD`、`uint count` 和 `uint indices[128]`。每个灯只在一个线程上做球体测试。共享数据只在本组生效，各组写互不重叠的网格地址。

| 顺序 | 线程分工 | 组同步后的保证 |
|---|---|---|
| A | 线程 0 写 `count=0, zMinBits=0xffffffff, zMaxBits=0`。线程 0…3 分别构造左、右、下、上侧面。所有线程各自采深度、求局部极值 | 初值和四个法线可见，尚无线程向共享极值提交结果 |
| B | 非空线程用局部极值更新共享 min/max。Wave 归约变体改为由每个非空 Wave 提交一次 | 本块深度极值完整。若 `zMaxBits==0`，仅线程 0 向块首写 0，整组一致退出 |
| C | 非空块由线程 0 从极值还原 `nearD/farD`，其他线程不重复还原 | 全组读取同一深度区间与侧平面 |
| D | 各线程并行求交，为命中灯领取组内槽位并写 `indices` | 全部有效索引和最终计数可见，随后按第 6.3 节并行写出 |

表中每行末尾为一次 `GroupMemoryBarrierWithGroupSync()`。B 的空块判断在屏障之后。所有线程都到达所在阶段的屏障，禁止按像素越界、灯数不足或单个线程无命中提前退出。原子操作只保证单个地址更新，不替代组同步。不得把屏障放在部分线程执行的分支内。

**侧平面**　有效像素矩形为 `[lo,hi)`，`lo = groupID.xy × T`，`hi = min(lo + T, (W,H))`。取矩形边界向外各扩一像素，仅用于保守求交。先减本帧 `ViewportOrigin`，再以 `xNdc=2x/W−1`、`yNdc=1−2y/H` 映射，除以投影 X、Y 缩放并按大小得到左右、下上斜率 `l,r,b,t`。每个负责侧面的线程只求自己的边界。对坐标 `(viewX,viewY,−viewZ)`，四个向内法线为下列向量各自归一化的结果。

```text
0 左 ( 1, 0, −l)      1 右 (−1, 0,  r)
2 下 ( 0, 1, −b)      3 上 ( 0,−1,  t)
```

各线程按编号写入 `groupshared`，求交循环只读单位法线，不再逐灯或逐线程构造矩阵、提取和归一化平面。近远边界直接用两个标量表示。TAA 抖动只在边界反投影处理，采样和 PS 查表均按实际像素地址。

#### 6.2 深度归约与相交测试

1. 线程 `i` 遍历 `p = i, i+N, … < T×T`，像素位置为 `lo + (p % T, p / T)`。仅采样坐标小于 `hi` 的本帧 D32_FLOAT 主深度。完整块每线程采样数依次为 16²/64 = 4、16²/128 = 2、32²/64 = 16、32²/128 = 8。不按裁剪后的宽度改变索引步长。
2. 忽略 Reverse-Z 清屏值 0。每个线程在寄存器中以 `(0xffffffff,0)` 为初值，对正深度 `asuint(z)` 做 min/max。A 后仅局部最大值非零的线程各做一次组共享 `InterlockedMin` 和 `InterlockedMax`。每块最多 2N 次共享原子更新，替代原先每个有效像素两次。无有效像素的线程仍保留中性值参与 Wave 和组同步。
3. B 后由线程 0 按 [Camera.cpp](../../../../MiniEngine/Core/Camera.cpp) 当帧有限远平面投影还原 `nearD = Q2 / (asfloat(zMaxBits) + Q1)`，`farD = Q2 / (asfloat(zMinBits) + Q1)`。单一深度允许两者相等，不除以区间长度。取消旧 `RcpZMagic` 和对 SSAO 生成的 R16_UNORM 线性深度的依赖。
4. C 后按全组一致的轮次 `first = 0, N, 2N, … < PointLightCount` 处理 `j = first + i`。若 `j` 越界，该线程令 `hit=false` 且不访问灯缓冲。95 灯时，64 线程的第二轮仅线程 0…30 读取编号 64…94，128 线程一轮完成。尾部线程仍参加本轮 Wave 操作。
5. 将灯心变换为 `P = (viewX, viewY, d=−viewZ)`，`R = sqrt(rangeSq)`，保守余量 `ε = 1e−5 × max(1 m, abs(d), R)`。若 `d+R < nearD−ε`、`d−R > farD+ε` 或任一 `dot(side[k],P) < −R−ε`，则排除。其余视为命中。不能只依据灯心在屏外、相机后方或关联模型不可见排除整颗球。

#### 6.3 索引分配、并行写回和着色

- **组内收集**　无 Wave 时每个命中者执行 `InterlockedAdd(count,1,slot)`，用返回的旧值作为唯一槽位，写 `indices[slot]=j`。每盏灯只处理一次，因此 `count ≤ PointLightCount ≤ 128`。不为每轮重置计数，不进行全局原子分配，不依赖命中顺序。
- **并行写出**　每块固定 `4 + 128 × 4 = 516` 字节。`base = (tileY × TileCountX + tileX) × 516`。D 后仅线程 0 将完整 uint 数量写到 `base`。包括线程 0 在内的各线程执行 `k=i, i+N, … < count`，将 `indices[k]` 写到 `base+4+4k`。每个地址只有一个写入者，无需组内串行复制。即使有深度但没有灯命中也写 0，尾部不清空、不读取。所有块写完后按第 5 节做 UAV 到 PS 可读状态转换。
- **像素访问**　仅 `UseLightGrid != 0` 时取 `uint2(SV_Position.xy) / TileDim`，从 `t16` 读取块首数量，再循环读取有效前缀的全局索引，查 `t14` 并调用同一个单灯函数。保守多选由距离测试消除。透明 Pass 仍全量遍历。

#### 6.4 Wave 对照方案

Wave 是 GPU 一起执行指令的一组线程。只在计算着色器中做以下两项独立实验，保留无 Wave 对照。旧 `Lighting.hlsli` 的固定灯型分组、PS 位掩码和 `t17` 不恢复。

- **深度归约 Wd**　在 A 与 B 的屏障之间，全 Wave 对每个线程的局部极值分别做 `WaveActiveMin` 和 `WaveActiveMax`。无样本线程贡献中性值。仅当 Wave 最大值非零时由 `WaveIsFirstLane()` 对组共享极值各执行一次原子更新。B 之后的空块判断与区间还原不变。
- **分配槽位 Wi**　每轮全部活动线程以 `hit` 调用 `n=WaveActiveCountBits(hit)` 和 `rank=WavePrefixCountBits(hit)`。所有线程先置 `start=0`。若 `n>0`，首个活动线程无论自身是否命中均执行一次 `InterlockedAdd(count,n,start)`，随后全 Wave 在一致控制流中执行 `start=WaveReadLaneFirst(start)`。仅命中线程写 `indices[start+rank]=j`。不同 Wave 和不同轮取得互不重叠的区间。沿用 [GpuScene.hlsli](../../../../MiniEngine/Rendering/Shaders/GpuScene.hlsli) 的批量预留思路，此处只有一个组共享计数器，不引入它的多键循环或全局计数缓冲。D 后写出协议不变。
- **可用性**　不假设 Wave 宽度或线程组内 Wave 数量，不按线程编号推断首个活动线程。仅在设备支持 `D3D12_OPTIONS1.WaveOps` 和对应构建着色器模型时加载 Wave PSO。参考 `GpuDrivenRenderer::QuerySupport` 对 Wave 和着色器模型的检测，不附加几何间接绘制的绑定层级限制。在不支持 Wave 的设备上使用无 Wave 方案并记录，禁止混入 Wave 结果。

128 是全场景点光上限，同时也是单块最坏容量。未来提高上限须同时检查 CPU 容量、CS 共享数组、HLSL 步长、缓冲预算及两端寻址，不能只改 `MaxLights`。首版不引入压缩列表或溢出截断。

### 7. 验收方法与判定

以下均为实施时的验收计划。先用 `MiniEngine/Application/Build.ps1` 构建 Debug 和 Profile，通过 `LaunchBistro.ps1` 和 Backspace 菜单覆盖实际操作。用正式可执行文件的 `-scene` 参数加载测试副本。临时场景、读写驱动和诊断只放在 `tmp/add-bistro-forward-plus/`，模型路径解析到同一份真实 Bistro。不得覆盖交付场景或共用模型缓存。Debug 检查资源状态与越界，Profile 验证优化后的实际表现。

**第一阶段退出条件**

| 用例 | 输入和证据 | 通过条件 |
|---|---|---|
| 场景文件 | `ReadDescription → WriteDescription → ReadDescription → BuildScene`，子灯在父节点前，覆盖省略默认值、灯和模型同节点、无模型灯、零强度和非法值 | 对比语义和父链，95 条逐项匹配源资产。非法值定位到节点字段，保存失败不破坏旧文件。清空重载无残留 |
| 世界位置 | 使用真实父节点施加已知平移、旋转与缩放，在更新后核对世界原点和 `t14` | 同帧位置与独立矩阵计算一致，强度、半径不变，实例总数和几何范围不因增加灯节点而增大 |
| 0 灯 | 与基线 SHA 的相同原始场景对照 | 没有局部光源上传拷贝和光源剔除 Dispatch，原有画面无新增差异 |
| 1 灯 | 只保留 `PointLight_011`，调整固定机位观察真实受光面，记录像素位置、法线、材质和视线 | 用独立计算核对距离衰减、漫反射和镜面。300 cd 白灯在 1 m 时衰减后的强度约 299.92，在 7.75 m 处为零。背面零贡献，近灯无亮点溢出，玻璃仅新增一次预乘贡献 |
| 95 灯 | 默认场景，核对 `t14` 首、中、末数据和 `b1`，查看室内、室外、门窗交界 | 计数 95，无随机灯和额外太阳，三种绘制模式均走共享着色，检查编号跨越 31/32、63/64 的真实受光区域 |
| 128 / 129 灯 | 在真实场景复制一盏可见灯到同一位置并分摊总强度，给每个节点唯一 ID | 128 灯全部计入，合计贡献与单灯参照相符。129 灯可读写描述，渲染初始化明确失败 |

**第二阶段正确性**

- 同一个构建中分别固定 CPU、Indirect All、GPU Cull，实际确认三种提交均生效后比较 Forward 和 Forward+。覆盖上述灯数、完整和关闭的预绘制、SSAO 开关及仅调试输出、TAA 开关、1080p 的末行半块、改变分辨率、平面、天空、镂空、透明、灯内机位和大深度跨度。每次切回 Forward 后确认不再 Dispatch 或读取网格。
- 用同一帧输入比较。验收时可在临时诊断构建冻结动画步进与相机并锁定曝光、抖动，分别抓取主颜色结束和透明结束、时域处理前的 `g_SceneColorBuffer`。保持分辨率、材质和几何提交相同。先做同模式重复抓取，无法重现相同输入则该组无效。随后在正常动画、自动曝光和 TAA 下移动镜头并连续切换，检查黑帧、闪烁、跳光和明显块边界。
- 以实际 HDR 格式为准，当前为 R11G11B10_FLOAT。出现 NaN 或 Inf 直接失败。逐通道比较有限值，记录最大差异、非零像素数和差异图。相同输入的同构建两种模式的零灯结果须逐位一致。与旧版比较时，仅允许已核实的舍入差异，每通道最多一个相邻可表示值间距。有灯时以一个相邻可表示值间距作为舍入筛查线。任何差异都要排除候选遗漏，超过筛查线须在相同像素按相同顺序离线复算证明仅为累加顺序及量化，否则失败。禁止用平均误差掩盖局部错误。
- 通过单帧抓取或临时回读检查 `t16` 计数、有效前缀、索引唯一性及范围。独立用主深度和抖动反投影重建可见表面，逐像素检查全部灯，所有距离小于半径的灯必须在该块列表内，允许多选。空块计数 0，重叠 128 灯的目标块计数 128。按集合比较，不要求原子写入顺序固定。透明用例另查玻璃前方局部灯与全量参照。诊断不得进入性能采样。


**性能与稳定性**　以下规则用于整帧验收，Forward+ 的配置选择另按第 8 节执行。

1. 遵循 [GPU 频率规则](../../../../memory/gpu-clock-comparison.md) 和仓库归档规范。测试前记录提交、构建命令、GPU、驱动、功耗策略、场景、相机眼点与目标点、渲染及显示尺寸、VSync、动画与画质。以 Profile、默认相机、1920×1080、VSync 关闭、完整预绘制、默认 CPU 绘制为主对照。保持同一套太阳、环境、材质、灯强和半径。额外固定室内及门窗视角，在另两种几何模式下复核 95 灯，分组报告，不把实际回退当作成功切换。
2. 原 master 的 0 灯仅衡量新增成本。最终同一程序同灯数比较 Forward 与 Forward+，分别测 0、1、95 灯。0 灯确认跳过，1 灯报告固定开销，95 灯判断收益。在同一设备先预热 300 帧，切换稳定后每组至少取 3 轮、每轮 600 个连续有效帧，交替两模式先后顺序。有效样本不足时延长采集并记录丢样比例，不把不同时间段拼成连续窗口。首切另测，不能用预热遮掩首次 PSO 创建、资源分配或同步停顿。预计达到十几分钟的采集先与用户确认。
3. 无分析器引擎 CSV 用于整帧统计。GPU 时间仅取 `gpu_status=ready`，报告缺样并补足有效窗口。分别采集 VS CPU Usage 和 Nsight GPU Trace，按绘制命令及 `Upload Point Lights / FillLightGrid / Render Color / Render Transparent` 标记核实路径。图形队列中的 CS 计入图形队列成本，不能把独立计算队列时间当成剔除耗时。微观归因按第 8 节报告同帧合计耗时及净节省，以及深度、上传、透明、CPU Render、Present 与显存变化。单帧离线统计每块平均及最大有效灯数。
4. 每轮分别求 GPU 帧时间 P50 和整帧时间 P50/P95/P99，分位数按升序第 `ceil(p×N)` 项。每个指标取各轮中位数 M，以两模式各自轮间极差的较大者为该指标的噪声界 B。主对照 95 灯同频组仅在 `M_GPU50(Forward) − M_GPU50(Forward+) > B_GPU50`，且整帧三个分位各自满足 `M(Forward+) ≤ M(Forward) + B` 时认定稳定提速。所有视角单列，任一组可重复的尾延迟回退必须定位，不得概括为全场景稳定。无显著收益、明确回退、证据不足分开说明。不得靠改变质量、灯数或统计窗口通过。
5. 每组同步记录带时间戳的核心和显存频率、温度及功耗。只有各组采样窗口内两种时钟均稳定且组间一致才做同频归因。默认频率单独报告。结束或异常时恢复测试前策略。依仓库规则将关键原始数据保存到主 worktree 的 `profile-result/YYYY-MM-DD-Bistro-Forward-Plus/`，各级 README 纳入 Git，原始数据仅本地保存，构建产物不归档。当前提案不产生性能记录。

### 8. Forward+ 性能对照与选型

**唯一选型指标**　对每个有效帧 f 先求 `S(f) = GPU_ms(FillLightGrid, f) + GPU_ms(Render Color, f)`。前项计入本次网格调度及必要状态转换，末尾屏障应在该计时区间内提交。后项沿用 `SceneRenderer.cpp` 中完整的不透明与镂空主颜色区间，包含两条几何提交路径在该阶段的全部工作。取两个互不嵌套的 GPU 时间区间，不能加总子事件、取两段之间的墙钟时间或把两个独立中位数相加。Forward 和明确跳过的零灯帧剔除项为零，其他缺项记无效。透明仍全量计算，另报 `Render Transparent`。上传、深度、SSAO、阴影及后处理也单列，不掺入 S。

**实验矩阵**　用 Profile 的 95 灯主对照，先跑 16×16、64 线程、无 Wave 的基准。其余组合都复用第 6 节的共享视锥、线程局部归约、并行写出和完全相同的 PS。每次归因只比较另外三个因素相同的两组。

| 独立变量 | 候选 | 控制条件 |
|---|---|---|
| Tile 覆盖 | 16×16、32×32 像素 | 1080p 分别 Dispatch 120×68、60×34，均裁剪末行，列表步长不变 |
| 线程组 | 8×8 = 64、16×8 = 128 | 组大小只改变采样与灯遍历步长，不改变 Tile 或网格地址 |
| Wd | 关、开 | 只替换线程局部极值提交方式 |
| Wi | 关、开 | 只替换命中灯的槽位分配方式 |

支持 Wave 时共 16 组，包含仅 Wd、仅 Wi、两者同时打开和两者都关。不支持时只跑 4 个非 Wave 组合，注明未测项。采用已有 16/32 入口和公共 include 的编译定义生成对照，预先编译，配置在启动时固定。记录编译定义、实际 Wave 能力、PSO、Tile、线程数、两个开关和实际 Dispatch。每轮切换配置在计时窗口外进行，不增加正式调试菜单或运行时自动调参。选型后正式构建仅保留入选配置和必要的无 Wave 兼容路径，实验配置及复现命令写入性能归档。

**有效性与采样**

1. 每组先验证默认视角 HDR、空块、边缘块及 95/128 灯集合。对同 T 逐块比较排序后的索引集合，跨 T 只比较覆盖条件及最终画面。检查没有线程越界或同步错误，特别是首个活动线程未命中、整 Wave 无命中和不足一轮的尾部。入选方案再完整执行第 7 节测试矩阵。
2. 按第 7 节的同频、预热和重复采样规则对照，轮次交替配置顺序。以图形队列同帧 GPU 时间戳为准。现有 `PerformancePanel` CSV 只有整帧数据，不能从中推导 S。采样时通过临时 Profile 诊断在 `EngineProfiling.cpp` 的 `ReadGpuTimes / GatherTimes` 已有异步回读期间，按 `GetReadBackFrameIndex()` 和计时节点完整路径配对两个区间的原始毫秒值。窗口内只缓存在内存，窗口后导出，不新增每帧读回或栅栏等待，不更改正式 CSV 接口。启动及重新切换后排除旧查询，校验同帧实际命令。若两个区间未能可靠配对，重采，禁止拿菜单滑动平均代替。
3. 对基准和候选用 Nsight GPU Trace 核对事件边界及成本归属。报告 S、两个分项、每块平均与最大灯数、按有效像素加权的候选灯数，以及可取得的原子争用、同步停顿、寄存器、占用率和缓存指标。候选灯少或剔除快只能解释结果，不独立决定配置。

**判定顺序**

1. 排除画面不正确、模式未生效、时钟或配对不合格的样本。首先以无 Wave 基准检查其余组合的整帧稳定性，若整帧 P50/P95/P99 任一项可重复地超过基准相应噪声界，先查明原因，不能直接采用。
2. 按第 7 节的重复轮次计算 `M_S = median(每轮 P50(S))`，越低越好。找出合格组合中最低的 `M_S`。与最低值相差不超过两者 S 的噪声界 `B_S` 时视为无显著差异，依次优先 Wave 开关更少、原始 16×16 Tile、64 线程、仅 Wd 优先于仅 Wi。无 Wave 组也独立按相同规则选出兼容配置。无有效对照则保留初始配置并记录证据不足。
3. 以相同的 S 对照最终配置和全量 Forward，报告净节省 `M_S(Forward) − M_S(Forward+)`。同时按第 7 节单独判断整帧稳定提速。若两项结论不同，同时报告并定位差异，不因剔除单项更快就宣称收益，不把实验结果外推到未测硬件。

## Risks / Trade-offs

- [全量着色成本高] → 先保留可随时切换的正确性参照。稀疏场景可能无法抵消剔除固定成本，不根据灯数自动切换。
- [透明覆盖大] → 全量处理保证玻璃不漏灯，单列透明耗时。现有透明 RGB 或材质模型如有独立问题，保留零灯基线并单列说明。
- [协作开销] → 共享视锥减少重复构造，但也增加共享访问与屏障。更大的 Tile 可能降低剔除成本却增加像素循环次数。以同帧合计耗时复核，不预设更大线程组或 Wave 更快。
- [固定内存随分辨率增长] → 以实际主目标尺寸计算容量，资源不可用时明确回退，禁止写越界。提高灯数或改用压缩索引须另行评审。
- [两条路径共有的错误] → 先核对来源和单灯解析结果，再对比图片和候选集合。共享光照模型的视觉偏差不能由两图一致证明正确。
- [跨工作树的共用资源] → `MiniEngine.vcxproj` 从当前工作树复制场景 JSON，Bistro 资产通过联接指向主仓库。只读共享资产，不运行重导出或强制重建，不改既有工作树里的代码。

## Migration Plan

1. 独立工作树先完成第一阶段，核对旧场景和原缓存兼容，并保存可复现的全量参照。第一阶段退出条件未满足前不接入剔除。
2. 第二阶段保留默认 Forward。出现网格异常时先用菜单切回 Forward，必要时单独回退第二阶段。回退整个功能时同时恢复原 Bistro 描述与对应渲染版本，无缓存迁移。
3. 实施时更新 `Assets/Bistro/README.md`、`MiniEngine/Application/README.md` 的数据来源、限制、切换和回退说明。按 ADR 索引记录 Scene 与 Rendering 分工及两路径共享边界，维持 ADR 0002 的几何提交决策。
