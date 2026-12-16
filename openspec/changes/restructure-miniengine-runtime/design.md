## Context

[提案](proposal.md)确定了四个目标。当前 WinMain 由 SceneViewer.cpp 中的 CREATE_APPLICATION 生成，Core/GameCore.cpp 已通过 RunApplication 和 UpdateApplication 驱动每帧回调。SceneViewer::Startup 直接读取 Bistro，Update 提交图形命令，RenderScene 用同一实例的边界和绘制接口配置两个视图。Model::Render 又从 MeshSorter 读取相机并回填可见网格。增加模型会同时触及这一整条调用链。

## Goals / Non-Goals

**目标**　应用只组织生命周期。场景可以离开图形命令上下文更新。渲染器在固定场景上按视图绘制，多实例共享原有模型资源。验收见[应用](specs/engine-application/spec.md)、[场景](specs/static-scene/spec.md)、[绘制](specs/scene-rendering/spec.md)。

**范围外**　不重写主循环、底层 DX12、着色算法、动画采样或模型格式。运行中不增删、重挂或卸载对象。组件化场景文件、ECS、反射、脚本、物理及 GPU Scene 仅为未来方向，本版不预留对应字段或框架。

## Decisions

### 1. 正式入口与模块边界

保留 GameCore 的窗口、输入采集、计时、回调、通用后处理和 Present。仅改名会保留单模型耦合，另写循环又会重复这些能力。采用以下文件分工，路径相对 MiniEngine。

| 目标位置 | 从现有代码承接的职责 |
| --- | --- |
| MiniEngine.slnx、Application/MiniEngine.vcxproj | 从 SceneViewer 迁移，修正根解决方案到 Core、Model、GM 和应用的引用，输出 MiniEngine.exe |
| Application/Main.cpp、EngineApp.h/.cpp | Main 仅注册 EngineApp。后者实现 IGameApp，选择输入、组织启动、更新、绘制、UI 和释放 |
| Application/GM/、PerformancePanel.*、ImageExport.* | 保留命令、性能面板、CSV 和截图，控制器与 GM 引用 Scene 的同一活动相机 |
| Scene/Scene.h/.cpp、SceneNode.h、SceneLoader.h/.cpp | 场景描述读写、层级、实例、世界范围、相机、方向光与环境配置 |
| Model/Model.*、Animation.*、ModelLoader.* | 模型资产、实例姿态、资源复用和原有转换入口。保留 ModelConvert、MeshConvert、glTF 和 H3D 路径 |
| Rendering/SceneRenderer.* | 从 SceneViewer 接管视口、时间抗锯齿抖动、阴影相机、环境绑定、视图收集及阶段顺序 |
| Rendering/Renderer.*、Shaders/ | 从 Model 迁移共享绘制实现及其专用着色器，保留 MeshSorter、管线状态和描述符管理 |
| ModelViewer/ | 保留独立工程和相机行为，适配模型加载、更新与提交调用。旧 Sponza 专用路径继续可用 |

正式路径的源代码依赖为 Application → Scene、Rendering、Model，Scene → Model，SceneRenderer → Scene 与 Renderer，Renderer → Model，基础类型来自 Core。应用只在启动时把资源初始化函数交给加载器。函数签名由 Model 模块定义，不含 Renderer 类型。Model 和 Scene 均无需包含 MeshSorter。先复用现有工程，应用编译 Scene 与 SceneRenderer，Model.vcxproj 继续编译两个应用共用的模型和 Renderer 源码。同步 include、着色器编译项、生成头、资源复制和工程筛选文件，暂不额外拆库。

上述依赖约束针对正式场景路径。ModelConvert.cpp 仍使用 Renderer 命名空间下的转换函数，ModelH3D.cpp 的旧材质路径还会访问 s_TextureHeap。移动头文件时保证旧路径可编译，不把这些历史实现接入 Scene，也不把复用同一静态库描述为库级完全解耦。保留 ConstantBuffers.h 的共享数据定义，核对转换工具、ModelViewer 和着色器相对引用。

### 2. 启动、每帧与退出

