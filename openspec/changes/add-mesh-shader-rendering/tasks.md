## 1. 基线和公共数据边界

- [ ] 1.1 在独立 worktree 确认基线、依赖及本地缓存写入位置，阅读 [设计第 1 节](design.md) 和四份规格。用 `MiniEngine/Application/Build.ps1 -Configuration Profile` 增量构建并前台运行默认 Bistro，记录实际 CPU、Indirect All、GPU Cull 的主视图、阴影、透明画面和现有 GPU 帧核验结果。不得覆盖主 worktree 的缓存。
- [ ] 1.2 在 `Model.h` 分开几何元数据与节点网格引用，在 `ModelLoader.*` 隔离 v14 读取，迁移原 `RegisterGeometry` 等价规则。用真实旧缓存检查重复节点共用几何、多个 Draw 范围和材质编号均保留。
- [ ] 1.3 按设计第 1、4 节修改 `RenderScene.*`、`SceneRenderer.*` 和上传交接，拆出 Indexed 专属缓冲、视图和自有 Draw 数组。核对加载器销毁后仍能绘制、失败可清理、每模型只上传一次。
- [ ] 1.4 在 `MeshPipeline.*`、`CpuRenderer.*`、`GpuDrivenRenderer.*` 将阶段规则和几何取数分开，保持 Indexed 原有 PSO、根绑定及 56 字节命令。核对三档画面和现有单帧核验仍通过，不需要 Meshlet 资源。

## 2. 双编码资产与加载

- [ ] 2.1 按设计第 2 节拆分 `MeshConvert.*`、`ModelConvert.cpp`、`BuildH3D.cpp`，在公共提取后分配逻辑几何编号。检查 glTF/GLB、H3D 和重复网格的引用，确认 Indexed 输出索引顺序、基址和深度流与基线一致。
- [ ] 2.2 实现 Meshlet 构建、局部顶点映射、三角形编码、包围球和透明保序分组，加入 Model 工程。对 Bistro 和真实多范围几何逐段还原，对比三角形及绕序、透明顺序、局部编号和球覆盖，检查 16/32 位输入。
- [ ] 2.3 按设计第 3 节实现 v15 公共头和两种专用描述区的独立读写、来源标识、临时替换及边界校验，连接 `ModelConverter/ModelAssimp.cpp` 与应用共用转换。核对 CNG 链接、头长 140、Meshlet 文件描述 44 字节和实际字节长度，验证转换器与应用互读。
- [ ] 2.4 在 `ModelLoader.*` 实现发现和配对、单份重建、`-rebuild 1`、无源回退和两份上传的移交。用实际缓存的隔离副本检查缺失、截断、错误类型、越界、来源错配、仅 v14 和仅新缓存，不交付混合或无效记录。
- [ ] 2.5 在 `Rendering` 增加 Meshlet 几何资源与 GPU 几何表，在 `Renderer.*` 预检并分配互不重叠的模型 SRV 区段。检查两个独立模型和重复实例的 bufferIndex、模型内偏移、48 字节结构及材质表起点。几何表空间不足时验证 Indexed 仍可运行。

## 3. Mesh Shader 直接绘制与切换

- [ ] 3.1 在 `Core/CommandContext.*`、`PipelineState.*`、`CommandSignature.*` 补齐设计第 6 节的能力检查、List6 生命周期、DispatchMesh、管线流和命令签名。确认旧设备可跳过初始化，旧命令签名不变，新间接参数步长为 12 字节。
- [ ] 3.2 在 `Rendering.vcxproj` 和对应工程筛选器单独注册 MS/CS 入口，按第 4、6 节实现字节解码、顶点变换和直接根绑定。编译全部使用中的深度、阴影、镂空和颜色变体，检查 DXIL 接口及调试层管线创建记录。
- [ ] 3.3 在 `RenderTypes.h`、`SceneRenderer.*` 建立后端与提交独立选择、就绪状态和生效日志。验证 Indexed 仍为默认，设备能力不足和单编码资产能选对实际后端，两种提交可用性不互相污染。
- [ ] 3.4 接入 `CpuRenderer` 的排序结果和 Meshlet Direct。按第 6 节处理相邻实例合并、二维分块与零项。核对直接 DispatchMesh 的单实例和多实例姿态、深度相等测试、第二套 UV、双面和阴影视口恢复。
- [ ] 3.5 接入透明及含蒙皮模型的 Meshlet 直接提交。检查交叠透明、关节动画、不同姿态、空直接子集和关闭预绘制的画面。单独使用 Meshlet 缓存时所有模型阶段不得发出 Indexed 绘制。

## 4. Meshlet GPU Driven

- [ ] 4.1 复用 `GpuDrivenRenderer` 的实例分组、压紧与视图调度。依设计第 7 节建立本后端独立组表、诊断映射、批次容量和固定段。核对同模型重复实例与不同模型局部 ID 重号，确认 Indexed 旧模板不读取新表。
- [ ] 4.2 实现 `ExpandMeshletsCS` 和分块 `BuildComputeArgsCS`。检查组内压紧后 slot 与 objectID 不同的实例，确认每组展开数量等于可见数乘 Meshlet 数，无重叠、空段或过期读取。
- [ ] 4.3 实现 `CullMeshletsCS`、`BinMeshletsCS`、`BuildMeshDispatchArgsCS`、波内压紧、屏障与状态转换。核对全量与剔除两档的计数、视图独立性、相切与缩放边界，验证全空后恢复。
- [ ] 4.4 完成 Meshlet 间接 MS 的资源查表、按 PSO 跨模型批次和 ExecuteIndirect。用真实实例重复布置使一批越过 65535 组，核对段起点、空段命令计数、末段余数、材质和三角形覆盖，调试层无资源状态错误。
- [ ] 4.5 按第 5 节接入全部六种组合。逐帧切换并开关深度预绘制，确认 GPU 候选与直接子集互斥完整，主颜色不读阴影视图结果，间接容量或能力不足时切回同后端 CPU。

## 5. 端到端验收与架构交付

- [ ] 5.1 在 `GpuDrivenDiagnostics.*` 接入第 8 节按需回读和独立参考。验证两种间接后端在正常帧、仅 SSAO 深度、恢复和 CPU 跳过时的结论，检查常规帧无可见性回读等待。
- [ ] 5.2 使用 Profile 真实 Bistro 默认机位和大网格穿越视锥边缘的机位，逐阶段比对主深度、阴影和后处理前颜色。确认至少一个机位的细剔除后三角形数严格减少且命令实际消费对应集合，未漏画。分别报告几何量和帧耗时。
- [ ] 5.3 在支持设备上核对两种几何、三种提交和两种光照的十二种组合，检查 95 灯、镂空、透明及实际回退日志。另以真实多模型和蒙皮场景验收跨缓冲合批与关节变形，标明无法执行的用例。
- [ ] 5.4 依 `AGENTS.md` 的耗时确认和性能分级要求开展对照。先检查无分析器 CSV、静态及临时显存，再对代表性组合采集 VS CPU Usage 和 Nsight GPU Trace。按时钟规则核对命令并在主 worktree 归档获准的性能结果。没有同频证据时不得宣称提速。
- [ ] 5.5 更新 `MiniEngine/Application/README.md`、模型转换工具说明，补充 `docs/adr/` 双后端决策并同步索引。逐项核对新旧规格适用范围，运行 `openspec validate add-mesh-shader-rendering --strict` 和 `git diff --check`，汇报已通过、未验证及限制，清理本次临时产物。
