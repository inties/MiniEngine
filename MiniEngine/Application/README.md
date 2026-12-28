# MiniEngine Application

MiniEngine 正式应用程序位于 `MiniEngine/Application/`，主解决方案为 `MiniEngine/MiniEngine.slnx`，生成 `MiniEngine.exe`。程序由 `Main.cpp` 注册 `EngineApp`，通过 `GameCore` 驱动主循环，并按 `Application`、`Scene`、`Model`、`Rendering`、`Core` 划分运行时职责。

应用默认运行在 **CPU 逐视图视锥剔除与统一距离排序** 路径，同时支持在同一已加载场景中通过调试菜单切换至 **GPU 间接全绘制（`Indirect All`）** 与 **GPU 视锥剔除间接绘制（`GPU Cull`）**。应用启动时由 `SceneLoader` 加载场景，并把每个唯一模型的几何数据交给渲染模块上传。CPU 直接绘制和 GPU 间接绘制共享几何、材质和纹理。每帧姿态求值后，渲染模块用一次分配和一次缓冲拷贝上传场景节点变换。

## 构建

使用 Visual Studio 打开 `MiniEngine/MiniEngine.slnx`，选择 `Release / Windows`、`Profile / Windows` 或 `Debug / Windows` 构建。命令行构建可在仓库根目录运行：

```powershell
.\MiniEngine\Application\Build.ps1 [-Configuration Release|Profile|Debug]
```

脚本通过 `vswhere` 定位 MSBuild，并显式传入对应 `VcpkgConfiguration`，将产物输出到 `MiniEngine/Build/x64/<Configuration>/Output/MiniEngine/MiniEngine.exe`，同时从 `Assets/Textures/` 复制共享 IBL 贴图到输出目录下的 `Textures/`。

开发构建保留场景文件中的相对模型路径（如 `../Bistro/prepared/bistro.gltf`）。输出目录下的 `Assets/` 分两部分部署。

- `Scenes/` 由 `robocopy` 从当前工作副本的 `Assets/Scenes/` 增量复制 `*.scene.json`。
- `Bistro/` 是指向主仓库 `E:\repos\DirectX-Graphics-Samples\Assets\Bistro` 的目录联接（Junction）。首次使用时在主仓库根目录运行 `python Assets/Bistro/prepare.py`。各配置和工作副本共享模型、纹理及生成的缓存。主仓库移动后需更新 `MiniEngine.vcxproj` 的 `SharedAssetsDir`。

已有正确联接时构建会复用它。若输出目录的 `Assets/Bistro` 是旧的实体目录或指向其他位置，构建会停止，需先将该目录或联接移出输出目录再构建。通过联接修改或删除文件会直接影响主仓库。单独拷走可执行文件和联接无法在缺少主仓库资产的机器上运行。

## 启动与命令行参数

在仓库根目录运行 Bistro 场景（需先构建，以便资源部署到输出目录）：

```powershell
.\MiniEngine\Application\LaunchBistro.ps1 [-Configuration Release|Profile] [-RecordCsv]
```

`LaunchBistro.ps1` 定位对应配置的 `MiniEngine.exe`，设置可执行文件所在目录为工作目录，并以 `-scene Bistro.scene.json` 启动。直接启动 `MiniEngine.exe` 且不传 `-scene` 时，加载 `<exe目录>/Assets/Scenes/` 下按文件名排序的第一个 `.scene.json`；该目录没有场景则报错退出。

支持的命令行参数（名称与值成对传入，坐标以逗号分隔）：

- `-scene <路径>`：加载指定的节点式 `.scene.json` 场景文件；绝对路径直接使用，相对路径按 `<exe目录>/Assets/Scenes/` 解析。文件内相对路径按场景文件所在目录解析，不依赖当前工作目录。
- `-rebuild <0|1>`：强制重新执行源模型（`.gltf` / `.glb` / `.h3d`）到两份 v15 几何缓存的转换；同一模型在单次整场加载中最多重建一次。
- `-eye x,y,z`、`-target x,y,z`：覆盖场景或默认相机的初始位置与朝向。
- `-speed <数值>`：调整自由飞行速度（默认每秒 5 个场景单位）。
- `-profile-dir <路径>`、`-profile-csv <0|1>`：仅 Profile 和 Debug 生效，指定性能 CSV 目录（默认 `tmp/miniengine-profile/`）以及是否启动即记录。
- `-gm-console <0|1>`：控制初始化 GM 服务后是否自动打开独立的 GM 控制台窗口（默认 `1` 开启；传 `0` 关闭自动弹窗，本机 GM 服务仍保持开启）。

