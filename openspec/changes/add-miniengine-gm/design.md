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
                                       ├─ Camera
                                       └─ Display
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

SceneViewer 在场景和相机初始化完成后开启本机服务，Release 和 Profile 均可用。命名管道 `\\.\pipe\MiniEngine.GM.<PID>` 让不同实例自然分开，无需管理 TCP 端口。限定本机当前用户访问，尤其因为截图可写文件。退出时停止接收、解除管道等待并结束服务线程，再释放相机和显示资源。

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
  处理 GM 请求，camera.set 可直接写入 Camera
  FlyingFPSCamera::ApplyInput 根据当前姿态施加输入增量
  Camera::Update 更新本帧与上一帧矩阵
  后续场景更新与渲染
```

移除自由飞行控制器中的持久水平角、俯仰角及依赖它们的旧姿态设置逻辑。水平旋转绕世界上轴，俯仰绕相机右轴，保留原有俯仰范围、灵敏度、移动与惯性。零增量时保持原姿态。无需从 GM 反算并同步控制器角度，也不暂停输入或清空惯性。

由 SceneViewer 每帧调用一次 `Camera::Update()`，因为该函数会推进上一帧视图投影矩阵。GM 和自由飞行控制器只修改姿态。若仍有输入或惯性，视角会从新姿态继续运动。

### 4. 截图直接读取最终后台缓冲区

```text
场景颜色 + UI → PreparePresentSDR / PreparePresentHDR
              → 当前 g_DisplayPlane[g_CurrentBuffer]
              → 有请求时 ReadbackTexture
              → 恢复 PRESENT 状态 → 提交命令 → 交换链 Present
```

`screenshot` 仅登记本帧待完成的请求并继续渲染。两个显示分支都在最后一次绘制之后、切换到 PRESENT 状态之前复制当前后台缓冲区。此时还没有切换交换链索引。直接复用 `CommandContext::ReadbackTexture()`，它将源纹理切到 COPY_SOURCE 并返回每行的实际字节跨度。随后沿用现有的 PRESENT 转换。

截图帧等待复制完成，按行跨度读取当前 `R10G10B10A2_UNORM` 像素，将 RGB 分量量化为 8 位并保存为不透明 PNG。返回绝对路径与像素宽高。正常帧不分配读回资源，也不增加 GPU 等待。PNG 保存失败时返回错误。

截图保留已有 UI、缩放及调试放大效果。因为部分路径把 UI 与颜色处理合并在一次绘制中，分离 UI 需要额外改变渲染过程，本次保留原流程。

### 5. 文件与职责

| 拟修改位置（相对 MiniEngine） | 内容 |
|---|---|
| `Core/GM.h`、`Core/GM.cpp`、`Core/GMServer.cpp` | 注册表、帮助、主线程执行和管道通信 |
| `SceneViewer/SceneViewer.cpp` | 服务生命周期、相机命令注册和每帧更新 |
| `Core/CameraController.h/.cpp` | 自由飞行输入增量与姿态所有权调整 |
| `Core/Display.h/.cpp` | 截图请求、后台缓冲区读回与 PNG 保存 |
| `Core/Core.vcxproj`、仓库根 `vcpkg.json` | 纳入新源文件，建议通过 vcpkg 引入 nlohmann-json，避免 Core 反向引用 Model 私有的 json.hpp |
| `Tools/gm/gm.py`、`Tools/gm/requirements.txt` | 命令行客户端与 prompt_toolkit 依赖 |
| `SceneViewer/README.md` | 安装、调用示例与截图限制 |

## Risks / Trade-offs

- 截图帧同步读回和编码可能造成短暂停顿 → 仅在显式请求时执行，首版不引入后台截图任务系统。
- HDR 后台缓冲区保存显示编码值 → 直接量化为 PNG 不包含 HDR 到 SDR 的色调映射，普通查看器中的亮度和颜色可能与 HDR 屏幕不同。
- Camera 的更新时机改变 → 在真实 Bistro 场景验证静止视角、继续飞行和连续帧矩阵更新。共享控制器的其他调用者不在本次适配范围内。

## Migration Plan

随 SceneViewer 构建交付服务，独立安装 Python 客户端依赖。无需迁移场景或历史配置。回退时恢复原 SceneViewer 与 Core 构建即可，客户端没有常驻服务。
