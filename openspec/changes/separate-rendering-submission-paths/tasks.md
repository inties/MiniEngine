## 1. 资产准备与工程边界

- [x] 1.1 在修改共享缓存前确认 Bistro 源资产、纹理和部署目录联接。
- [x] 1.2 清理 ModelH3D 的旧查看器上传、纹理表和外部堆引用。同步 BuildH3D、ModelConvert、MeshConvert 及 ModelConverter 的转换入口和命名空间，核对转换链无 Renderer 符号依赖且仍能读取源顶点、索引和材质。
- [x] 1.3 按设计第 1 节在 MiniEngine.slnx 建立 Scene 和 Rendering 静态库，更新各工程的项目引用、配置、包含路径、预编译头和 filters。核对 Application、Scene、Model、Core 和 Rendering 之间无反向依赖。
- [x] 1.4 将 Renderer、场景渲染、GPU 诊断、灯光、粒子及相应 Shader 编译项移交 Rendering，保留 DXC 设置与文件级输出。检查每个编译单元只归一个工程，字节码头在新工程生成并可被消费。

## 2. v14 资产与加载交接

- [x] 2.1 在 Model.h、Material.h 和转换端落实设计第 2.1 节的磁盘类型、独立顶点特征和材质语义。检查 Draw 起点 56 B、单条 12 B、材质常量 44 B，所有 Mesh 分配、遍历和写出使用同一尺寸公式。
- [x] 2.2 更新 glTF、GLB 和 H3D 的几何分组、深度流、重复节点克隆和骨骼映射。对照真实模型检查几何范围共享、变换独立、完整 Draw 序列、裁切 UV、节点边界和骨骼区间。
- [x] 2.3 同步 SaveModel、ModelLoader 和转换工具的唯一版本号与读写规则。验证旧版本不会进入解析，截断记录或越界局部引用在建表前被拒绝，失败信息可定位模型和记录。
- [x] 2.4 将材质源数组、hasSkin、几何字节数和 TextureRef 归 Model，保留 ModelInstance 的姿态计算与只读查询。移除模型显存表、实例上传及渲染友元。核查资产头文件无 PSO、根槽、描述符下标或提交接口。
- [x] 2.5 以 GeometryUploads 和 TakeGeometryUploads 替换加载回调，更新 EngineApp::Startup 与 SceneRenderer::Initialize。保持 SceneLoader::Load 签名，验证重复路径只登记一次，移动交付和 ClearCache 后无未归属缓冲，加载失败不进入绘制。

## 3. 公共渲染数据与资源

- [x] 3.1 按设计第 3 节建立 RenderTypes 和 RenderScene，按唯一模型创建 ModelRenderResources。检查每个非空几何块只上传一次，拷贝完成即释放临时缓冲，缺失或大小不符包含明确错误。
- [x] 3.2 建立 Geometry、RenderMaterial、RenderItem、SceneTransforms 及局部到全局索引映射。核对不同模型相同偏移不合并、共享几何的多条 Draw 不丢失、共享节点的不同网格仍各自剔除，首尾节点反算正确。
- [x] 3.3 收窄 Renderer 的公共资源接口，迁移缺省纹理、采样器组合、公共区刷新和容量预检。验证 CPU 五槽表与 GPU 相对下标指向相同描述符，公共区只扣除一次，容量不足时不发布场景。
- [x] 3.4 建立 64 B GpuMaterial 和 128 B TransformData 的打包、偏移断言及统一上传，删除旧 256 B 模型常量布局。核对静态材质单份、非空节点每帧一次拷贝，上传分配偏移和逆转置矩阵列正确。

## 4. 公共着色与管线规则

- [x] 4.1 按设计第 7 节拆出 SceneData、ObjectAccess、MaterialAccess，同步 GpuScene、模型 VS/PS 与 Cull 的缓冲声明。验证 CPU 由根地址读第 0 项，GPU 经可见编号读取同一资源，直接变体不引入无界数组。
- [x] 4.2 提取公共位置变换和 MaterialEvaluation，保留现有宏壳文件。编译四组颜色变体、蒙皮、纯深度和镂空变体，核对公共算法无 GPU_DRIVEN 分支，法线、UV、裁切各有单一实现。
- [x] 4.3 在 MeshPipeline 实现 SelectPipeline、SelectVertexView、ConfigureMeshState。按设计第 4 节逐项核对两种深度策略下的参与条件、顶点布局、目标格式、混合、深度、偏置和双面状态。
- [x] 4.4 按设计第 7.2 节分别建立 CPU、GPU、天空盒、Cull 和 Build 的 C++ 签名与槽位，移除相应 HLSL 签名。核对可见性、表掩码、静态采样器及 Core 上限，检查实际 PSO 创建时无绑定错误。
- [x] 4.5 各提交器以私有 ResolvePSO 从公共规则建立实际管线和稳定编号。检查无 CPU 管线复制、外部数组读取、8 位截断或编号相邻假设，场景加载后切换模式和深度策略不创建管线。

