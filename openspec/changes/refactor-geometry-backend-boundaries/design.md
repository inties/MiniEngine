# 几何后端的职责、数据接口与执行顺序

## Context

基线为本地 `feat/mesh-shader` 的 `6a3ccc7d`。场景通过 `geometryIndex` 将同一个可绘制实例关联到两套几何资源。Indexed 绑定顶点和索引缓冲后执行 DrawIndexed。Meshlet 将网格划分成小块，由 Mesh Shader 读取并绘制。两者都支持 CPU 直接发命令和 GPU 剔除后间接提交。几何编码决定“如何读几何”，提交方式决定“谁生成绘制命令”。

传统路径先实现，新增 Meshlet 时复用了 CPU 收集排序和 GPU 实例分组。复用保留了同一套场景流程，但 Indexed 的管线创建仍分布在两个渲染器里，间接命令的构建和提交也留在公共调度层。详见 [提案](proposal.md) 和 [ADR 0002](../../../docs/adr/0002-gpu-pipeline-batches.md)、[ADR 0005](../../../docs/adr/0005-geometry-backends.md)。

| 代码入口（相对 MiniEngine） | 当前事实及对本次重构的约束 |
| --- | --- |
| [SceneRenderer.cpp](../../../MiniEngine/Rendering/SceneRenderer.cpp) | 已经按几何后端保存 CPU 和 GPU 两套提交状态。初始化靠地址比较和两个可空指针选择资源，每帧则按实际生效后端取槽位。保留帧级选择。 |
| [CpuRenderer.cpp](../../../MiniEngine/Rendering/CpuRenderer.cpp) 与 [GpuDrivenRenderer.cpp](../../../MiniEngine/Rendering/GpuDrivenRenderer.cpp) | 两份 Indexed 管线解析都做缓存查找、创建和底层对象去重。Draw 对 Meshlet 调用独立入口，对 Indexed 直接展开实现。 |
| [MeshletSubmission.cpp](../../../MiniEngine/Rendering/MeshletSubmission.cpp) | `19987399` 已移除 Indirect All，组表已是 20 字节。`6a3ccc7d` 已收回专属剔除管线、绑定和屏障。余下问题是依赖调度器私有函数和诊断头文件。 |
| [GpuDrivenDiagnostics.cpp](../../../MiniEngine/Rendering/GpuDrivenDiagnostics.cpp) | 核验器持有可修改的提交器指针，既读几何和管线编号，又在等待栅栏后释放提交器资源。单帧回读和 CPU 独立比较需要保留。 |

## Goals / Non-Goals

**目标**

- 改一种命令布局时，主要修改对应提交模块、布局声明和独立核验逻辑。公共调度器无需理解命令字节或另一后端的状态。
- 把重复的规则放在一处。两种后端允许拥有不同的内部步骤、缓存寿命和资源类型。每份数据能明确指出创建者、使用范围和释放者。
- 保留初始化与正常帧的工作边界。任何新增的逐物体开销、GPU 阶段或同步都需要先撤回并重新评审。验收比较同一个后端、同一种提交方式在重构前后的表现。

**非目标**

不调整渲染算法、光照、剔除精度、批次粒度、材质绑定协议、缓存版本、设备支持条件或错误回退策略。不恢复旧绘制模式，不要求 Meshlet 快于 Indexed。守住现有性能和行为是本次验收目标。

## Decisions

### 1. 几何后端并列，保留两套提交调度

两个维度已经在 `SceneRenderer::Backend` 组合完成。让 SceneRenderer 直接操作命令模板会把视图管理和命令生成混在一起。按四种组合复制渲染器又会重复排序、剔除和回退判断。因此保留现有对象关系，在各自的调用点拆出后端实现。

```text
SceneRenderer                         每帧选择一个生效后端和提交方式
├─ RenderScene                         共享几何元数据、实例、变换、材质
├─ IndexedGeometryResources / MeshletGeometryResources
└─ Backend[Indexed | Meshlet]           每个槽位只使用对应几何
   ├─ CpuRenderer                       每视图收集、排序
   │  ├─ DrawIndexed  → IndexedPipeline
   │  └─ DrawMeshlets → MeshletPipeline
   └─ GpuDrivenRenderer                 分组、视图资源、实例剔除调度
      ├─ IndexedSubmission → IndexedPipeline
      └─ MeshletSubmission → MeshletPipeline
```

