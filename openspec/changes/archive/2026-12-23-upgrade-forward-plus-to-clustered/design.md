## Context

基线为 `codex/bistro-forward-plus@ebab624b`。当前 [SceneRenderer](../../../../MiniEngine/Rendering/SceneRenderer.cpp) 同时处理光照选择和几何选择，但两者的深度依赖不同。原 [ADR 0003](../../../../docs/adr/0003-scene-point-lights.md) 的场景与渲染分工继续有效，完整主深度、透明全量与定长列表的约束由本变更取代。动机见[提案](proposal.md)，外部行为见[验收要求](specs/forward-lighting/spec.md)。

| 环节 | 当前 | 本版 |
|---|---|---|
| 主视图 | 每帧上传世界空间点光，完成几何准备与深度阶段 | 保持顺序，帧首固定一次参数，光源容量随场景确定 |
| 光源剔除 | 主深度归约得到每个 16×16 块的一段范围，空深度直接退出 | 仍在 SSAO 前调度一次，按相机划分 XYZ，完全移除深度 SRV、归约和空深度退出 |
| 主颜色、天空、透明 | 主颜色读取块列表，天空之后强制透明全量 | 天空不变，三类模型表面共用网格与光照函数，透明仍由 CPU 排序 |
| 关闭独立深度 | 几何和光照均回退 | 只保留几何提交原有回退，光照继续使用 Cluster |

## Goals / Non-Goals

**目标**　单级三维网格每个有灯的主颜色帧构建一次，区分同一屏幕块的前后表面。每格按实际命中数紧凑写入，场景灯数与线程组暂存容量解耦。普通 Forward 继续提供可直接切换的画面对照。

**边界**　不保留第三种 Tiled 正式模式。无链表、逐格二次相交、粗网格、HZB、运行时自动选型或池自动扩容。不改模型缓存、场景格式、灯光布置、阴影、自发光、BRDF、GPU 几何剔除与透明排序。不加入 Wave 硬件依赖。

## Decisions

### 1. 每帧参数和网格寻址

由 `SceneRenderer` 在帧首读取现有调试菜单，同帧只生成一份配置，传给资源准备、剔除与主视图常量。`Renderer/Lighting Mode` 保留 `Forward` 和 `Forward+` 的名称与顺序，默认选中 `Forward+`（索引 1），全量 `Forward` 仅作为可选对照和异常回退。新增三个独立选项，日志在参数或生效状态变化时记录请求值、实际值、网格尺寸和线程数。

| Renderer 菜单项 | 可选值 | 初始对照 | 影响 |
|---|---|---|---|
| Cluster Tile Size | 16、32、64、128 像素 | 64 | XY 共用正方形边长 T，边缘裁到视口 |
| Cluster Z Slices | 8、16、24、32、48、64 | 32 | 深度层数 S，与场景总灯数无关 |
| Cluster Threads | 32、64、128、256 | 64 | 每格的线程数 G，独立于覆盖像素数和暂存量 |

初始值用于复测。按第 5 节在 Bistro 1080p、95 灯下选定默认值 T=128、S=64、G=32。`numthreads(G,1,1)` 需要编译期常量，四个着色器入口共用一个计算实现，初始化四个 PSO，菜单只切换 PSO。T、S 属于运行时常量，避免为全部 96 种组合编译着色器。

主视图使用实际渲染尺寸 W、H，`Nx=ceil(W/T)`，`Ny=ceil(H/T)`，`C=Nx·Ny·S`。调度 `Dispatch(Nx,Ny,S)`，每个线程组对应一个 Cluster。计算和像素着色器共用 `id=(z*Ny+y)*Nx+x`，X 最快。像素 XY 使用既有 `uint2(SV_Position.xy) / T`。投影时沿用当前视口抖动偏移约定，构造格子时扣除 `TopLeftXY`，像素查表不重复扣除。

[相机](../../../../MiniEngine/Core/Camera.cpp) 采用有限远平面的透视投影，前方视空间 Z 为负。取当帧 `n=GetNearClip()`、`f=GetFarClip()`，要求有限且 `0<n<f`。在 CPU 计算 `step=log2(f/n)/S` 及倒数，CS 与 PS 共用相同参数。公式中的 d 为沿相机前向的正距离，不能使用到相机的欧氏距离或直接使用 Reverse-Z 值。