## 5. 对象分配与直接绘制

- [x] 5.1 在 SceneRenderer 实现整模型蒙皮和透明分流、设备能力判定、三种模式及逐帧回退。核对候选与 directOnly 互斥且并集为全量，公共资源错误停止启动，间接不可用时日志给出原因。
- [x] 5.2 实现 CpuItemPipelines、CpuDrawItem 与 CpuRenderer::Prepare。用同一收集函数处理全量与子集，检查空子集不会遍历全量，主视图和阴影分别剔除，准备阴影后主颜色及透明列表未变。
- [x] 5.3 实现阶段排序函数及 CpuRenderer::Draw，恢复骨骼区间绑定和每条 Draw 的直接提交。核对透明跨模型从远到近，等距稳定，空列表无状态副作用。移除 MeshSorter、旧单实例入口及 SubmitCpuSubset，检查正式工程无剩余调用。

## 6. 间接绘制与帧调度

- [x] 6.1 按设计第 6 节重建 GpuDrivenRenderer 的候选分组、对象重排、视图与阶段缓冲。核对不同材质的兼容实例能合组，同一几何的不同状态不误合并，GPU 模块不持有 CPU 范围或第二份材质表。
- [x] 6.2 统一 IndirectDrawLayout、命令签名、模板、Build 和核验读取。对照签名和诊断读取检查字节偏移 0、4、20、36，实例数偏移 40、步长 56，批次前缀和、最大容量和计数偏移正确。
- [x] 6.3 接通逐视图 Cull、分阶段 Build 与 ExecuteIndirect。检查每次计数清零和资源屏障，主视图结果留到颜色阶段，空组无命令、多 Draw 每范围一条，零模板阶段不分配或调度。
- [x] 6.4 按设计第 8 节让 SceneRenderer 统一调度，移出提交器内的目标、清空和视口操作。核对主深度、SSAO、阴影、颜色、天空盒、透明及后处理顺序，单路径和混合路径均只清空一次，关闭独立深度时 DSV 可写。
- [x] 6.5 更新 GpuDrivenFrameVerifier 的对象索引、阶段筛选、回读与状态恢复。检查单次请求只等待该帧，核验允许无序输出且保留重复次数，CPU 模式跳过，普通帧无额外回读和等待。
- [x] 6.6 按设计第 10 节接通失败退出、场景释放和设备清理。验证正常退出与中途加载失败均安全，所有借用地址先停止使用再释放，路径资源先于共享资源销毁。

## 7. 集成验收与说明

- [x] 7.1 构建正式解决方案 x64 Debug、Profile、Release，核查 ModelConverter 受影响入口。复核工程和源文件依赖，确认 Model 与 Scene 无渲染依赖，两条路径互不包含或调用，旧查看器不参与验收。
- [x] 7.2 使用真实 Bistro 验证旧缓存自动重建、v14 直接复用、源变新和 `-rebuild 1`。在隔离副本验证无源时有效缓存可读、失效缓存报错，不移动或删除共享源资产。
- [x] 7.3 从正式部署入口切换 CPU、Indirect All、GPU Cull、Separate Z Pass 和 SSAO 调试并恢复。运行时检查深度、阴影、镂空边缘、法线、天空盒、透明和后处理，核实两种间接模式 Verify GPU Frame 通过，调试层无新增错误。
- [x] 7.4 用可用的真实模型和设备覆盖多实例、动画、蒙皮混合、空子集及不支持间接绘制的情况。用 Profile 核对可见数量及批次，结合场景运行结果和源码核对 CPU 收集范围及上传次数。列明受资产或设备限制的未覆盖项，耗时测试按项目约定先确认。
- [x] 7.5 更新 Application/README.md 的缓存、上传页、回退和核验说明，按实际落地的稳定入口同步 PATH.md。对照设计中的旧约束取代范围，检查运行说明不再承诺旧缓存直读或归档查看器兼容。
