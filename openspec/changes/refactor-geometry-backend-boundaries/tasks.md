## 1. 实现前的行为与性能基线

- [x] 1.1 对照 [设计](design.md) 和 `git status --short`、`git rev-parse HEAD` 确认实现起点。若晚于 `6a3ccc7d`，核对期间的渲染与上传改动，标明实际基线，避免重复迁移。确认基线只有 CPU 和 GPU Cull 两档，Meshlet 使用按管线合批的任务表。
- [x] 1.2 按 [应用说明](../../../MiniEngine/Application/README.md) 复用已有构建并执行 `.\MiniEngine\Application\Build.ps1 -Configuration Profile` 和 `.\MiniEngine\Application\LaunchBistro.ps1 -Configuration Profile`。在支持两种后端的设备上，通过 Renderer 下的 Geometry Pipeline 和 Drawing Mode 往返切换 Indexed、Meshlet 各自的 CPU、GPU Cull。记录调试输出中四组实际生效值、相机和画面，回退结果不能充当对应组合的基线。
- [x] 1.3 修改前按第 7 节同样的条件采集基线，保留基线二进制以便对异常组合复测。保留正常帧和单帧核验的独立证据，记录各路径阶段、命令与资源用量。性能采样和核验帧分开，先用短时 CSV 确认波动。预计十几分钟以上的测试先确认必要性，复用已有有效数据时逐项核对版本及条件。

## 2. 图形管线和直接绘制（分两次提交）

- [x] 2.1 按设计第 3 节同时调整 MeshPipeline 的 SelectPipeline、Indexed 两处 ResolvePSO、MeshletPipeline 的 Resolve 和 Find 以及调用者。公共键保留全属性，所有键在各自后端按原规则归并。检查纯深度、镂空、蒙皮、透明和普通颜色键，确保查找与创建一致，未产生额外 PSO 或拆批。
- [x] 2.2 将三处像素着色器变体选择合到 MeshPipeline。用具名路径取代 Meshlet 着色器的隐式编号，核对 Rendering.vcxproj 生成的 AS/MS 入口、切线与 UV1 组合和核验索引。刚性纯深度选择 RigidDepth，完成时只有一处公共像素着色器表，编译入口、字节码选择和专用 VS/MS 布局保持原样。
- [x] 2.3 新建 IndexedPipeline.h/.cpp 并同步登记 Rendering.vcxproj 与 .filters。迁入直接和间接图形根签名、顶点布局、顶点视图选择、绑定、PSO 创建和去重。检查两份缓存互相独立，原设备关闭入口在签名释放后清理缓存，两个 Renderer 不再维护 Indexed 图形 PSO 表。
- [x] 2.4 给 CpuRenderer 增加两种带类型的初始化入口，更新 SceneRenderer 的直接调用。把 Draw 中的索引绘制主体移至 DrawIndexed，与 DrawMeshlets 并列。检查两者共用 Prepare 和排序，保留各自球测试、等距透明顺序、骨骼和材质绑定，循环内无新增后端判断。Profile 增量构建后用同一 Bistro 机位对照两组 CPU 基线。

## 3. 实例数据和间接提交

- [x] 3.1 提取 GpuSubmissionTypes.h，迁移公共记录、阶段和视图映射、根绑定声明。将后端命令记录和偏移断言分别放入 IndirectDrawLayout.h 与 MeshDispatchLayout.h 的 C++ 区域。检查两个布局头仍可由 HLSL 使用，公共记录无 Indexed 命令字段，所有大小与偏移断言通过。
- [x] 3.2 将 InitCullBindings 移为公共自由函数，将公共绑定和 CreateStaticBuffer 的精确字节上传实现移到 Renderer 模块。替换公共表和 Meshlet 初始化的私有静态调用，保留失败处理。检查无 `friend struct MeshletSubmission`，公共槽位编号、复制规模与缓冲状态未变。
- [x] 3.3 在 GpuDrivenRenderer 初始化中按首次出现顺序产生唯一一份组键数组与对应范围，两种提交均只读消费。核对公共对象、组号、各阶段 PSO 和首对象偏移与原结果一致。仅 Meshlet 的分组方持有核验项映射，不经过提交模块，不为 Indexed 新增逐对象副本。
- [x] 3.4 新建并登记 IndexedSubmission.h/.cpp，迁入 Indexed 的模板打包、批次排序、每阶段资源、计算管线、命令签名、BuildCommands、Draw 和诊断条目填充。检查 GpuDrivenRenderer 不再依赖 Indexed 命令布局或拥有其阶段缓冲。剔除之后仍按原条件执行 Build，保留 56 字节命令、实例数偏移和计数缓冲。
- [x] 3.5 按设计第 2、4 节联调 SceneRenderer、GpuDrivenRenderer 和两个 Submission。移除 GPU 初始化的互斥指针和地址比较，保留两个直接后端先初始化、随后初始化间接能力的顺序。检查候选为空、能力不足、初始化错误及关闭路径，不得将 Unavailable 和 Error 混用。
- [x] 3.6 统一可见记录和命令容量的单位命名，保持 Indexed、Meshlet 记录分别为 4、8 字节。检查 Meshlet 组表、派发头、任务分别为 20、24、16 字节，阴影剔除不重置主颜色参数，分段和专属屏障位置不动。Profile 增量构建后核对 GPU Cull 的两条路径，Meshlet 没有独立 Build，Indexed 没有任务表。

## 4. 单帧核验依赖与生命周期

