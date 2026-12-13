## Context

SceneViewer 通过 `-eye` 和 `-target` 初始化自由飞行相机。运行期间，`FlyingFPSCamera` 从 Camera 读取位置，却用内部保存的水平角和俯仰角重建朝向。直接从外部设置 Camera 会在下一帧丢失朝向。

每帧的场景后处理和 UI 绘制分别写入场景颜色与覆盖层。随后 `Display::Present()` 根据显示模式选择 SDR 或 HDR 路径，完成显示处理并提交交换链。部分路径在同一个像素着色器里完成颜色处理和 UI 合成。

## Goals / Non-Goals

**Goals**

- 让开发者和 Codex 使用同一套命令，操作已运行的 SceneViewer。引擎保持 Windows GUI 程序，独立启动无需 Python。
- 用一条可验证的流程覆盖实例就绪、设置视角、查询视角、保存当前画面。

**Non-Goals**

首版不提供 MCP、远程网络控制、脚本执行、引擎参数编辑、性能采集或实例租约。不涉及 ModelViewer 适配、OrbitCamera 改造、隐藏 UI、中间纹理导出、预热、确定性渲染或图像比较。

## Decisions

### 1. 两种输入共用一个命令执行函数

```text
终端连续输入 → prompt_toolkit → 分词 ─┐
                                     ├→ execute(argv) → 结果格式化
单次进程调用 → sys.argv ──────────────┘        │
                                      GM Client
                                            │ UTF-8 JSON / Windows 命名管道
                                      C++ GM Server
                                            │ 主线程
                                      命令注册表
                                       ├─ CameraCommands → Camera
                                       └─ Screenshot
```

`MiniEngine/Tools/gm/gm.py` 是独立的 Python 3 进程。下文用 `gm` 简写 `python MiniEngine/Tools/gm/gm.py`，Windows 终端也可通过 `MiniEngine/Tools/gm/gm.cmd` 启动。Python 标准库处理参数、JSON 和文件路径，prompt_toolkit 提供连续输入、历史和 Tab 补全，省去自行实现终端编辑器的工作。它只在交互入口加载。引擎中不嵌入解释器。

无参数启动时，终端循环按 Windows 引号和反斜杠规则将一行拆成参数，调用同一个 execute。单次调用直接传入进程参数。两个入口共享实例选择、参数解析、请求、错误处理与输出。交互模式打印后继续读下一行，单次模式成功返回 0，失败返回非零。`--json` 仅改变客户端输出，两种入口均可用。

```powershell
gm list
gm wait --pid 18432
gm help camera.set
gm camera.set --eye -20 3 10 --target 0 2 0
gm camera.get --json
gm screenshot "tmp/gm/frame 01.png"
```

示例 PID 由 list 获得。相对路径以调用终端的工作目录为准，客户端在发送前转成绝对路径，避免受 SceneViewer 贴图工作目录影响。

### 2. 服务与命令定义

SceneViewer 在场景和相机初始化完成后启动 SceneGM，由 SceneGM 开启本机服务，Release 和 Profile 均可用。命名管道 `\\.\pipe\MiniEngine.GM.<PID>` 让不同实例自然分开，无需管理 TCP 端口。限定本机当前用户访问，尤其因为截图可写文件。退出时停止接收、解除管道等待并结束服务线程，再释放相机和显示资源。

- `list` 和 `wait` 由客户端完成。前者枚举实例并显示 PID，后者等待目标能响应帮助查询，超时报告失败。只有一个实例时自动选择，多个实例时要求显式传入 `--pid`。
- C++ 注册表保存命令名、参数名与类型、说明和执行函数。`help` 返回全部或指定命令的描述。客户端用这些描述解析引擎命令、提供帮助与补全，避免在 Python 再维护相机和截图的参数表。
- 每次请求独立连接，发送一行 UTF-8 JSON，读取一行最终响应后关闭。交互终端等候用户输入时不占用管道。首版串行服务一次请求，通信线程只交换消息，主线程在 SceneViewer 更新相机前取出请求并执行。主线程不等待终端输入。

