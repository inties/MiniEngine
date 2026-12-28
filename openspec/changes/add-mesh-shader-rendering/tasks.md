本轮从**第 7 节**开始。首版能少画三角形，但每帧先把所有可见实例拆成 Meshlet 清单，再筛选、重新分组，准备绘制花掉了更多时间。本轮先去掉这些步骤，再减少着色器读取顶点时的查表。最终看整帧 CPU 和 GPU 是否都比传统索引绘制更快。

[设计文档](design.md)给出接口、字段顺序和计算公式。下文的“设计第几节”均指该文档。第 7、8 节列出实现时要检查的结果，可以共用同一次构建和同一份绘制记录。**本轮功能验收只做 9.1 的四种组合**。规格中的兼容行为不逐条追加测试。

<details>
<summary>第 1 至 6 节是 ea44a535 已完成的首版记录，无需重做或复测。旧版的合并、显式展开和命令格式已由第 7、8 节替代。</summary>

## 1. 基线和公共数据边界

- [x] 1.1 在独立 worktree 确认基线、依赖及本地缓存写入位置，阅读 首版设计第 1 节 和四份规格。按用户要求复用已有 Bistro 对照数据，跳过基线构建和重复采样。不得覆盖主 worktree 的缓存。
- [x] 1.2 在 `Model.h` 分开几何元数据与节点网格引用，在 `ModelLoader.*` 隔离 v14 读取，迁移原 `RegisterGeometry` 等价规则。用真实旧缓存检查重复节点共用几何、多个 Draw 范围和材质编号均保留。
- [x] 1.3 按设计第 1、4 节修改 `RenderScene.*`、`SceneRenderer.*` 和上传交接，拆出 Indexed 专属缓冲、视图和自有 Draw 数组。核对加载器销毁后仍能绘制、失败可清理、每模型只上传一次。
- [x] 1.4 在 `MeshPipeline.*`、`CpuRenderer.*`、`GpuDrivenRenderer.*` 将阶段规则和几何取数分开，保持 Indexed 原有 PSO、根绑定及 56 字节命令。核对三档画面和现有单帧核验仍通过，不需要 Meshlet 资源。

## 2. 双编码资产与加载

- [x] 2.1 按设计第 2 节拆分 `MeshConvert.*`、`ModelConvert.cpp`、`BuildH3D.cpp`，在公共提取后分配逻辑几何编号。检查 glTF/GLB、H3D 和重复网格的引用，确认 Indexed 输出索引顺序、基址和深度流与基线一致。
- [x] 2.2 实现 Meshlet 构建、局部顶点映射、三角形编码、包围球和透明保序分组，加入 Model 工程。对 Bistro 和真实多范围几何逐段还原，对比三角形及绕序、透明顺序、局部编号和球覆盖，检查 16/32 位输入。
- [x] 2.3 按设计第 3 节实现 v15 公共头和两种专用描述区的独立读写、来源标识、临时替换及边界校验，连接 `ModelConverter/ModelAssimp.cpp` 与应用共用转换。核对 CNG 链接、头长 140、Meshlet 文件描述 44 字节和实际字节长度，验证转换器与应用互读。
- [x] 2.4 在 `ModelLoader.*` 实现发现和配对、单份重建、`-rebuild 1`、无源回退和两份上传的移交。用实际缓存的隔离副本检查缺失、截断、错误类型、越界、来源错配、仅 v14 和仅新缓存，不交付混合或无效记录。
- [x] 2.5 在 `Rendering` 增加 Meshlet 几何资源与 GPU 几何表，在 `Renderer.*` 预检并分配互不重叠的模型 SRV 区段。检查两个独立模型和重复实例的 bufferIndex、模型内偏移、48 字节结构及材质表起点。几何表空间不足时验证 Indexed 仍可运行。

## 3. Mesh Shader 直接绘制与切换