小图中的两条分支表示备选实现。同一帧可以同时使用所选后端的 GPU 和 CPU 提交。管线模块管理图形根签名（着色器资源绑定约定）、着色器和管线状态对象（PSO）。Submission 专指间接提交，管理命令签名、计算管线、命令缓冲和批次。直接绘制只需两个同级函数。避免新增后端基类、工厂、虚调用、回调表或把后端特有步骤包装成空操作。

**普通帧的调用顺序**

| 现有位置 | 保留的工作和顺序 | 允许改变的代码归属 |
| --- | --- | --- |
| 帧首 | 解析请求、选可用几何、判断间接能力，上传一次变换。光照、粒子和全局描述符更新位置不动。 | 仅初始化接口变化，保留 `FrameOptions`、日志和回退条件。 |
| 主视图准备 | CPU 收集排序，GPU 模式再做主视图剔除。主深度和不透明颜色共用主视图结果。 | 在原 Prepare 内执行后端专属准备。 |
| 深度及光照 | 深度阶段先间接再直接，随后按原条件填光照网格并执行 SSAO。仅显示环境遮蔽调试结果时跳过阴影和颜色。 | 每阶段 Draw 入口选择具体实现，空范围仍早退。 |
| 阴影、颜色 | 独立准备阴影视图并绘制。主颜色继续用主视图结果，不重新剔除。各混合阶段仍先间接再直接，天空和透明绘制位置不动。 | 透明始终直接绘制。保留按模型 `hasSkin` 或材质 Blend 划入直接集合的现有规则。 |
| 帧尾 | 普通帧只走原 Finish。显式核验帧才记录复制并等待该帧。 | 仅调整核验临时资源的释放责任，见决策 5。 |

### 2. 初始化用类型确定后端，循环内直接使用具体数据

目前 `Initialize(data, indexed*, meshlets*, ...)` 允许两个资源都缺失或同时存在。增加断言仍会让调用者拼装组合。为 CpuRenderer 和 GpuDrivenRenderer 各提供两个初始化重载，第二项分别为 `const IndexedGeometryResources&` 和 `const MeshletGeometryResources&`。CPU 其余参数保留错误输出，GPU 继续接收候选索引的常量引用、原因输出并返回 `GpuInitResult`。

- SceneRenderer 先按现有次序检查所有模型的编码覆盖及设备能力，建立两条可用的直接路径，再用同一个局部初始化函数依次处理两种 GPU 资源。以明确的后端槽位和具体资源调用重载，删除对象地址比较。保留 Ready、Unavailable、Error 的区分。间接不可用时同后端退回 CPU，初始化错误仍上报并清理。关闭独立深度也只改变提交方式。
- 重载只负责绑定类型并进入同一份初始化遍历。私有状态用已有 `GeometryPipeline` 标记当前绑定，由重载确定，外部不再传第二个类型参数。CPU 只借用当前几何，GPU 只创建当前的具体 Submission。两种资源的存储保持私有，初始化失败和 Shutdown 清除借用及部分构建的资源，未就绪槽位不能绘制。不得由空指针推断 Indexed，也不另存一份每帧模式。
- CPU 继续在初始化预解析每项的管线编号。Prepare 沿用现有两种球测试和距离计算，按视图提前选好测试函数。CPU 模式遍历全部项，GPU 模式只遍历 `m_DirectOnly`。Draw 在空检查后按阶段选择一次函数。每个函数直接循环原排序结果，保留索引范围循环和每次最多 65,535 组的直接 DispatchMesh。
- 保留两个直接绘制函数中的短绑定序列，避免逐项传递槽位集合。保留 Indexed 的变换偏移和顶点视图、Meshlet 的默认关节绑定和模型数据绑定。资源类型决定绑定，不另建每帧分派层。设备能力只在现有初始化入口检查。

### 2.1 提交与推送边界