## 交互控制

| 操作 | 功能 |
| --- | --- |
| W / S | 前进 / 后退 |
| A / D | 左右平移 |
| Q / E | 下降 / 上升 |
| 鼠标 | 改变视线方向 |
| 左 Shift | 切换到慢速移动，再按恢复 |
| F8 | 显示／隐藏性能面板，隐藏后继续采集和记录 |
| F9 | 开始／停止 CSV 记录 |
| Backspace | 打开／关闭调试菜单（Profile 和 Debug 构建下可启用 `Display Profiler`） |
| Esc | 退出 |

自由飞行不带碰撞检测，相机、自由飞行控制器和 GM 绑定 `Scene` 持有的同一活动相机。

## 场景文件（`.scene.json`）

场景文件描述固定层级的节点数组、初始相机、方向光和环境配置（默认示例见 [Assets/Scenes/Bistro.scene.json](../../Assets/Scenes/Bistro.scene.json)）：

- `nodes`：每个节点包含唯一整数 `id`、可选 `name`、可选整数 `parent`（省略为根节点，允许子节点写在父节点之前）、可选 `model` 路径（省略为空分组节点）、`position`（3 元素数组）、`rotation`（`xyzw` 单位四元数）、正数统一缩放 `scale` 以及可选 `animation`（`clip` 从 0 开始，`loop` 默认为 `true`；省略时沿用循环播放全部动画的旧行为）。
- 节点可带一个 `pointLight`，例如 `"pointLight": {"color": [1, 1, 1], "intensity": 300, "range": 7.75}`。线性 RGB 默认白色，强度默认 1 cd，均须非负。半径以米为单位，必填且大于零，属性和打包结果须为有限浮点数，半径平方不能为零。灯位取节点世界原点，继承父链变换，半径和强度不随缩放改变。灯可和模型共用节点。渲染器按场景点光总数分配缓冲，零强度也计入，太阳不计入。超出缓冲寻址范围时初始化会报告所需容量并退出。
- `camera`：可选 `eye` 与 `target` 三维坐标。
- `sun`：可选方向光 `direction`（沿用着色器 `SunDirection` 约定）、`color` 与 `intensity`。
- `environment`：可选成对 `diffuse` / `specular` IBL 贴图路径及 `bias`；未指定贴图时沿用 `Textures/` 目录自动发现逻辑。
- 加载校验：重复节点 ID、缺失父节点、层级环、非法缩放／四元数、越界动画索引、缺失模型或环境贴图均会报告场景文件及对应节点或资源路径，清理已创建的临时资源并停止启动，不呈现残缺画面也不发布 GM 就绪。

## 绘制模式、缓存重建与 GPU 帧核验

按 `Backspace` 打开调试菜单。`Renderer` 分组中，几何后端、绘制模式和光照模式可独立切换。

- **`Renderer/Lighting Mode`** 默认为 `Forward+`，也可以切换到逐片元遍历全部点光的 `Forward`。两种模式共用点光数据和光照计算，均无点光阴影，可能出现隔墙受光。
  - `Forward+` 沿观察空间深度对屏幕块做对数分层。不透明、镂空、半透明片元按自身深度查找候选灯。关闭 `Separate Z Pass` 不会关闭分层光照。零灯和仅显示 SSAO 调试结果时跳过点光。
  - 网格固定使用 128×128 像素的屏幕块和 64 个深度层，每格由 32 个线程处理。扩大缓冲时可能短暂停顿。
  - 每格最多暂存 256 个索引，全局池按每格平均最多 32 项预留。单格命中超过 256 盏或池剩余空间不足时，该格遍历全场景点光。整张网格无法构建时当帧使用 `Forward`，条件恢复后自动重试。调试日志记录请求、生效模式、参数和网格尺寸。