- [x] 3.1 在 `Core/CommandContext.*`、`PipelineState.*`、`CommandSignature.*` 补齐设计第 6 节的能力检查、List6 生命周期、DispatchMesh、管线流和命令签名。确认旧设备可跳过初始化，旧命令签名不变，新间接参数步长为 12 字节。
- [x] 3.2 在 `Rendering.vcxproj` 和对应工程筛选器单独注册 MS/CS 入口，按第 4、6 节实现字节解码、顶点变换和直接根绑定。编译全部使用中的深度、阴影、镂空和颜色变体，检查 DXIL 接口及调试层管线创建记录。
- [x] 3.3 在 `RenderTypes.h`、`SceneRenderer.*` 建立后端与提交独立选择、就绪状态和生效日志。验证 Indexed 仍为默认，设备能力不足和单编码资产能选对实际后端，两种提交可用性不互相污染。
- [x] 3.4 接入 `CpuRenderer` 的排序结果和 Meshlet Direct。按第 6 节处理相邻实例合并、二维分块与零项。核对直接 DispatchMesh 的单实例和多实例姿态、深度相等测试、第二套 UV、双面和阴影视口恢复。
- [x] 3.5 接入透明及含蒙皮模型的 Meshlet 直接提交。检查交叠透明、关节动画、不同姿态、空直接子集和关闭预绘制的画面。单独使用 Meshlet 缓存时所有模型阶段不得发出 Indexed 绘制。

## 4. Meshlet GPU Driven

- [x] 4.1 复用 `GpuDrivenRenderer` 的实例分组、压紧与视图调度。依设计第 7 节建立本后端独立组表、诊断映射、批次容量和固定段。核对同模型重复实例与不同模型局部 ID 重号，确认 Indexed 旧模板不读取新表。
- [x] 4.2 实现 `ExpandMeshletsCS` 和分块 `BuildComputeArgsCS`。检查组内压紧后 slot 与 objectID 不同的实例，确认每组展开数量等于可见数乘 Meshlet 数，无重叠、空段或过期读取。
- [x] 4.3 实现 `CullMeshletsCS`、`BinMeshletsCS`、`BuildMeshDispatchArgsCS`、波内压紧、屏障与状态转换。核对全量与剔除两档的计数、视图独立性、相切与缩放边界，验证全空后恢复。
- [x] 4.4 完成 Meshlet 间接 MS 的资源查表、按 PSO 跨模型批次和 ExecuteIndirect。用真实实例重复布置使一批越过 65535 组，核对段起点、空段命令计数、末段余数、材质和三角形覆盖，调试层无资源状态错误。
- [x] 4.5 按第 5 节接入全部六种组合。逐帧切换并开关深度预绘制，确认 GPU 候选与直接子集互斥完整，主颜色不读阴影视图结果，间接容量或能力不足时切回同后端 CPU。

## 5. 端到端验收与架构交付

- [x] 5.1 在 `GpuDrivenDiagnostics.*` 接入第 8 节按需回读和独立参考。验证两种间接后端在正常帧、仅 SSAO 深度、恢复和 CPU 跳过时的结论，检查常规帧无可见性回读等待。
- [x] 5.2 使用 Profile 真实 Bistro 默认机位和大网格穿越视锥边缘的机位，逐阶段比对主深度、阴影和后处理前颜色。确认至少一个机位的细剔除后三角形数严格减少且命令实际消费对应集合，未漏画。分别报告几何量和帧耗时。
- [x] 5.3 在支持设备上核对两种几何、三种提交和两种光照的十二种组合，检查 95 灯、镂空、透明及实际回退日志。另以真实多模型和蒙皮场景验收跨缓冲合批与关节变形，标明无法执行的用例。
- [x] 5.4 依 `AGENTS.md` 的耗时确认和性能分级要求开展对照。先检查无分析器 CSV、静态及临时显存，再对代表性组合采集 VS CPU Usage 和 Nsight GPU Trace。按时钟规则核对命令并在主 worktree 归档获准的性能结果。没有同频证据时不得宣称提速。
- [x] 5.5 更新 `MiniEngine/Application/README.md`、模型转换工具说明，补充 `docs/adr/` 双后端决策并同步索引。逐项核对新旧规格适用范围，运行 `openspec validate add-mesh-shader-rendering --strict` 和 `git diff --check`，汇报已通过、未验证及限制，清理本次临时产物。

