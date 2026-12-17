## 1. 间接绘制入口与命令协议

- [ ] 1.1 在 `Rendering/Renderer` 查询绑定层级、Wave 和实际 Shader Model 能力。在 `SceneRenderer` 接入 `Drawing Mode` 的请求值、实际路径和回退原因，按[设计第 9 节](design.md#schedule)确认程序初次运行仍走 CPU，禁用独立深度时不分配当帧间接工作。
- [ ] 1.2 在 `Rendering/GpuDrivenRenderer.h/.cpp` 建立[第 3 节](design.md#objects)的 GPU 记录及视图、阶段所有权，和 Model 共用同一份材质记录定义，在 Application 工程登记。用编译期大小和偏移断言检查所有共享记录，特别是 32 字节 Object、64 字节 Material、256 字节 Transform 和 56 字节命令。
- [x] 1.3 在 `Core/RootSignature` 和 `Renderer` 实现[第 8 节](design.md#bindless)的新图形签名和直接表标记，槽 6、7 按无界范围（`UINT_MAX`）与 HLSL `Textures[]` / `Samplers[]` 对齐。检查新签名只排除槽 6、7、8 的动态暂存位图及表尺寸累加，原生范围不变，旧图形签名和计算签名的动态表仍能解析和提交。
- [ ] 1.4 按[第 2 节](design.md#abi)创建四参数命令签名与模板打包函数。用实际 Mesh 的普通和深度视图解码 14 个 DWORD，核对两段地址的高低位、三个索引范围参数、零起始实例及字节 40 的占位，检查设备创建签名成功。

## 2. Bindless 与共享变换

- [x] 2.1 在 `InitializeModelResources` 从初始化参数和堆偏移生成 Model 持有的运行时材质记录，完善销毁。对实际纹理、缺省贴图和复用的采样器逐槽比较旧表句柄与新表基址加相对下标得到的句柄，检查公共区偏移只扣一次。
- [ ] 2.2 在 `SceneRenderer` 建立每实例节点区间，复用 `Renderer` 的 World 和 WorldIT 填充过程，正式场景改用一次 `ReserveUploadMemory(256*T)` 分配和一次区间拷贝（保留已知的 `T > 8,192` 超 2 MB 上传页限制）。检查同资产两实例的 CBV 地址、非零上传偏移和动画结果，在 CPU 模式抓帧确认没有旧逐模型重复上传。
- [x] 2.3 在 `Rendering/Shaders` 实现 `GpuScene.hlsli`、普通及镂空深度变体和颜色变体，注册到 Model 工程。用编译结果核对[第 8 节](design.md#bindless)的各组寄存器、材质插值限定、纹理与采样器的非一致索引、VS 的实例寻址及深度和颜色的位置计算。
- [x] 2.4 在 `Renderer` 共用旧管线的选择规则，按阶段生成并去重 GPU PSO。检查四种颜色 Shader 配对、镂空裁切、双面、阴影偏置及颜色等深测试，核对 CPU 和 ModelViewer 仍引用原管线。

## 3. 场景分组与阶段分批

- [ ] 3.1 按[第 3 节](design.md#objects)遍历实例和变长 Mesh。分配去重的材质区间、预存 CPU 候选，构造阶段 PSO 已解析的组键。用真实多模型场景验证相同局部编号不会串材质或跨模型合组，混合透明和含蒙皮模型不会进入 GPU 集合。
- [ ] 3.2 按 GroupID 拼接 Objects、Groups 并上传静态数据，检查每个对象的 transformIndex、materialIndex 和 groupID 均有效，全体组区间无交叠且覆盖 [0,N)，同一节点的多个 Mesh 可共用变换。
- [ ] 3.3 按[第 4 节](design.md#bins)将代表 Mesh 的每个 Draw 分别展开到三个阶段，排序并生成 DrawItems、Templates、BinRanges 和 CPU 批次。检查各阶段容量和等于模板数，增加兼容材质不增加批次，新增不兼容管线有独立区间。
- [ ] 3.4 按视图分配 ID 和实例计数缓冲，按阶段分配命令及批次计数。检查两视图不别名、所有字节范围可表示、零候选跳过分配，退出和重复初始化不引用已释放的几何或描述符。

## 4. GPU 命令生成与间接全绘制

- [ ] 4.1 在 Model 工程登记 `BuildDrawCommandsCS`，实现[第 5 节](design.md#cull)和[第 6 节](design.md#wave)的计算绑定及按 BatchID 聚合的 Wave 预留。核对同 Wave 多批、同批多 Wave 时每个非空模板恰好写一条命令，除 DWORD 10 外与模板相同。
- [ ] 4.2 实现按阶段清 CommandCounts、分段 Dispatch、资源屏障和 `Draw` 批循环。按[第 7 节](design.md#example)检查偏移单位，再用实际模型核对每次调用的 PSO、MaxCommandCount、参数起点和独立计数偏移，确认空批次不执行旧命令。
- [ ] 4.3 按[第 12 节](design.md#accept)先以全体 ID 和每组容量驱动同一个 Build，连通主深度与主颜色。抓取真实场景的间接命令和 VS 输入，确认同几何多实例能取到各自变换、材质，depth 与 opaque 选择不同 VBV。

## 5. GPU 实例剔除和复用

- [ ] 5.1 在 Model 工程登记 `CullInstancesCS`，按[第 5 节](design.md#cull)上传各视图矩阵及六平面，执行逐实例球测试。对照同姿态 CPU 判断，核对平移、非均匀缩放、相切和视图外对象的中心、半径及有符号距离。
- [ ] 5.2 实现单例直写及多成员按 GroupID 的 Wave 预留，按视图清 InstanceCounts 并写 VisibleIDs。核对仅首尾成员可见、跨 Wave 大组、同 Wave 多组、尾部不足 64、全满转空再恢复时各组的有效 ID 集合及数量。
- [ ] 5.3 以 `forceAll` 统一两种间接模式，移除 4.3 的临时全量输入。检查一次主 Cull 供深度与颜色两次 Build，阴影另一次 Cull 和 Build，主列表跨阴影保持有效。确认分段间不重清计数、首个消费者前已完成状态转换。

## 6. 多视图与 CPU 回退集成

- [ ] 6.1 按[第 10 节](design.md#api)在 Renderer 抽出共享的单球视锥测试 `IntersectMeshSphere` 与单网格 CPU 提交，GPU 模式只访问预存的 CPU 子集。检查所有透明跨模型进入同一排序器，含蒙皮模型只由 CPU 绘制，GPU 对象没有再被 CPU 全量测试或重复提交。
- [ ] 6.2 提取阴影阶段的目标准备与结束，使 GPU 和 CPU 共写一次清空的阴影图。用主相机外的投影物及混合回退模型单独检查阴影深度、偏置、裁剪区和最终读状态，复核独立查看器仍能完成原阴影流程。
- [ ] 6.3 按[第 9 节](design.md#schedule)完成 `SceneRenderer::Render` 的实际顺序、视图常量和描述符重绑。多次切换三档模式、SSAO 调试及独立深度，核对主深度、颜色、天空盒、透明和后处理，验证无 CPU Draw 时也有完整图形状态。
- [ ] 6.4 接入[第 10 节](design.md#api)的生命周期与异常退出路径。验证无支持对象、设备能力不足或管线前提不符时不提交间接命令，资产加载错误依旧可见，调试层无在途对象销毁或资源状态错误。

## 7. 源几何共享与实例化覆盖

- [ ] 7.1 按[第 11 节](design.md#assets)校正 `ModelConvert.cpp::CompileMesh` 的多范围三流偏移和绘制单位。用实际多 Primitive 同组模型检查各 Draw 的 baseVertex、startIndex、索引数量及深度与颜色顶点对应，确认不同材质仍可拆为不同 Mesh。
- [ ] 7.2 在 `ModelConvert.cpp` 的一次转换内缓存非蒙皮源 Mesh 记录范围，复制变长记录并替换节点索引，复用求界过程重算各引用的模型空间边界。重建后核对三段几何区间一致、节点变换独立、整体边界覆盖各引用，蒙皮仍走原转换。
- [ ] 7.3 先读取有效旧缓存，再以 `-rebuild 1` 重建并再次正常读取。对同一真实场景检查旧缓存未被强制替换，重建前后 CPU 画面一致，重复几何在新缓存下合组且每个非空索引范围只产生一条实例化命令。

## 8. 端到端验证与交付

- [ ] 8.1 新增独立模块 `Rendering/GpuDrivenDiagnostics.h/.cpp` 并在 `SceneRenderer` 接入 Backspace 调试菜单项 `Renderer/Verify GPU Frame`（不增命令行参数）。按[第 12 节](design.md#accept)以帧末局部对象录制回读拷贝并在 `Finish()` 后单点等待栅栏，复用 `IntersectMeshSphere` 构建 CPU 参考集合，比较两视图逐组 ID 集合、各批命令多重集合和全部字段，向 `Utility::Printf` 与 `stderr` 输出结构化统计摘要及首个错误详情。检查 `SSAO::DebugDraw` 裁剪分支、`CPU` 模式跳过分支，以及常规帧没有诊断遍历、回读、跨帧状态或等待。
- [ ] 8.2 构建 Debug、Release 和 Profile，运行部署目录的 Bistro 与真实补充模型，固定相机和时间对照三种模式。记录深度、阴影、颜色、透明覆盖、模式回退和调试层结果，缺失资产或设备造成的未测场景逐项列出。
- [ ] 8.3 为上传、CPU 收集和排序、各视图 Cull、各阶段 Build 及提交添加 ScopedTimer。用 Profile 同路线预热并比较面板与 CSV，分别列出对象、组、模板、可见实例、实际命令、间接调用和 PSO 切换，区分实际收益与未能归因的变化。
- [ ] 8.4 更新 `Application/README.md` 的模式、限制（含 `T > 8,192` 节点上传页退化）、重建和 `Renderer/Verify GPU Frame` 诊断核验方式。按说明从部署目录复现一次切换与回退，复核文档中默认模式和运行顺序与实际一致。