- **`Renderer/Geometry Pipeline`** 默认使用 `Indexed`，通过顶点和索引缓冲绘制。`Meshlet` 将网格拆成小块，由 Mesh Shader 读取局部顶点与三角形并执行 `DispatchMesh`。需要 Mesh Shader Tier 1、Shader Model 6.5、Device2 和命令列表接口 6。只有全场景模型具备所选编码才能启用该后端，缺失时尝试另一后端，两者都不完整则启动失败。
- **`Renderer/Drawing Mode`** 有三档。调试输出记录请求值、生效值和回退原因。
  - `CPU` 为默认模式。CPU 分视图测试包围球并排序。Indexed 直接绘制索引，Meshlet 按排序后的对象逐个提交，单次最多覆盖 65,535 块，超出时按局部顺序分段。与 GPU Cull 相同的不透明和镂空候选由放大着色器（AS）按当前视图剔除小块，每组最多测试 32 块。透明物体和含蒙皮的整个模型直接启动网格着色器（MS）。
  - `Indirect All` 绘制全部间接候选。Indexed 仍执行压紧和命令生成。Meshlet 直接使用加载时生成的全量实例表和命令，不运行实例剔除、放大着色器（AS）或逐帧命令生成。
  - `GPU Cull` 先按视图剔除实例。Indexed 压紧可见编号并生成 56 字节索引命令。Meshlet 将可见实例的变换和材质写入各组预留区域，按管线状态分批执行固定的 32 字节命令，空段的调度高度为零。每个 AS 组对同一实例的最多 32 个小块测试包围球，只把通过的块交给 MS。主深度和不透明颜色共用实例表，各自运行 AS。太阳阴影使用独立的视图和实例表。
- **回退与混合绘制**。间接模式还需要 Resource Binding Tier 2 和 Wave 操作。Indexed 间接路径要求 x64 上 Shader Model 6.2 或 ARM64 上 6.0。关闭 `Separate Z Pass`、能力不足、没有间接候选或间接资源容量预检失败时，保留当前几何后端并切回 CPU。底层分配失败仍按原有 Core 行为处理。
  - 含蒙皮的模型整体走当前后端的直接路径。半透明表面始终由 CPU 跨模型从远到近排序，Meshlet 按原始三角形顺序绘制。
- **模型缓存**。同一模型的多个实例共用几何。应用按源文件主名发现 `.indexed.mini` 与 `.meshlet.mini` 两份 v15 缓存，分别验证格式和范围，按公共数据与来源标识配对。
  - 文件版本仍为 v15。Indexed 沿用编码 1，Meshlet 编码 2 将各块的顶点按局部顺序连续存储。旧 Meshlet 编码 1 无法直接使用。有 glTF、GLB 或 H3D 源时，缺失、损坏或过期的编码可单独重建。来源不匹配时重新核对两份。`-rebuild 1` 强制重建两份。保留原 `.mini`，开发部署使用目录联接时需留意实际写入位置。
  - 没有源文件时，加载日志会提示不兼容的编码和所需版本。只有旧 Meshlet 缓存时，需要重新取得源模型或匹配的有效缓存。可用单份有效编码及对应纹理。来源冲突时保留 Indexed，缺少新缓存时仍能读取 v14 `.mini` 作为 Indexed。工具输出的普通 v15 `.mini` 按文件头识别编码。移动缓存时保留纹理的相对路径，详见[模型转换说明](../ModelConverter/readme.md)。
- **`Renderer/Verify GPU Frame`** 只在触发的间接帧复制诊断数据并等待该帧栅栏。CPU 帧报告跳过，`SSAO::DebugDraw` 只核验主视图深度。结果输出到调试窗口和标准错误流，失败时报告首个差异。
  - 首先核对切换日志中的 `effective` 和菜单选项是否一致。核验结果为 `PASS`、`FAIL` 或 `SKIPPED`。Indexed 复核可见实例和各批次命令的 14 个字。Meshlet 核对每条命令的 8 个字、批次、几何、变换、材质，以及 AS 测试和 MS 消费的每个实例与小块组合。核验缓冲超限或分配失败会报告失败，不改变正常帧的绘制方式。
  - Meshlet 日志中，`slots` 和 `nonEmpty` 分别为固定命令槽数与非空数，`asGroups`、`candidates` 和 `msGroups` 分别为放大组数、测试块数和实际绘制块数。全量模式的前两项 AS 统计为零。按视图比较 `instanceTriangles` 和 `visibleTriangles` 可判断局部剔除节省的三角形数，深度与颜色不重复相加。

## 性能面板与 CSV 记录

性能分析使用 `Profile`，它与 `Release` 使用相同的编译优化，保留 CPU 调试符号、GPU 对象名称和 PIX 标记。`Release` 不生成应用调试符号，不采集性能数据，也不支持 CSV 记录。

性能面板在 `Profile` 和 `Debug` 构建中可用，默认显示在画面右侧，按帧采集 CPU work、GPU gfx、真实帧间隔、进程内存和显存使用量，并绘制最近 512 帧曲线。