## 6. Meshlet 性能优化

- [x] 6.1 保留显式展开，将细剔除与分批合并。核对主视图、阴影、仅深度、全量、清空恢复和多段命令。
- [x] 6.2 在非空 Bistro 负载对照融合前后的准备和绘制成本、指令数与整帧耗时，归档第一阶段结论。
- [x] 6.3 分析间接 Mesh Shader 绘制指令，优化重复取数或解码，保持绘制集合和输出一致。
- [x] 6.4 单独对照第二阶段的绘制指令和各阶段耗时，归档结果及限制。

</details>

## 7. 实例剔除后直接绘制

先保留现有的 Meshlet 缓存编码 1，便于单独衡量提交方式的影响。以下渲染文件位于 `MiniEngine/Rendering/`，着色器在其 `Shaders/` 目录下。

CPU 按排好的顺序逐个绘制对象。CPU 和 GPU Cull 在实例剔除后对相同的候选使用放大着色器（AS）筛选实例内部的小块（Meshlet），仅为保留的块启动网格着色器（MS）。Indirect All 直接启动 MS 绘制所有符合间接绘制条件的实例。

- [x] 7.1 先把数据读取从 `MeshletMS.hlsli` 的几何处理代码中移出。参照 `DefaultVS.hlsl`，由 `ObjectAccess.hlsli` 读取变换和材质编号，`MeshletData.hlsli` 定义字段，新增的 `MeshletAccess.hlsli` 选择模型缓冲并解码几何。按设计第 5 节检查直接、间接和镂空变体。MS 主体应能共用 `VertexTransform.hlsli` 和 `MaterialAccess.hlsli`，无需按提交方式分支、查剔除表或计算字节地址。Indexed 的资源绑定保持不变。

- [x] 7.2 在 `CpuRenderer.cpp` 和 `MeshletPipeline.*` 中按排好的绘制项逐个传入变换编号，删除相邻实例合并和 `TransformIDs` 上传。按设计第 1 节检查每条直接命令。每次调度只覆盖一个对象的 K 个连续 Meshlet，超过 65,535 个时才分段。相邻对象各用自己的变换，候选项派发 `ceil(K / 32)` 个 AS 组，透明物体和含蒙皮模型仍直接启动 MS。

- [x] 7.3 按设计第 5 节让 `MiniEngine/Core/PipelineState.*` 支持可选的 AS 字节码，并把它计入管线缓存键。`MeshletPipeline.*` 为两种间接方式共用一份根签名，约定相同的资源绑定位置。检查缓存能区分 Indirect All 的 MS 管线和 GPU Cull 的 AS + MS 管线。

- [x] 7.4 在 `GpuDrivenRenderer::Initialize` 和 `MeshletSubmission.*` 中按设计第 2 节生成只读全量实例表，并预先排好各阶段的命令。几何和三个阶段的管线状态都相同才归入一个实例组。每阶段再按管线状态对象（PSO）排列各组命令，保存每组首条命令的位置。检查全量命令和零工作量模板的分段位置一致。

  逐字段核对偏移。实例记录占 8 字节，存变换和材质编号。每组的静态信息占 24 字节。每条命令占 32 字节，包含 5 个根常量和 3 个调度维度。

- [x] 7.5 按设计第 1 节从 `SceneRenderer.cpp` 将本帧生效的提交方式传给 `GpuDrivenRenderer::Prepare/Draw` 和 `MeshletSubmission::Draw`。Indirect All 绑定加载时生成的全量实例表和命令。检查它跳过实例剔除和 AS，每个阶段的每个 PSO 只调用一次 `ExecuteIndirect`，其中允许有多条来自不同实例组或模型的 `DispatchMesh`。

- [x] 7.6 按设计第 3 节修改 `CullInstancesCS.hlsl` 的 Meshlet 分支、`CullMeshletInstancesCS.hlsl` 及对应资源绑定。每个视图先恢复零工作量模板并清零组计数。剔除线程写入可见实例的变换、材质编号，同时用原子最大值更新该段调度量。检查空组工作量为零、末段只覆盖实际数量。绘制前完成资源状态转换，阴影不能覆盖主颜色仍要使用的实例和命令。

