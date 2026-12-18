# MiniEngine Application

MiniEngine 正式应用程序位于 `MiniEngine/Application/`，主解决方案为 `MiniEngine/MiniEngine.slnx`，生成 `MiniEngine.exe`。程序由 `Main.cpp` 注册 `EngineApp`，通过 `GameCore` 驱动主循环，并按 `Application`、`Scene`、`Model`、`Rendering`、`Core` 划分运行时职责。

当前已实现的是**基于 CPU 逐视图视锥剔除与统一距离排序的多实例场景渲染**。应用启动时一次性配置 `ModelLoader` 并由 `SceneLoader` 加载整份 `.scene.json` 场景，所有实例在每帧完成一次 CPU 姿态求值与一次 GPU 变换上传，主视图和阴影视图各自对全场景实例统一收集与排序。`docs/gpu-driven-rendering.md` 中的 GPU Driven 剔除与间接绘制方案属于尚未实现的未来演进设计，不能等同于当前默认绘制路径。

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
- `-rebuild <0|1>`：强制重新执行源模型（`.gltf` / `.glb` / `.h3d`）到 `.mini` 的转换；同一模型在单次整场加载中最多重建一次。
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
- `camera`：可选 `eye` 与 `target` 三维坐标。
- `sun`：可选方向光 `direction`（沿用着色器 `SunDirection` 约定）、`color` 与 `intensity`。
- `environment`：可选成对 `diffuse` / `specular` IBL 贴图路径及 `bias`；未指定贴图时沿用 `Textures/` 目录自动发现逻辑。
- 加载校验：重复节点 ID、缺失父节点、层级环、非法缩放／四元数、越界动画索引、缺失模型或环境贴图均会报告场景文件及对应节点或资源路径，清理已创建的临时资源并停止启动，不呈现残缺画面也不发布 GM 就绪。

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

- **单视图排序容量**：`MeshSorter` 的 `SortKey.objectIdx` 为 16 位，单个视图排序器最多寻址 **65,536** 个收集对象（按全场景所有实例可见 Mesh 累计，而非 Draw 条数）。
- **全局描述符堆上限**：全局纹理 SRV 堆上限 **4,096** 项，采样器堆上限 **2,048** 项；公共纹理（IBL、SSAO、阴影、灯光等）也占用额度，模型可用材质槽位受此共享上限约束。
- **层级与包围体约定**：模型内部 `GraphNode` 遍历栈固定上限为 **32** 层（外层 `SceneNode` 不受此 32 层栈限制）；场景节点仅支持正数统一缩放，不支持任意非均匀缩放或超出模型静态包围体的形变剔除。
- **既有模型与缓存限制**：GLB 内嵌图片、非均匀动画关键帧、`STEP` / `CUBICSPLINE` 插值及形态目标权重（morph weights）的支持仍保持原样；`.mini` 缓存复用逻辑仅比对主源文件和缓存时间戳，不追踪外部纹理依赖变化或同名不同扩展名冲突。
- **渲染算法现状**：当前正式绘制路径为 CPU 逐视图剔除与排序提交；阴影视图会独立收集并将阴影视野内实例写入阴影深度缓冲，但既有 `DefaultPS.hlsl` 主画面不采样太阳阴影贴图的着色策略保持不变，`docs/gpu-driven-rendering.md` 中的 GPU Driven 间接绘制也尚未实现。
