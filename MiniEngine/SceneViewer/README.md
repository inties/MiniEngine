# SceneViewer

SceneViewer 是用于大型场景的独立查看器，默认加载 Bistro，始终使用自由飞行相机。
场景按原始尺度加载，不提供环绕相机。

主渲染沿用 ModelViewer：共用 Core、Model 和着色器，保留深度预通过、阴影、
PBR、天空盒、SSAO、TAA 和后处理。太阳阴影范围按当前场景包围球设置，
不再使用旧 Sponza 的固定坐标。ModelViewer 保持原样，后续查看器修改在此目录进行。

## 启动

在仓库根目录运行：

```powershell
.\MiniEngine\SceneViewer\LaunchBistro.ps1
```

启动脚本定位 Release x64 可执行文件、设置贴图工作目录，并加载
`Assets/Bistro/prepared/bistro.gltf`。第一次启动会生成同目录的 `.mini` 缓存。

| 操作 | 功能 |
| --- | --- |
| W / S | 前进 / 后退 |
| A / D | 左右平移 |
| Q / E | 下降 / 上升 |
| 鼠标 | 改变视线方向 |
| 左 Shift | 切换到慢速移动，再按恢复 |
| F8 | 显示／隐藏性能面板，隐藏后继续采集和记录 |
| F9 | 开始／停止 CSV 记录 |
| Esc | 退出 |

自由飞行不带碰撞检测。默认速度为每秒 5 个场景单位。
在可执行文件所在目录启动时，可以使用 `-speed 10` 调整速度，
`-eye x,y,z -target x,y,z` 指定起点和朝向，`-model <路径>` 指定另一份场景。
参数均为名称和值成对传入，坐标以逗号分隔。

## 性能面板

面板在 Release 和 Profile 构建中均可用，默认显示在右侧。CPU、GPU 和真实帧间隔
按帧采集，显示最近 512 帧的曲线，以及 CPU／GPU 的当前值、平均值、P95 和峰值。
CPU 与 GPU 当前值分别标注来源帧号；GPU 回读有延迟，统计窗口只包含已完成的查询。
RAM 与显存每 0.5 秒采样，历史曲线沿用最近一次采样值。

- CPU work：主线程一帧循环耗时减去交换链 `Present` 调用耗时，包含采集、UI 和
  指令提交开销，以及这些代码内部的等待，并非所有线程的 CPU 使用时间之和。
  Update 包含输入与更新；render/submit 包含场景、后处理、UI 和呈现准备。
- Frame：真实相邻帧起点的间隔，包含 Present 和消息处理；不使用 VSync 的固定模拟步长。
  退出时最后一帧没有下一帧起点，采用实测帧循环耗时。
- GPU gfx：图形队列从本帧第一个带计时标记的命令到呈现准备结束的 timestamp 区间，包含队列内空闲和等待。
  若启用异步计算，compute 区间单独显示，不能与 gfx 简单相加。
- RAM：进程工作集、私有提交量和进程生命周期内的工作集峰值。
- VRAM：当前渲染适配器上，本进程的 Local 用量／系统预算，以及 Non-local 用量。
  Local 在独立显卡上对应本地显存；这不是整张显卡所有进程的总占用。

GPU 查询采用 8 个帧槽，图形和计算队列各自使用时间戳频率与完成 fence。
每帧只读取已完成的查询；槽全部忙碌时跳过该帧 GPU 采样，曲线留空，
不会为了性能统计等待 GPU。窗口缩放、资源上传、正常退出等原有同步行为仍然保留。
空格只暂停旧的分阶段 Profiler，不暂停本面板和 CSV。

CSV 默认保存在仓库的 `tmp/sceneviewer-profile/`，每次记录创建独立文件。
按 F9 停止时会继续收齐已记录帧的 GPU 结果；正常退出也会保存末尾帧。
支持启动即记录：

```powershell
.\MiniEngine\SceneViewer\LaunchBistro.ps1 -RecordCsv
```

CSV 每行对应一个原始帧，包含帧号、运行时间、CPU／GPU 耗时、内存采样时间、
以字节计的内存／显存数据、有效性标记、渲染／显示分辨率与 VSync 状态。
GPU 状态为 `ready`、`skipped` 或 `pending`；缺失时间和查询失败的内存值留空，
不会填成 0。极端 GPU 延迟超过历史容量时会保存 `pending` 行，防止丢失 CPU 记录。
内存采样时间独立于帧时间，可据此识别重复使用的低频采样。
磁盘写入采用缓冲，异常终止可能丢失尚未刷盘的末尾记录。