1. Main → GameCore → EngineApp::Startup。初始化 Renderer 公共资源。默认读取 Assets/Scenes/Bistro.scene.json；显式 -scene 选择其他文件。兼容 -model 时构造单节点描述，共用后续流程，两种参数同时出现则报错。保留 -rebuild、-eye、-target、-speed 和性能记录参数的原有语义，显式视角优先。
2. EngineApp 创建本次加载使用的 ModelLoader，将 Renderer 的模型资源初始化函数传入一次，再调用 SceneLoader 加载完整场景。SceneLoader 校验层级、按节点请求共享模型并创建实例。Scene 求出初始姿态和范围后，EngineApp 初始化 SceneRenderer、控制器、面板和 GM。应用不遍历模型，不接触临时材质数据，也不判断单个模型是否已初始化。任何必需资源失败均报告路径并停止，不发布就绪。
3. EngineApp::Update 保持 GM 处理、控制器输入的先后关系。Scene 推进动画，按父子顺序计算世界变换，更新模型姿态和范围。确定远裁剪面后再完成本帧相机矩阵更新，避免使用上一帧的投影。EngineApp::RenderScene 调用 SceneRenderer。GameCore 保留后处理、UI、最终后台缓冲截图时机和呈现。
4. 正常退出沿用 GameCore 在 Cleanup 前的 IdleGPU。停止 GM 和面板，释放控制器、场景绘制引用，随后释放实例和共享模型，最后关闭 Renderer 和 Core。启动中途失败只清理已创建部分，有未完成上传时先等 GPU。

### 3. 场景文件与运行时数据

采用简单的节点数组。单个 glTF 仍是模型资产，场景文件负责组合外部资产。以下为格式示例，灯光数值用于说明字段，Bistro 文件按原程序基线配置。

```json
{
  "nodes": [
    { "id": 1, "name": "Environment" },
    { "id": 2, "name": "Bistro", "parent": 1,
      "model": "../Bistro/prepared/bistro.gltf",
      "position": [0, 0, 0], "rotation": [0, 0, 0, 1], "scale": 1 }
  ],
  "camera": { "eye": [-26.43, 3.16, 11.17], "target": [-25.47, 3.12, 11.46] },
  "sun": { "direction": [0, 1, 0], "color": [1, 1, 1], "intensity": 4 },
  "environment": { "bias": 2 }
}
```

| 文件内容 | 读取和写回约定 |
| --- | --- |
| nodes | 节点具有唯一整数 id，可选 name、parent。省略 parent 为根，省略 model 为分组。先建立 ID 表再解析父引用，允许子节点在前，拒绝重号、缺父和环 |
| 局部变换 | position 沿用模型源单位和引擎坐标，rotation 用 xyzw 单位四元数，scale 为正的统一缩放。缺省为恒等变换，与现有 UniformTransform 一致 |
| model、animation | 模型路径相对 JSON 目录。可选 animation 指定从零开始的 clip 索引与 loop，校验索引。缺省沿用原查看器的播放行为，不改变采样算法 |
| camera、sun | 一个活动相机的 eye、target 和一个方向光。direction 沿用着色器 SunDirection 约定，颜色乘以强度。Bistro 使用旧方位角与高度角换算的方向，保留现有调节能力 |
| environment | 可指定成对的 diffuse、specular 环境贴图路径及 bias。未指定贴图沿用旧环境选择逻辑。相对路径以文件目录为准 |

SceneLoader 读写同一份初始描述，保存时保持 ID、引用与相对路径语义。加载时将文件 ID 解析为运行时索引。写回不包含控制器状态、世界矩阵、播放时间、GPU 地址或绘制列表。用读入、保存、重新读取后的语义一致性验证，无需编辑器。

Scene 持有按父先子后排列的 SceneNode 数组，每项含父索引、局部和世界变换。独立的实例表记录节点索引与 ModelInstance，渲染只遍历实例表。先确定最终数量，再原位创建实例并固定存储。现有 ModelInstance 拷贝构造会重新实例化模型，不能依赖容器扩容复制来保留姿态。

场景对象的位置只能通过节点局部变换修改。Scene 按父先子后计算世界变换，在求模型内部姿态前把结果传给 ModelInstance。m_Locator 只缓存该结果，不独立编辑或反向写回节点。场景对外不暴露可改根变换的实例引用，ModelViewer 独立实例原有的 Resize 用法不受影响。Model 保留内部 GraphNode、蒙皮和动画资源，ModelInstance 保存各自姿态。展开内部骨架会重复数据并改变原动画索引，故层级只在根部衔接。

### 4. 模型加载和资源交付