- [x] 7.7 在新增的 `MeshletAS.hlsl` 中实现设计第 4 节的方案 A，每组 32 个线程处理同一实例的最多 32 个 Meshlet。通过包围球测试的项只在组内传给 `MeshletMS.hlsli`。检查末组无效线程不取数但参与同步，整组未通过时启动零个 MS 组。主深度和主颜色分别筛选，阴影使用自己的视图参数。

- [x] 7.8 在 `SceneRenderer.cpp`、`GpuDrivenDiagnostics.*` 和相关着色器接入设计第 7 节的单帧核验。触发时按场景绘制项和局部 Meshlet 编号，分别把 AS 测试的候选、MS 画出的结果与 CPU 独立计算的结果逐项比较。相同变换和材质的两个对象也要分得开，漏画或重复时能指出首处差异。普通帧不写这些记录，CPU 报告跳过，Indexed 仍核对原索引命令。

- [x] 7.9 在 `Rendering.vcxproj` 和 `Rendering.vcxproj.filters` 登记新着色器和包含文件，删除旧计算流程。增量构建 x64 Profile 后检查实际命令。实例剔除后应直接按管线提交，由 AS 筛选、MS 绘制。中间没有展开 Meshlet 或另行生成命令的计算调度，调试层没有绑定和资源状态错误。

  - AS 和 MS 的编译目标分别为 `as_6_5` 和 `ms_6_5`。第 7.3 至 7.8 项涉及同一套管线，在这里一并检查入口、根签名和实际绑定是否匹配。
  - 删除 `ExpandMeshletsCS`、`BuildComputeArgsCS`、`CullMeshletsCS`、`BuildMeshDispatchArgsCS` 及其专用缓冲、绑定和计时。`BuildDrawCommandsCS` 仍为 Indexed 生成索引绘制命令，须保留。

- [x] 7.10 在编码 1 上对照设计第 4 节的方案 B。让同一命令内的多个实例共用 AS 线程组，用同一编译选项切换剔除线程的写法和 AS 的读法。两种方案在同一 Bistro 机位画出的对象、每块出现次数和三角形数必须一致。用无分析器的引擎 CSV 对照整帧及各阶段耗时。只有 B 的整帧 GPU 收益超过波动且 CPU 没有可重复的退化时才选 B，否则保留 A。记录依据，只保留选定实现。

  升级缓存之前，保留选中方案在编码 1 下的文件大小、显存、绘制与计时数据，供第 8.5 项对照。

## 8. 让 Meshlet 直接读取连续顶点

固定第 7.10 项选出的分配方式。设计第 6 节规定文件字段、地址公式和属性步长。以下路径相对 `MiniEngine/`。缓存升级只影响 Meshlet。开发目录下的 Bistro 资产与主工作树共享，旧缓存兼容性检查使用隔离副本。

- [x] 8.1 在 `Model/MeshletConvert.cpp` 复用 `Model/MeshConvert.cpp` 的属性打包方式，按每个 Meshlet 的局部编号分别写位置和其他属性。局部到源顶点的映射只在转换时使用。从生成的数据还原三角形，检查范围、绕序、重复面的出现次数、透明图元顺序及属性精度与源几何一致，包围球覆盖所有局部顶点。

- [x] 8.2 在 `Model/ModelLoader.h` 和 `Model/ModelCache.cpp` 中将 Meshlet 专用编码从 1 升到 2，更新读写和范围校验。检查转换工具和应用共用的 v15 文件头仍为 140 字节，每份 Meshlet 几何描述为 36 字节。按[缓存规格](specs/geometry-encodings/spec.md)核对 `Model/ModelLoader.cpp` 的分支。源模型可读时保留有效的同源 Indexed 文件，仅升级旧 Meshlet。缺少源模型时可使用有效的 Indexed（包括 v14），仅有旧 Meshlet 时明确报错。

- [x] 8.3 同步 `Rendering/RenderScene.h`、`Rendering/Shaders/MeshletData.hlsli` 和 `Rendering/Shaders/MeshletAccess.hlsli`。GPU 几何记录在 36 字节描述前增加 4 字节模型缓冲编号。检查直接和间接绘制都按模型编号及局部顶点编号寻址，不再读取顶点映射。无蒙皮、无镂空的纯深度绘制只读取位置流中的顶点数据。