直接启动程序时，`-profile-dir <绝对路径>` 指定 CSV 目录，
`-profile-csv 1` 开启启动即记录。默认相对目录基于可执行文件所在工作目录。

若需现有的分阶段计时树，构建 Profile / Windows，然后运行：

```powershell
.\MiniEngine\SceneViewer\LaunchBistro.ps1 -Configuration Profile
```

Backspace 打开调试菜单，启用 `Display Profiler`，再关闭菜单查看计时树。
Profile 保留编译优化和分阶段计时；Release 仍然移除 `ScopedTimer` 细分标记，
但本面板的整帧统计不受影响。

## GM 控制台

SceneViewer 初始化 GM 服务后，会自动打开一个独立的 GM 控制台，F5、双击 EXE 或脚本启动都一样。窗口等待本次启动的进程就绪后显示 `gm>`，可以直接输入命令；同时运行多个查看器时，各自的窗口默认连接各自的进程。查看器关闭时，自动打开的 GM 控制台会随之关闭；手动在外部终端启动的客户端不受影响。

自动打开窗口需要 PATH 上有 Python 3.9 或更新版本，并安装 `prompt_toolkit`。Python 客户端不是查看器启动的必要条件；直接启动程序时可传入 `-gm-console 0` 关闭自动弹窗（本机 GM 服务仍保持开启），手动启动客户端也仍然可用。

在仓库根目录安装交互依赖并启动查看器。先按下文构建对应配置。

```powershell
python -m pip install -r MiniEngine/Tools/gm/requirements.txt
.\MiniEngine\SceneViewer\LaunchBistro.ps1 -Configuration Release
```

如果你关闭了自动打开的窗口，可以在另一终端切到仓库根目录，手动启动 GM 控制台。

```powershell
.\MiniEngine\Tools\gm\gm.cmd
```

看到 `gm>` 提示符后，直接输入命令。若要运行下面的截图示例，且 `tmp/gm` 尚不存在，先在 PowerShell 中运行 `New-Item -ItemType Directory -Force tmp/gm`。

```text
gm> wait --timeout 60
gm> help camera.set
gm> camera.set --eye -20 3 10 --target 0 2 0
gm> camera.get --json
gm> screenshot "tmp/gm/frame 01.png"
```

有多个实例时，先输入 `list`，再为 `wait` 和场景命令添加 `--pid <PID>`。也可以在终端直接运行 `.\MiniEngine\Tools\gm\gm.cmd camera.get --json`，执行一次命令后退出。单次调用无需安装交互依赖。

输入 `help` 查看命令，上下方向键浏览本次会话历史，Tab 补全命令和参数。交互模式同样支持 `--json`。输入 `exit` 关闭终端会话，查看器会继续运行。

`camera.get` 返回世界坐标位置 `eye` 和单位前向量 `forward`。设置视角后可继续用键鼠飞行。截图包含最终后台缓冲区中已有的 UI，路径相对于客户端当前目录（自动窗口为 EXE 所在目录，手动启动则是终端所在目录），目标目录须已存在。命令在 PNG 写完后返回绝对路径和像素宽高。HDR 截图直接保存显示编码值，普通图片查看器中的亮度和颜色可能与 HDR 屏幕不同。

## 构建

使用 Visual Studio 打开 `SceneViewer.slnx`，构建 Release / Windows。
命令行构建运行：

```powershell
.\MiniEngine\SceneViewer\Build.ps1 [-Configuration Release|Profile|Debug]
```

脚本内部通过 vswhere 定位 MSBuild 并设置 `SolutionDir`，等价于在仓库根目录使用 MSBuild：

```powershell
$msbuild = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe'
$solutionDirectory = Join-Path (Get-Location) 'MiniEngine\SceneViewer\'
& $msbuild MiniEngine\SceneViewer\SceneViewer.vcxproj /p:Configuration=Release /p:Platform=x64 "/p:SolutionDir=$solutionDirectory" /m
```

产物位于 `MiniEngine/Build/x64/Release/Output/SceneViewer`。
Bistro 资源来源、转换方法及材质限制见 [资源说明](../../Assets/Bistro/README.md)。