以下为同一次查询的请求和响应。普通文本与 JSON 输出共用这次通信。

```json
{"command":"camera.get","args":{}}
{"ok":true,"result":{"eye":[0,2,5],"forward":[0,0,-1]}}
```

失败返回 `{"ok":false,"error":"..."}`。相机设置在姿态写入后确认，截图在 PNG 写入完成后确认。客户端参数错误和连接失败也沿用相同的输出规则。

### 3. 相机只保存一份姿态

`Camera` 保存位置和旋转。启动参数和 `camera.set` 使用相同的世界坐标约定，以 Y 轴为上方向。启动时通过 `SetEyeAtUp(eye, target, up)` 设置姿态。运行时先将眼点到目标点的方向归一化，再更新朝向和位置。`camera.get` 返回位置 eye 和单位前向量 forward。Camera 不保留原目标点的距离，恢复视角时可用 `target = eye + forward`。

```text
SceneViewer::Update
  SceneGM::Process 分发 GM 请求，camera.set 可直接写入 Camera
  FlyingFPSCamera::ApplyInput 根据当前姿态施加输入增量
  Camera::Update 更新本帧与上一帧矩阵
  后续场景更新与渲染
```

移除自由飞行控制器中的持久水平角、俯仰角及依赖它们的旧姿态设置逻辑。水平旋转绕世界上轴，俯仰绕相机右轴，保留原有俯仰范围、灵敏度、移动与惯性。零增量时保持原姿态。无需从 GM 反算并同步控制器角度，也不暂停输入或清空惯性。

由 SceneViewer 每帧调用一次 `Camera::Update()`，因为该函数会推进上一帧视图投影矩阵。GM 和自由飞行控制器只修改姿态。若仍有输入或惯性，视角会从新姿态继续运动。

### 4. 按功能组织命令

SceneViewer 只控制 GM 子系统的生命周期。场景就绪后调用 `SceneGM::Initialize(camera)`，每帧处理相机输入前调用 `SceneGM::Process()`，退出时调用 `SceneGM::Shutdown()`。主流程不枚举命令，也不绑定显示回调。

下图中的箭头表示左侧模块直接使用右侧接口。第 5 节另列运行时调用顺序。

```text
SceneViewer → SceneGM → GM::Registry、GM::Server
                     ├→ CameraCommands → Camera
                     └→ Screenshot → Display 的回调接口、ImageExport
```

SceneGM 持有注册表、服务和截图对象，显式列出启用的功能。它将注册表和相机引用交给 CameraCommands，将注册表交给 Screenshot。各功能自行注册命令、处理参数和回复。新增使用现有资源的功能只需在 SceneGM 增加初始化与必要的关闭调用，无需静态自动注册或统一功能基类。

CameraCommands 可在命令分发时直接操作相机。Screenshot 需要等到本帧画面完成，因此由它决定绑定哪些显示回调并负责解除绑定。SceneGM 无需了解 Present 时序。Display 只调用已绑定的函数，不引用 Screenshot 类型，也不接触 GM 请求、路径或回复。没有绑定回调时，SDR 和 HDR 均按原流程提交画面。

### 5. Present 前后的局部回调

两个显示分支共用 FinishPresent。Display 在主线程提供 `OnPresent` 和 `OnAfterPresent` 两个可选的回调槽，每个槽只容纳一个函数。Screenshot 初始化时绑定两个槽，关闭时清空。首版使用这两个局部回调，无需多播、订阅者列表、句柄或全局事件总线。

| 调用位置 | Display 提供的参数 | Screenshot 的工作 |
|---|---|---|
| `OnPresent`，SDR 或 HDR 最后一次绘制完成，后台缓冲区尚未切换到 PRESENT 状态 | 当前图形命令上下文和本帧后台缓冲区的借用引用 | 有请求时记录尺寸、格式和行跨度，调用 `ReadbackTexture` 录制复制命令 |
| `OnAfterPresent`，交换链 Present 返回后 | 本帧图形命令提交返回的 fence 值 | 有读回时等待该值，映射数据，调用 ImageExport 保存 PNG，解除映射后完成回复 |