每组先检查差异并增量构建 Profile，完成后分别提交和推送。基线及正式对照使用相同构建设置。任务 2.1–2.3 作为图形管线里程碑，2.4 单独迁移 CPU 入口，之后依次提交 GPU 提交模块、核验、精确复制及验收记录。每次提交只包含对应文件及进度。

### 3. 共用管线选择规则，分开管理输入布局和缓存

当前 `MeshPipeline.cpp` 中的自由函数 `SelectPipeline` 在深度阶段先丢弃部分属性，Meshlet 的 Resolve 和 Find 又额外接收原始属性恢复布局。直接取消裁剪会增加管线和批次，所以要把裁剪移动到正确的缓存入口。

| 输入或操作 | 目标归属和约定 |
| --- | --- |
| `SelectPipeline(pass, separateZ, attributeFlags, material, key)` | 保留自由函数和返回语义。公共键仍用 `MeshPipelineKey` 表达阶段、完整属性、着色器族、深度和双面状态。只决定阶段是否参与及公共状态。 |
| Indexed 的键 | `IndexedPipeline::Resolve` 收到键副本，Depth 和 Shadow（含镂空）只保留 Position 与 Skin，颜色保留全属性。专用输入布局、顶点缓冲选择和顶点着色器移入该模块。 |
| Meshlet 的键 | 刚性纯深度仍只保留位置相关标志。蒙皮纯深度、镂空深度和颜色保留完整布局。Resolve 和只读 Find 使用同一规范化函数，去掉重复的 attributes 参数，调用者也不再补属性。 |
| 公共着色状态 | `MeshPipeline.*` 保留 ConfigureMeshState，增加单一像素着色器选择函数。按直接或间接绑定选择对应字节码，纯深度无像素着色器，镂空用对应深度变体，颜色沿用切线与 UV1 的四种组合。 |
| Meshlet 专属变体 | 用 Direct、Cull、VerifyCull 命名放大着色器（AS）与网格着色器（MS）的现有三组入口，明确区分着色器路径与普通、核验两个 PSO 槽。表长和布局位用静态断言约束，保留编译期特化和现有工程生成顺序。 |

新增 `IndexedPipeline.h/.cpp`，将两份 ResolvePSO 的查表、创建和底层 PSO 指针去重合为一份。直接和间接各自持有根签名、键表和编号表，分别绑定资源，不共享编号。保留设备级缓存和原 ShutdownDeviceResources 释放时点，避免切换场景时重新编译或改变编号顺序。Meshlet 保留现有对象级管线。直接绘制和间接提交都在初始化解析编号，绘制时按编号取对象。

透明等距项尤其敏感。保留 Indexed 的 PSO 编号和 Meshlet 当前按透明键首次出现顺序生成的 `transparentOrder`，继续用场景项编号打破平局。不得用重新排序的全局管线表替换。

### 4. 共享实例剔除调度，命令与专属资源归各自提交模块

现有 Indexed 构建器只从 GroupBuilder 取键，从分组范围取起点。Meshlet 已经接收键和范围。因此两边都能消费轻量的分组结果，无需把临时成员容器传给后端，也无需定义一个能表示所有命令的通用结构。

**数据流与所有权**

| 数据 | 写入者和寿命 | 消费者 |
| --- | --- | --- |
| `InstanceGroupKey` | 初始化时由 GpuDrivenRenderer 按几何编号和三个阶段 PSO 编号分组，缺席阶段为 kInvalidPipeline。新组首次出现时追加键，让构建器只存成员，避免再存一份键。 | 两个 Submission 的初始化按组号只读访问键及范围，不保留临时引用。 |
| `GpuObject` 与 `InstanceGroup` | 公共层按原顺序展平，32 字节对象、8 字节起点和数量记录。静态 GPU 表属于当前后端槽位的 GpuDrivenRenderer。 | 实例剔除使用同一组号和对象区间。只有 Meshlet 沿用对象到场景项的索引映射，由 GpuDrivenRenderer 持有并直接借给核验器。提交器只在申请核验资源时接收对象数量。 |
| 每视图数据 | 公共层持有主视图和阴影各一套 `CullConstants`、可见记录和各组计数。初始化由所选提交模块提供记录步长。 | Indexed 每项 4 字节对象编号，Meshlet 每项 8 字节变换与材质索引。公共缓冲改称 `visibleInstances`，核验专用对象编号仍独立。 |
| 每阶段命令 | 对应 Submission 创建、更新、读取和释放。保留现有 `PipelineBatch` 的 PSO、首命令、容量语义。 | Draw 只接收需要的公共缓冲引用、场景、视图与阶段。核验只借用布局和缓冲描述。 |