- [x] 8.4 在 `Rendering/MeshletPipeline.*` 的 `Resolve` 和 `Find` 及其 CPU、GPU 初始化和诊断调用处传入原始 `attributeFlags`。同步着色器入口和工程登记。按切线、两套纹理坐标和蒙皮字段是否存在核对编译期步长。镂空各阶段须选用材质指定的同一套坐标，深度与颜色位置计算相同。Indexed 输入布局和透明同距排序不变。

- [x] 8.5 对照第 7.10 项保留的编码 1 结果与编码 2 结果。按设计第 8 节分别列出文件大小、上传字节、常驻显存、纯深度绘制的指令与访存、各阶段和整帧耗时。分开说明重复存储的边界顶点增加了多少字节、取消映射表节省了多少字节。无法测到的项注明原因，不能用字节估算推断提速。

## 9. Bistro 功能和性能验收

- [x] 9.1 核验 Bistro 负载，核对两种几何、CPU Culling 和 GPU Driven Culling 的组合。

  从仓库根目录运行 `./MiniEngine/Application/LaunchBistro.ps1 -Configuration Profile`。[启动脚本](../../../MiniEngine/Application/LaunchBistro.ps1)会加载 `Bistro.scene.json`。在同一次运行中按 Backspace 打开调试菜单，保持机位、姿态和默认光照（Forward+）不变，开启 `Renderer/Separate Z Pass`。下表两项设置均在 `Renderer` 菜单中。

  | `Geometry Pipeline` 选择的几何 | CPU Culling，`Drawing Mode` 选 `CPU` | GPU Driven Culling，`Drawing Mode` 选 `GPU Cull` |
  |---|---|---|
  | Indexed（传统索引绘制） | CPU 剔除后直接绘制索引 | GPU 剔除后间接绘制索引 |
  | Meshlet（网格着色器绘制） | CPU 剔除实例后由 AS 筛选候选，透明物体和含蒙皮的整个模型直接启动 MS | GPU 剔除实例后由 AS 筛选，MS 绘制 |

  - **实际模式**　调试日志中的 `effective` 应与所选几何和提交方式一致。发生回退时，该组合尚未验证。
  - **画面**　按表格同一列比较 Indexed 和 Meshlet 的主深度、阴影深度及后处理前颜色。漏画、重复绘制或无法解释的差异均不通过。
  - **绘制内容**　在右列的两组中分别触发 `Renderer/Verify GPU Frame`。按设计第 7 节检查实际命令和绘制内容，并从同一次 Meshlet 核验中确认局部剔除后实际绘制的三角形数减少。

- [x] 9.2 按设计第 8 节记录性能数据。只用无分析器的引擎 CSV 判定整帧耗时，同步核对 GPU 核心和显存的实测频率。用 Visual Studio CPU Usage 和 Nsight GPU Trace 分析有代表性的准备与绘制命令。报告分清静态指令数、实际执行次数和耗时，不能把整条绘制命令的耗时都记给 MS。按[项目规则](../../../AGENTS.md)在主工作树归档原始数据和报告，实测同频与默认频率分别列出。

- [x] 9.3 更新 `MiniEngine/Application/README.md` 和 `MiniEngine/ModelConverter/readme.md`，说明三种提交方式的实际行为、单帧核验输出以及旧 Meshlet 缓存如何升级。按菜单和加载日志核对说明。运行 `openspec validate add-mesh-shader-rendering --strict` 和 `git diff --check`，两项均应通过。

- [ ] 9.4 仅对比 Meshlet + GPU Cull 与 Indexed + GPU Cull。按设计第 8 节逐个 Bistro 场景报告整帧 CPU 和 GPU 的中位数、配对差值和波动。第 9.1 项通过，且每个场景的 CPU 和 GPU 两项都严格快于 Indexed、收益都超过波动，才可勾选。持平、只有一项胜出或证据不足都保留未完成并说明原因。