一次加载以场景为单位，单个模型的交付以资源为单位。两者通过 ModelLoader::Load(path) 衔接，该调用成功时返回可直接实例化的 shared_ptr<const Model>，失败时返回带资源路径的错误。下图是调用顺序，虚线表示启动时绑定的函数调用。

```text
EngineApp::Startup
  ├─ 配置一次 ModelLoader（重建选项、资源初始化函数）
  ├─ SceneLoader::Load(输入, ModelLoader)
  │    ├─ 解析场景描述、校验父子关系、确定实例数量
  │    ├─ 每个有模型的节点 → ModelLoader::Load(资源路径)
  │    │    ├─ 命中 → 返回已有只读模型
  │    │    └─ 首次 → 读取模型 ┄→ Renderer::InitializeModelResources
  │    │                         初始化成功 → 缓存并返回只读模型
  │    └─ 原位创建独立实例，完成初始变换和范围计算
  └─ SceneRenderer::Initialize(已构建的场景)
```

- **SceneLoader 管理场景引用。** 它按场景目录解析相对路径，保留每个节点的模型请求和初始姿态。它不维护唯一模型表，也不操作渲染资源。即使两个节点引用同一模型，也分别创建实例。
- **ModelLoader 独占去重和交付责任。** .mini 避免重复转换，TextureManager 复用纹理，两者都不能代替模型复用。ModelLoader 以规范化后的完整模型路径为键，先查本次加载的模型表，未命中才读取并初始化。强制重建同样只对每个唯一资源执行一次。加载结束后释放表，实例的共享引用维持模型生命周期。
- **Renderer 只初始化当前资源。** ModelLoader 在临时数据有效期间同步调用传入的初始化函数。Renderer 不访问模型表、节点或场景文件。ModelViewer 使用同一模型加载接口，直接获得模型，无需创建 Scene。
- **失败时不发布半成品。** 初始化失败不写入缓存。SceneLoader 补充场景文件和节点信息，停止构建并释放未交付的场景。涉及已提交 GPU 工作的资源先等待完成再释放。EngineApp 只处理整场加载成功或失败。

如果由应用逐个串联读取、绑定和缓存，两个入口均须理解模型构建顺序。如果 ModelLoader 直接调用具体 Renderer，模型模块会反向依赖绘制实现。这里仅传入一个同步函数，保留编译依赖方向，无需增加资源管理器、接口继承体系或第二套缓存。

保持 .gltf、.glb、.h3d 到 .mini 的原有转换和有效缓存判断。保留 .mini 版本、字节布局、字段读取次序及模型内部索引。现有 .mini 可直接复用，不因入口迁移重新转换。

加载器当前在局部变量中读取材质纹理索引、纹理名、选项和基准目录，随即调用 LoadMaterials。若延后绑定而只返回 Model，这些信息会丢失。初始化函数仅在调用期间借用可写模型及临时数据，完成几何与材质上传、纹理引用、描述符及管线状态初始化，不留存临时数据指针。初始化返回后，ModelLoader 结束可写阶段。此后 Renderer 只读共享模型。模型继续持有既有 GPU 资源，本次解除的是对剔除、排序和绘制策略的依赖。

| 数据 | 归属与更新 |
| --- | --- |
| 几何、材质、纹理引用、Mesh 元数据 | Model 持有，Renderer 初始化一次，原缓冲、偏移和绑定布局不变 |
| 动画状态、姿态、骨骼、节点变换缓冲 | ModelInstance 持有，CPU 求值和 Renderer 上传分开 |
| 相机、灯光、环境选择、世界范围 | Scene 持有，应用控制输入，渲染器读取 |
| 阴影相机、视口、各视图可见项 | SceneRenderer 组织，Renderer 通过 MeshSorter 排序并执行 |

未来 GPU Scene 可引用已有缓冲并增加场景级剔除记录与间接命令。本次不合并、复制或重新排布模型 GPU 数据。

### 5. 逐帧更新和绘制职责

SceneRenderer 决定哪些实例参与哪个视图、何时上传和以何种顺序执行各阶段。Renderer 决定单个实例中的哪些网格可见以及如何绑定和绘制。两层以单个实例和当前视图的绘制队列为界。