- [x] 4.1 新建并登记 GpuDiagnosticResources.h，迁出 DiagnosticBuffer 和借用数据声明。两个提交模块提供缓冲及恢复状态、数量和批次，Meshlet 额外提供只读几何、映射和管线查询。核查核验器不持有提交器指针，提交器头不包含 GpuDrivenRenderer.h 或 GpuDrivenDiagnostics.h，所有借用在比较结束前有效。
- [x] 4.2 在 SceneRenderer 的核验分支按原顺序安排 RecordCopies、Finish(true) 等待、提交方释放和 CPU 比较。替换 WaitAndVerify 后搜索所有等待和 EndVerification 调用点，核对成功、部分分配失败、回读失败均不会漏释放、提前释放或重复等待。普通帧无核验资源分配与新增等待。
- [x] 4.3 将 VerifyMeshlets 按设计第 5 节拆成文件内核验函数。保留独立 CPU 参考计算、首个差异和原统计，核对回读映射寿命覆盖所有访问。用两条 GPU 路径分别触发 Renderer/Verify GPU Frame，在标准错误或调试输出看到对应后端的 `[GPU Verify] PASS`，随后普通帧恢复原路径。

## 5. Meshlet 几何表越界修正

- [x] 5.1 使用 3.2 的精确上传函数替换几何表的原始指针重载，保留 40 字节步长及容量检查，确认 ModelLoader 和两种模型上传接口无变化。
- [x] 5.2 用实际 Bistro 缓存核对几何记录数与复制字节数，551 条时恰为 22,040 字节。确认实现按有效长度读取并通过 Profile 场景启动与核验。

## 6. 控制流与画面回归

- [x] 6.1 完成 Profile 增量构建，执行 `git diff --check`。检查工程登记、头文件依赖和各模块的实际调用者，确认两种提交互不引用，公共调度器不打包后端命令，核验器不调用提交器，旧根签名表、重复像素着色器表和废弃参数均已清理。
- [x] 6.2 按第 1.2 项在同一已加载场景往返切换四组路径。使用 `MiniEngine\Tools\gm\gm.cmd camera.get --json` 核对相机，以 screenshot 获取同条件画面。稳定姿态、曝光和时间抖动后与各自基线比较，重点检查镂空、透明重叠、深度和阴影。任何新增漏绘、重复绘制、材质或顺序差异均须定位。若 Bistro 未覆盖蒙皮或多种布局，使用已有真实资产补测或明确缺口。
- [x] 6.3 两个后端分别在 GPU Cull 下关闭再开启 Renderer/Separate Z Pass。日志应显示同一几何后端回退 CPU 再恢复 GPU Cull，切换首帧无重复或遗漏。CPU 帧触发核验应输出 SKIPPED。环境遮蔽调试只核验主深度，恢复颜色后核验主深度、颜色及阴影均通过。
- [x] 6.4 对照设计第 1、4 节检查普通帧捕获和 CPU 调用树。按主视图、阴影、颜色核对 CPU 收集次数、剔除、Indexed Build、批次数、命令签名、DispatchMesh、ExecuteIndirect、资源转换和同步位置。确认主视图没有重复剔除，未新增逐项分派、整表复制、热路径堆分配、GPU 阶段或等待。保留差异证据，不能仅据截图判断。

## 7. 同路径性能验收与交付

- [x] 7.1 基线与重构版均用 Profile，固定硬件、驱动、Bistro、相机、分辨率、光照、VSync 和后台负载，预热并核对实际生效路径。按照 [频率验证规则](../../../memory/gpu-clock-comparison.md) 分别记录核心及显存频率、温度、功耗和采样窗口。默认频率和同频结果分开报告，时钟不符或缺少有效覆盖时不做同频结论。
- [x] 7.2 对四种组合分别使用无分析器的 F9 CSV 重复采样，前后采用相同窗口和次数，排除切换、核验、抓帧及预热帧。按每次采样统计 cpu_ms、render_ms、有效 gpu_graphics_ms 的中位数和 frame_ms 的 P50、P95、P99。列出各次结果、同版重复波动和每条路径前后差值，不跨路径平均。
- [x] 7.3 按项目规则对代表性配置对同一进程同步采集 VS CPU Usage、Nsight GPU Trace 和引擎 CSV，复核调用开销、计时区间及第 6.4 项命令，异常路径单独定位。若同路径耗时或尾延迟反复恶化且超出同版本重复测量波动，暂停验收并回到首次变化的阶段。若采样或频率证据不足则标记未验证。流程一致且无可重复回退时，才能报告未观察到性能退化。
- [x] 7.4 按仓库归档规则在主工作树 `profile-result/YYYY-MM-DD-测试主题/` 保存必要原始数据和说明，仅 README 纳入 Git。记录版本、构建命令、路径、时钟、统计、差异与未覆盖条件，不归档构建产物。对照提案列明完成项与遗留项，不替代旧功能提案的验收。

## 验收记录

[同频对照和复测结果](../../../profile-result/2027-01-01-Geometry-Backend-Refactor/README.md) 对比 `6a3ccc7d` 与 `d5ac60c7`。四条路径在 Bistro 固定机位未观察到可重复的性能回退。核验帧独立于计时窗口。基线 PDB 已被增量构建覆盖，VS 只能跨版本比较进程和模块，函数调用树仅解析了重构版。切换首帧未逐像素证明一致，未覆盖全部蒙皮和属性变体。模型上传接口统一继续留在本次范围之外。