- CSV 默认保存在仓库的 `tmp/miniengine-profile/`，文件名为 `MiniEngine-YYYYMMDD-HHMMSS-mmm-PID.csv`。
- 启动即记录可运行 `.\MiniEngine\Application\LaunchBistro.ps1 -Configuration Profile -RecordCsv`；运行期间可按 F9 启停，正常退出时自动刷出末尾待完成帧。
- 若需分阶段计时树，使用 `.\MiniEngine\Application\LaunchBistro.ps1 -Configuration Profile` 并在调试菜单开启 `Display Profiler`。

## GM 控制台

`MiniEngine.exe` 初始化 GM 服务后，会自动打开一个独立的 GM 控制台窗口，F5、双击 EXE 或脚本启动均一致。窗口等待本次启动的进程就绪后显示 `gm>`，可以直接输入命令；同时运行多个实例时，各自的窗口默认连接各自的进程。主程序关闭或异常退出时，自动打开的 GM 控制台会随之关闭；手动在外部终端启动的客户端不受影响。

自动打开窗口需要 PATH 上有 Python 3.9 或更新版本，并安装 `prompt_toolkit`。Python 客户端不是程序启动的必要条件；直接启动程序时可传入 `-gm-console 0` 关闭自动弹窗（本机 GM 服务仍保持开启），手动启动客户端也仍然可用。

```powershell
python -m pip install -r MiniEngine/Tools/gm/requirements.txt
.\MiniEngine\Application\LaunchBistro.ps1 -Configuration Release
```

如果关闭了自动打开的窗口，可以在另一终端切到仓库根目录手动启动或单次调用 GM 客户端：

```powershell
.\MiniEngine\Tools\gm\gm.cmd
.\MiniEngine\Tools\gm\gm.cmd wait --timeout 60
.\MiniEngine\Tools\gm\gm.cmd camera.get --json
.\MiniEngine\Tools\gm\gm.cmd camera.set --eye -20 3 10 --target 0 2 0
.\MiniEngine\Tools\gm\gm.cmd screenshot "tmp/gm/frame 01.png"
```

同时运行多个实例时，手动客户端可先执行 `list` 获取 PID，再通过 `--pid <PID>` 指定目标实例；未指定 `--pid` 且存在多个就绪实例时，场景命令会明确报告歧义。截图相对路径以客户端当前目录为准（自动窗口为 EXE 所在目录，手动启动为终端所在目录），目标目录须已存在。

## 资源容量与已知限制

以下限制沿用既有引擎实现，本次架构整理予以保留：

- **全局描述符堆上限**：全局纹理 SRV 堆上限 **4,096** 项，采样器堆上限 **2,048** 项；公共纹理（IBL、SSAO、阴影、灯光等）也占用额度，模型可用材质槽位受此共享上限约束。
- **层级与包围体约定**：模型内部 `GraphNode` 遍历栈固定上限为 **32** 层（外层 `SceneNode` 不受此 32 层栈限制）；场景节点仅支持正数统一缩放，不支持任意非均匀缩放或超出模型静态包围体的形变剔除。
- **全场景变换单次上传页上限（已知性能限制）**：正式场景每帧把 `T` 个节点变换合并为一次 `ReserveUploadMemory(128 * T)` 与单次 `CopyBufferRegion`。常规 **2 MiB** 上传页可容纳 **16,384** 个节点，超过时每帧使用临时大页。单份 Bistro 含 6,006 个节点。
- **GPU 间接绘制首版边界**：固定场景拓扑（节点可运动）；不透明与镂空几何在 GPU 模式下不保证严格全局距离顺序（半透明混合保持原有 CPU 距离排序）；不包含 HZB 遮挡剔除、LOD 或流式增删。
- **既有模型与缓存限制**：GLB 内嵌图片、非均匀动画关键帧、`STEP` / `CUBICSPLINE` 插值及形态目标权重（morph weights）的支持仍保持原样；缓存过期检查依据主源文件时间戳，外部依赖单独变化时需用 `-rebuild 1`。相同目录下不同扩展名的同名源模型仍共用缓存主名。
- **渲染着色策略**：阴影视图会独立收集或剔除并将阴影视野内实例写入阴影深度缓冲，但既有 `DefaultPS.hlsl`（含 `GPU_DRIVEN` 变体）主画面不采样太阳阴影贴图的着色策略保持不变。