```text
SceneViewer::Update → SceneGM::Process → Screenshot 保存路径与回复
PreparePresentSDR / PreparePresentHDR → FinishPresent
  OnPresent(context, backBuffer) → 录制复制
  切换到 PRESENT → context.Finish(false) → 返回 fence
Display::Present → 交换链 Present → OnAfterPresent(fence) → 等待复制、保存、回复
```

Display 负责资源最终状态与命令提交。两个 PreparePresent 分支将 FinishPresent 的返回值传回 Display::Present。前一个回调不得提交上下文或等待尚未提交的命令，也不跨回调保存后台缓冲区引用。交换链 Present 返回并不保证 GPU 复制已完成，因此后一个回调使用本次提交的 fence，不再通过已轮转的交换链索引查找画面。

### 6. 截图只保留一个请求

当前 GM 服务等待本次回复后才处理下一条命令。Screenshot 因此只保存一个可选请求，包含路径、`GM::Reply` 和本帧读回所需的数据。无请求时两个回调直接返回，不分配读回资源、不等待 GPU。移除 Display 中的请求队列、句柄分配、按句柄取消及多回调分发。

- 成功时按实际行跨度读取最终后台缓冲区，沿用 ImageExport 的 PNG 编码，保留 UI、缩放与调试放大效果。文件写完后返回绝对路径和宽高。
- 保存失败时返回原因。成功或失败均释放本次读回数据并清空请求，下一次截图独立执行。
- SceneGM 在功能初始化后启动服务。若启动失败，SceneGM 调用 Screenshot 的关闭函数，由 Screenshot 清空两个回调槽。退出时 SceneGM 先停止服务，在截图对象仍有效时通过回复取消回调清除待处理请求，再调用 Screenshot 的关闭函数解除回调，最后释放对象。取消不另发回复。录制与完成在同一次主线程 Present 内执行，读回资源保留至 GPU 复制结束。

### 7. 文件与职责

| 位置（相对 MiniEngine） | 本次架构调整 |
|---|---|
| `Core/Display.h`、`Core/Display.cpp` | 用两个局部回调替换截图专用 API 与状态，传递本帧提交的 fence |
| `SceneViewer/SceneViewer.cpp` | 持有 SceneGM，在启动、帧更新和退出阶段调用其生命周期接口 |
| `SceneViewer/GM/SceneGM.h/.cpp` | 持有注册表、服务和截图对象，显式装配 GM 功能并管理启停顺序 |
| `SceneViewer/SceneGMCommands.h/.cpp` → `SceneViewer/GM/CameraCommands.h/.cpp` | 截图逻辑拆出后只保留相机命令，沿用现有相机接口 |
| `SceneViewer/GM/Screenshot.h/.cpp` | 集中命令注册、Display 回调绑定与解除、单次请求、GPU 读回和回复 |
| `SceneViewer/SceneViewer.vcxproj` | 更新源文件与头文件清单 |

沿用 `SceneViewer/ImageExport.cpp` 的编码逻辑、`Core/Camera` 与自由飞行控制器的姿态更新方式、`GM/` 静态库和 `Tools/gm/` 客户端。移除截图功能时，修改范围集中在对应功能文件、SceneGM 的装配调用和工程清单。

## Risks / Trade-offs

- 截图帧同步读回和编码可能造成短暂停顿 → 仅在显式请求时执行，首版不引入后台截图任务系统。
- HDR 后台缓冲区保存显示编码值 → 直接量化为 PNG 不包含 HDR 到 SDR 的色调映射，普通查看器中的亮度和颜色可能与 HDR 屏幕不同。
- Camera 的更新时机改变 → 在真实 Bistro 场景验证静止视角、继续飞行和连续帧矩阵更新。共享控制器的其他调用者不在本次适配范围内。

## Migration Plan

随 SceneViewer 构建交付服务，独立安装 Python 客户端依赖。无需迁移场景或历史配置。回退时恢复原 SceneViewer 与 Core 构建即可，客户端没有常驻服务。