```text
boundary(i) = n * exp2(i * step)                    // 0..S，首尾直接取 n、f
d           = SV_Position.w                         // Direct3D 像素阶段，当前透视投影下 clip.w = -view.z
z           = clamp(floor(log2(max(d,n)/n) / step), 0, S-1)
```

Direct3D 光栅化时对顶点的 `1/w` 做线性插值，再取倒数作为像素着色器输入的 `SV_Position.w`，所以这里直接使用该分量。参见 [Direct3D 功能规范第 16.3 节](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm)。

层区间左闭右开，最后一层包含 f。夹取在转无符号整数之前完成。使用片元自己的深度，因此玻璃前后的表面可以分别选层。小场景仍可能有空层，因为 [Scene](../../../../MiniEngine/Scene/Scene.cpp) 将远裁剪距离至少设为 1000。先保留稳定的相机范围和可调 S，避免为每帧最近、最远灯再做归约。

每组一次构造观察空间轴对齐包围盒（AABB）。取该块裁剪后的 XY 边界，沿用旧版一像素保守外扩。四个角各自投影到两层界面，在正深度坐标中求八角点的逐轴极值。对像素边界 p，`ndc=((p-TopLeftXY)/(W,H))*(2,-2)+(-1,1)`，角点为 `(ndc / ProjectionScale * d, d)`。灯心乘视图矩阵后反转 Z。求灯心至盒子最近点的平方距离，与 `(radius+epsilon)²` 比较，包含相切，初始 `epsilon=1e-5*max(1,farD,radius)`，用层界对照核验。AABB 比精确六面体多选部分灯，最终仍由共享单灯距离测试排除。该方案省去深度纹理依赖，无法跳过被遮挡的格子。

### 2. 数据与容量

[LightManager](../../../../MiniEngine/Rendering/LightManager.cpp) 继续持有资源。建议数据结构如下，命名可随工程风格调整，单位固定。

```cpp
struct ClusterOptions { uint32_t tileSize, slices, threads; };
struct ClusterGrid {
    ClusterOptions options;
    uint32_t nx, ny, indexCapacity;
    float nearZ, farZ, logStep, invLogStep;
};
struct ClusterHeader { uint32_t offset, count; };  // 8 字节，offset 单位为 uint 索引
constexpr uint32_t LocalCapacity = 256;
```

| 数据 | 布局与绑定 | 生命周期 |
|---|---|---|
| 点光 | 既有 32 B 的 `GpuPointLight`，CS t0、PS t14 | 场景初始化按实际数量 N 准备，零灯保留合法占位，逐颜色帧上传一次有效前缀 |
| 格头 | `ByteAddressBuffer`，每格两个 uint，CS u0、PS t16 | 至少 C 项，每次调度所有格都写头，包括空格 |
| 索引池 | `ByteAddressBuffer`，每项一个 uint，CS u1、PS t17 | 当前逻辑预算 K 项，帧间复用，只读取本帧有效区间 |
| 申请计数 | 单个 uint 的原始缓冲，CS u2 | 每次调度前清零，单位为索引，无逐帧 CPU 回读 |

`Renderer::Initialize` 早于场景加载，初始化先绑定合法占位。`SceneRenderer::Initialize` 取得 N 后替换 128 检查，按需准备点光资源并刷新 t14。`Renderer::UpdateGlobalDescriptors` 在建表前同步 t16、t17。利用 [Renderer.cpp](../../../../MiniEngine/Rendering/Renderer.cpp) 现有 t10…t17 表的末尾占位，不改变八项布局和材质索引基址。CS 根签名与 HLSL 一起改为 b0、一个 SRV、三个 UAV。PS 保留 b1 现有字段，在 `TileDim` 后依次追加 `uint TileCountY, SliceCount`（200、204）和 `float NearZ, InvLogStep`（208、212），校验 C++ 偏移、反射与 256 B 总尺寸。CS 常量另含视图矩阵、投影缩放、视口偏移、尺寸、层界参数、N 和 K。

初始池预算 `K=C*min(N,32)`，32 是全局平均预算。任一格都可申请到 256 项，前提是剩余空间足够。无固定槽位。1080p、64×64、32 层、95 灯为 16,320 格，逻辑格头 130,560 B，池 2,088,960 B，另加计数器。16×16、64 层时仅索引预算已达 63.75 MiB。报告分开列示实际有效项、预算与保留显存。