| 操作 | SceneRenderer | Renderer |
| --- | --- | --- |
| 实例准备 | 在初始化时遍历实例安排缓冲准备，每帧在首个视图之前安排上传 | 针对单个实例操作现有缓冲，只读 CPU 姿态，不修改根变换和动画时间 |
| 视图收集 | 选择相机、目标和阶段，遍历场景实例 | 读取单个模型的网格，按传入视图剔除并提交，不访问 Scene |
| 阶段执行 | 决定收集结束、排序和绘制时机，不解释网格内存和材质描述符 | 使用 MeshSorter 排序和绘制，不选择全场景的阶段顺序 |

场景只提供只读绘制数据和上传所需的实例缓冲访问权限。上传不要求开放整个场景的写权限。

- 动画阶段只推进一次播放时间并求局部姿态。矩阵阶段使用根变换和内部节点计算 Mesh 世界矩阵、逆转置法线矩阵、骨骼和剔除变换。当前 Model.cpp 中骨骼通过 cb[jointIndex].World 回读映射的上传缓冲。拆分后以实例已有的 CPU 节点仿射变换为世界矩阵来源，按相同节点索引恢复矩阵并乘逆绑定矩阵，剔除也读取这份变换。Renderer 在上传时填入原 MeshConstants 布局所需的世界矩阵和法线矩阵，按节点核对与旧结果一致。保留 skeletonRoot 的特殊处理，验证蒙皮实例随根移动。
- SceneRenderer 在视图收集前统一安排一次实例上传，Renderer 负责图形命令、复制和状态切换。沿用图形队列先更新、后绘制的顺序，不为阴影视图重复推进或上传。绘制时的骨骼绑定仍沿用已有路径。
- Scene 从各实例经根变换后的模型包围球合并世界范围。单实例保持原中心和半径。初始远裁剪面沿用现有最小值与半径规则，必要时覆盖相机到场景最远端。阴影相机按合并后的中心和范围更新，避免仅覆盖首模型。
- SceneRenderer 为主相机和阴影相机分别配置 MeshSorter，各自遍历全部实例。即使实例（包括多模型场景中的第三个模型）位于主相机视野之外，只要处于阴影视野内，阴影视图仍将其写入阴影深度缓冲（`g_ShadowBuffer`）。Renderer::SubmitModel 借用只读模型、实例变换和骨骼。Model 只封装变长 Mesh 记录的遍历，Renderer 负责按视图变换包围球、剔除、算距离并 AddMesh。SortObject 已携带独立几何和常量地址，足以跨模型收集。
- 每个视图收齐后排序一次。沿用深度预绘制、SSAO、阴影、不透明、天空盒、透明等现有阶段及其条件，同时维持既有 `DefaultPS.hlsl`（`#if 0`）主画面不采样太阳阴影贴图的着色策略，不改动 HLSL；阴影阶段的实际验收以阴影深度缓冲写入和命令提交为准。逐模型跑完整流程会破坏跨模型透明排序。Renderer 不遍历 Scene，Model 不接收 sorter，EngineApp 不编排绘制阶段。

## Risks / Trade-offs

| 已知限制或风险 | 处理边界 |
| --- | --- |
| SortKey.objectIdx 为 16 位 | 单个排序器最多寻址 65,536 个收集对象。按所有实例累计，非 Draw 条数。本次不扩容 |
| 全局纹理堆 4,096 项，采样器堆 2,048 项 | 公共资源也占额度，不能等同于模型数。保留限制，不重做分配器 |
| 模型内部遍历栈 32 层、统一根缩放、静态模型包围体 | 不把模型栈限制套给外层场景图，不承诺任意非均匀缩放或超出原包围体的形变剔除 |
| GLB 内嵌图片、非均匀关键帧、STEP、CUBICSPLINE、形态权重支持不完整 | 保持原能力，另案修复。原缓存对外部依赖变化及同名不同扩展源的识别限制仍存在 |
| 原 GPU Driven 文档仅讨论一个实例 | 同步说明阶段调度归属及实例引用范围，保留单实例作为测试子集，不改变间接绘制决策 |

## Migration Plan

先建立原 Bistro、ModelViewer 及 GM 基线。分步迁移入口与构建路径、提取场景绘制、解耦模型、接入固定多实例场景，最后接入文件加载并回归工具。每步保留可构建调用方。同步 PATH.md、根目录与 Assets/Bistro 的 README、应用 README、启动和采集入口。若回归失败，按逆序回退对应源码与工程引用，恢复原 SceneViewer 入口，沿用原模型缓存，无需数据降级。