保持按候选首次出现顺序分配组号，键、范围和组内项映射索引一致。禁止按哈希表枚举顺序生成组。继续使用 `kIndirectPasses` 的 Depth、Opaque、Shadow 顺序和现有视图映射，不能混用阶段索引和剔除常量的 passIndex。复用 `RenderTypes.h` 的 ViewId 显式映射主视图与阴影视图，消除对 `GpuDrivenRenderer::View` 的反向依赖。

**公共调度与具体调用**

1. GpuDrivenRenderer 在初始化检查设备、候选和容量，调用所选提交模块解析每阶段 PSO，执行一次公共分组和展平。两个模块都接收只读的键与范围，提交模块不接收场景项映射。保留各自尺寸检查、失败原因和资源清理。每阶段临时构建数据只在所属模块初始化期间存在。
2. 每次 Prepare 仍在原 GPU Cull 计时区间调用 DispatchCull。本次需要写颜色的条件是主视图且 needColor 为真，阴影视图不得重置主颜色命令。Indexed 在原绑定位置设置自己的计算根签名和 PSO。Meshlet 继续用 BeginCull 恢复命令头并绑定专属资源。公共层清计数、切换可见缓冲、绑定对象与变换、上传视锥常量、分块派发。在原分块边界保留公共 UAV 屏障和 Meshlet 专属屏障。Meshlet 仍在 EndCull 将命令缓冲切到间接读取和着色器读取状态，然后公共层完成视图输出转换。
3. Indexed 在剔除计时结束后由 `IndexedSubmission::BuildCommands` 执行原来的阶段过滤、计时和 DispatchBuild。Meshlet 在剔除时已生成任务，直接结束 Prepare。不要合并两者的计算过程，也不要给 Meshlet 增加空的 Build 阶段。
4. Draw 在阶段入口直接调用具体提交模块。Indexed 使用对象表和可见编号，Meshlet 使用可见实例和视锥常量。保留每批一次管线设置及 ExecuteIndirect 的原始参数和顺序。批次循环内不判断后端，不查找键，不转换数据。

**两个后端各自维护的事实**

- 新增 `IndexedSubmission.h/.cpp`，迁入模板打包、按 PSO／组号／绘制范围排序、DrawItem、BinRange、参数与命令计数缓冲、剔除和 Build 计算管线、命令签名及 ExecuteIndirect。保持 56 字节命令、实例数字节偏移 40 和各批动态计数。图形根签名由 IndexedPipeline 提供，签名销毁先于对应根签名。
- `MeshletSubmission.*` 保留 20 字节 GroupInfo、24 字节派发头和 16 字节任务。每个 PSO 合批，按每实例每 32 个小块计算任务容量，超过 65,535 个任务时分段。剔除时按实际可见实例追加任务，空组不追加。命令头和任务继续共用一个缓冲。将 Dispatch 改称 DispatchHeader、zero 改称 dispatchTemplate、Pass 的 capacity 改称 verificationMeshletCapacity，避免与任务容量和命令容量混淆。保持布局断言。
- 公共层只持有共享数据和当前提交实现。把 `InitCullBindings` 及其公共槽位从渲染器类移至渲染模块内部的公共剔除声明，保留根参数编号。将精确复制函数从私有静态成员移出，供两种提交和几何上传共用。删除 friend。无需给两种命令增加统一基类。

### 5. 核验只借用数据，提交模块回收自己的临时资源

只把提交器指针改为 const 仍然要求核验器理解整个实现。现有 `DiagnosticResources` 已能表达缓冲、恢复状态、数量和批次，继续沿用并补足只读信息。