以 64 位计算维度、容量和字节数，检查 Dispatch 各维、设备视图限制、`GpuBuffer::Create` 的 32 位乘法、字节寻址及 `C*min(N,256) ≤ UINT32_MAX`，防止原子计数回绕。场景本体超硬件边界须明确失败。网格参数非法或容量不可寻址时跳过网格并记录，禁止使用残留资源。现有底层分配失败有断言，本版不承诺从设备丢失或驱动内存耗尽中恢复。

资源按需增长，缩小时复用实际分配并仍按当前 K 验界。切换 PSO 无须重建网格。确需扩大时在帧边界、录制使用该资源的命令前等待旧引用完成并成组更新描述符，允许该次调节短暂停顿，禁止稳态逐帧等待。沿用当前关停流程释放资源。

### 3. 单次遍历与紧凑写入

沿用原有组内原子计数，不引入全组前缀和或 Wave 变体。每个线程组暂存 `groupshared uint indices[256]`，共 1 KiB，另有共享的盒子、计数、起点和状态。线程组在整个调度中独占自己的格头。

1. 计数器转 UAV，`ClearUAV` 后执行 UAV 屏障。头和索引池转 UAV，保证上次写入可见并完成必要屏障。每组初始化包围盒与命中数，组同步。
2. 线程 i 依次测试 `j=i, i+G, … < N`。每盏灯每格最多测试一次。命中用 `InterlockedAdd(count,1,slot)`，只在 `slot<256` 时写共享数组，继续记录真实计数。循环结束全组同步。
3. 线程 0 处理空格、超限或分配。`count=0` 写 `{0,0}`。`count>256` 写本地超限标记，不申请池空间。其余执行一次 `InterlockedAdd(cursor,count,offset)`。仅当 `offset<=K` 且 `count<=K-offset` 时接受，区间完整落在池内才写正常头，否则写池不足标记。
4. 线程 0 发布共享起点和状态，全组无分歧同步。仅成功的组按 `i, i+G, … < count` 并行写 `indices[i]` 到全局第 `offset+i` 项。头和索引池在 Dispatch 后一起切换到 PS 可读，在首次着色前完成转换。共享屏障不能替代资源屏障。
5. PS 读取 `Load2(8*id)`。正常头遍历 `count` 项，按 `4*(offset+i)` 字节读取灯索引。`count=0xffffffff` 表示局部暂存超限，`0xfffffffe` 表示池不足，起点均置零。先判断标记再进入循环，异常格直接使用现有 Forward 全灯循环，绝不叠加已暂存部分。用格头回读分别统计两类异常，不要求长期运行调试读回。

原子返回的旧值给出唯一连续起点。只要申请成功，列表间就没有空洞。首次池不足后计数器仍单调增长，其余正长度申请都失败，尾部可能留有不足以容纳首次失败请求的空间。`cursor` 表示请求量，实际使用量为成功头的计数之和。无需回滚、压实或跨线程组同步。不同帧的格子排列和格内灯顺序都可能变化，不作为对照依据。

### 4. 模块与调用边界

| 位置（相对 MiniEngine/Rendering） | 修改责任 |
|---|---|
| `SceneRenderer.cpp/.h` | 菜单和帧参数、上传、请求与生效状态。保留 `needColor` 和零灯跳过，删除 `PrepareLighting` 对 `separateZ` 的判断及透明前清零。阴影视图保持关闭 |
| `LightManager.h/.cpp`、`Renderer.cpp` | 以配置生成 `ClusterGrid`，替换固定 `GetTileDim/ResizeLightGrid` 路径。由同一份网格参数驱动资源检查、描述符、PSO 选择与 `FillLightGrid`，不向几何提交模块传入灯列表 |
| `RenderTypes.h`、`Shaders/ModelShaderInterface.hlsli`、`Shaders/LightGrid.hlsli` | 共用布局、坐标、标记与计数协议，移除 128 固定步长 |
| `Shaders/FillLightGridCS.hlsli`、原 `_16.hlsl` 入口、`Rendering.vcxproj` 及 `.filters` | 以按线程数命名的四个入口替换旧按块边长命名的入口，统一包围盒测试、局部暂存、全局写入及根签名 |
| `Shaders/DefaultPS.hlsl`、`Shaders/Lighting.hlsli` | 在网格生效时从当前片元传入正深度，统一模型颜色查表，保留 Forward、材质求值与透明预乘。CPU 与 GPU 变体使用同一代码 |
| `../Application/README.md`、`../../docs/adr/` | 实施后同步调试入口、溢出行为及新决策，按 ADR 索引互链 0003 并标明被取代的约束 |

### 5. 验收与参数选择

- **功能与画面**　从正式 Bistro 启动，固定姿态、分辨率、TAA 抖动、曝光和灯位，对照同构建 Forward。分别比较后处理前主颜色和透明完成后的 HDR，零灯逐位相同，有灯逐通道最多一档目标格式量化差，且须能归因于累加或舍入。单灯独立复算，检查室内外、门窗、玻璃前灯、镂空、天空、边缘残块、相机运动及层界。验证时同时核对绘制命令、Dispatch、PS 查表和深度资源绑定，防止全量路径掩盖错误。
- **精度**　在同一真实机位选择跨深度的 XY 块，记录近远片元的格号、灯集合和检查数量。以相同 T 和相同屏幕块合并各层候选作为诊断参照，证明分层确实排除无关灯。另与旧 Tiled 实测比较，不承诺换大 T 后所有视角都更精准。用独立 CPU 计算核对候选与有效片元球内灯覆盖，边界允许保守多选。抓帧和统计回读只在计时外进行。
- **限制验证**　用真实 Bistro 派生场景分散放置超过 256 盏灯，安排高编号灯照亮可定位表面。单格 256 项用一次边界回读确认。另用临时验证构建下调有效暂存阈值或 K，在原场景触发两种异常并对照画面，不要求构造 257 灯重叠的美术场景。验证后移除强制限制，正式容量固定 256。
- **参数测试**　调试菜单各档可达，至少逐轴覆盖全部值及最疏、最密交叉组合。先固定 64/32/64（T/S/G），逐轴扫描，再交叉复测入选组合。未测组合不宣称最优。相同 T、S 仅改变 G 时在无超限条件下比较排序后的集合。正常选型样本不得依赖局部全量回退。
- **性能与归档**　按 [AGENTS.md](../../../../AGENTS.md) 和[同频规则](../../../../memory/gpu-clock-comparison.md) 事先确认耗时长测。Profile、1080p、VSync 关、固定默认/室内/门窗视角，95 灯主测，0/1 灯对照，复核三种绘制方式及预绘制关闭后的实际 CPU 路径。先用无分析器 CSV，每配置三轮，预热至少 300 帧后每轮连续 600 有效帧。按帧号配对 `FillLightGrid + Render Color + Render Transparent`，包含清零与末尾转换。明确跳过才计零，缺样不得判优。逐轮取 P50 再取中位数，差值不超过两组轮间极差最大值时视为无法区分。整帧另列 GPU P50、帧间隔 P50/P95/P99 和 CPU 成本。与旧版同条件重测时，仅比较实际生效模式。VS CPU Usage 与 Nsight GPU Trace 分开采集，核心和显存时钟同步归档，分开报告同频和默认频率。主工作树 `profile-result/YYYY-MM-DD-测试主题/` 只提交各级 README，原始数据本地保留。

## Risks / Trade-offs

- **单级剔除成本** → 每帧最多 C×N 次球盒测试，空场景区域也会计算。1080p 初始配置、95 灯约 155 万次。大场景性能由实测决定，本版不引入粗网格。
- **密集场景与池耗尽** → 超过 256 的格子逐片元全量遍历。全局预算不足可能让多个格子回退，受调度次序影响，可能出现耗时波动。需分别审阅回退比例、有效索引与实际预算。
- **参数变化** → 过细划分增加空格和显存压力，过粗划分增加无关灯。相机裁剪范围很大时部分 Z 层利用率低。运行时调参允许用户复现这些取舍。
- **画面边界** → 浮点对数、TAA 偏移和近远裁剪变化都可能影响层界。以连续运动和独立候选核验定位，禁止通过改变灯半径、曝光或材质遮掩误差。

## Migration Plan

先保留旧提交作为独立性能基线，再接通新资源与建表，最后切换共享着色与调试菜单。旧版 `add-bistro-forward-plus` 完成后尚未归档，新旧规范共用 `forward-lighting`，归档时先落旧版主规格，再应用本次增量。运行时可切回 Forward。代码回滚需成组恢复资源、着色器、常量布局与工程入口，旧版对超过 128 灯的场景仍会拒绝初始化。