- 将 `DiagnosticResources`、BufferEntry 和允许分配失败的 DiagnosticBuffer 声明移到独立的 `GpuDiagnosticResources.h`。公共视图与阶段条目保持固定大小，用实际 GeometryPipeline 区分布局。Meshlet 补充只读几何资源、对象到场景项映射及只读管线查找所需的 `const MeshletPipeline*`，仅调用 Find。CPU 元数据按引用或指针加长度借用。复制命令需要可转换状态的 GPU 资源，BufferEntry 保留非拥有指针及恢复状态。禁止暴露提交器、创建接口或释放接口。
- 提交器按现有时机提供借用描述。核验器只保存本帧有效的引用值，不能保存指向 GetDiagnosticResources 返回临时对象内部的指针。保留已有回读副本和批次快照，几何仅复制描述和包围球。普通帧不构造核验视图、不分配回读资源、不等待。
- 保留 SceneRenderer 中 BeginVerification、RecordCopies 和 Finish 的位置。仅核验分支调用 Finish(true)，在上下文归还前完成原来的一次等待，随后调用 `backend.gpu.EndVerification()`，再由核验器 Verify 比较已复制的数据。释放时点仍在等待之后、CPU 比较之前。提前分配失败由创建者回收部分资源。录制回读失败也必须等已提交工作完成再释放，随后报告失败。Indexed 不需要 Meshlet 的临时缓冲。
- `VerifyMeshlets` 在原文件按预期可见集合、实例到场景项映射、派发头和任务范围、AS/MS 实际记录拆为局部函数。映射资源的作用域覆盖其所有消费者，保留首个差异、统计和 CPU 独立参考计算。不得直接把提交器生成的批次作为预期值，不能用 GPU 输出自证正确。

核验变体当前在初始化创建。将核验 PSO 失败改成只禁用核验会改变启动失败行为，本次只调整所有权，保留创建时机和失败语义。

### 6. Meshlet 几何表的精确复制

保留 ModelLoader、两种上传接口和原始几何缓冲的创建时机。仅将 RenderScene.cpp 中的 Meshlet 几何表改用已有静态缓冲上传函数，按实际字节数 memcpy 到 UploadBuffer，避免 Core 的原始指针重载向上取整到 16 字节读取。保留总数上限检查及 40 字节步长。551 条时只读 22,040 字节。Core 在资源分配失败时可能已解引用无效资源，外层检查不能保证可恢复，本次沿用已有创建约定，不调整 Core。

### 7. 文件依赖和删除清单

以下文件均位于 `MiniEngine/Rendering/`，新增声明按真实使用关系拆分，优先复用现有文件。

| 文件 | 调整后的边界 |
| --- | --- |
| `SceneRenderer.cpp`、`CpuRenderer.*` | 类型化初始化、原帧流程、两个直接绘制函数。删除重复 Indexed 管线创建和按地址选择后端的代码。 |
| `MeshPipeline.*`、新增 `IndexedPipeline.*`、`MeshletPipeline.*` | 公共选择与两个具体图形管线。公共头不再声明 Indexed 顶点视图辅助函数。两个后端互不包含。 |
| `GpuDrivenRenderer.*`、新增 `IndexedSubmission.*`、`MeshletSubmission.*` | 调度器调用两个具体实现。公共层删除 Indexed 的 PassBuildData、PassBuffers、命令签名、Build 常量和命令打包。提交模块不包含调度器或核验器头文件。 |
| 新增 `GpuSubmissionTypes.h` | 从 GpuDrivenRenderer.h 移出公共分组记录、视图映射、剔除常量、绑定槽位、初始化结果和批次声明。根绑定初始化与静态缓冲辅助函数放在已有 Renderer 模块。只放两种提交共用的内容。 |
| `IndirectDrawLayout.h`、`MeshDispatchLayout.h` | 保留与 HLSL 共用的常量。各自的 C++ 命令记录、偏移断言放在对应布局头的 C++ 条件区，供提交和核验共用。保证 Shader 预处理看不到 C++ 类型。 |
| 新增 `GpuDiagnosticResources.h`、`GpuDrivenDiagnostics.*` | 独立的借用描述与可失败缓冲声明。核验器只依赖数据、布局和只读查询。移除提交器指针和双向头文件依赖。 |
| `Renderer.*`、`RenderScene.cpp` | 共用根绑定和精确上传实现，仅改几何表的上传调用。 |
| `Rendering.vcxproj`、`Rendering.vcxproj.filters` | 登记新增文件。保留现有着色器入口、宏、编译顺序和生成文件。 |

检验依赖方向时，沿头文件和实际调用两条线检查。调整 Indexed 命令打包不应触及 SceneRenderer、公共剔除循环或 Meshlet。变更 Meshlet 任务布局时允许同步其独立核验和对应着色器，不能要求 Indexed 认识任务记录。共享规则只定义一次，避免把算法差异也抽象成大量可选字段。

## Risks / Trade-offs

- **代码挪动造成热路径退化** → 保留原有粗粒度调用。按编号取 PSO 等短访问继续内联，后端选择只在初始化、原视图和阶段分支处进行。普通帧不新增容器、动态分配、整表复制、逐项间接调用、描述符重建、GPU 派发、屏障、回读或等待。保留计时名称及覆盖范围，使前后数据可比。
- **管线键或记录单位改变** → 对照同一输入的键归并、首次编号、批次、模板和任务容量。保留原结构尺寸、偏移断言和着色器布局。捕获时比较命令语义与数量，允许 GPU 地址、对象句柄和并行追加顺序不同。
- **缓存与借用失效** → 场景关闭时先销毁 GPU 与 CPU 使用者，再释放几何和公共数据。设备退出时按依赖逆序释放签名、PSO 和根签名。不要在场景切换时清空设备缓存，核验引用不能跨帧。
- **已有异常被重构掩盖** → 加载时精确字节复制直接属于上传接口修正。原评审其余问题单列如下，不能用本次验证替代专项结论。

| 仍需单独处理的问题 | 边界与原因 |
| --- | --- |
| 旧编码重建失败、无源 v14 与 v15 的选择 | 涉及可加载资产和不同来源的组合策略，需要独立的兼容性场景。 |
| 缺少 UV1 时镂空深度与颜色采样，AS 对 Wave 的假设 | 会改变着色器输出或线程协作。Bistro 通过也不能证明上述边界正确。 |
| 核验管线失败阻断正常初始化 | 调整失败策略会改变可用性和回退结果，另行确定。 |
| 转换阶段 sourceRanges 副本、模型文件格式声明分离 | 影响离线转换和来源标识，和本次运行时上传交接分开。 |
| 历史规格、跨后端性能排名 | 沿用本地两档模式和按 PSO 合批的实现。本变更不改写其他提案，也不代替原 Mesh Shader 性能目标的验收。 |

## Migration Plan

1. 记录实现前提交和差异。用同一 Profile 配置保留四种有效组合的行为和性能依据。提交移动与算法改动分开，避免用其他版本的合批报告代替基线。
2. 先统一管线键与像素着色器，再迁移 Indexed 图形管线及 CPU 入口。保留两种直接绘制和原透明顺序。切换公共键的同时调整两种后端的 Resolve 及 Meshlet Find，在选着色器之前执行规范化。刚性纯深度即使带 UV0 也必须选 RigidDepth，防止 SkinDepth 下标下溢。阶段结束应可增量构建。
3. 提取公共记录和静态上传函数。先解除提交器对调度器私有成员的依赖，再迁入 Indexed 提交并收紧 GPU 初始化。保留原核验所需数据，随后一次性迁移核验数据接口和释放方。
4. 单独修正 Meshlet 几何表末尾读取，核对奇数条几何记录。最后按 [任务清单](tasks.md) 复核依赖、画面、命令、性能。
5. 每个阶段形成独立可回退的修改组。若出现回归，先定位首次偏离的阶段，连同该阶段的接口、调用者和工程登记一起回退。无需转换缓存或修改场景。不得用关闭核验、改变路径、取消剔除或调整着色器掩盖差异。
