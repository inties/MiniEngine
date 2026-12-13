## Why

SceneViewer 可在启动时指定视角，但运行中调整相机依赖窗口输入。开发者和 Codex 需要从独立终端连接同一个运行实例，查询或设置视角并取得该实例实际提交的画面。

## What Changes

- 保留 Windows 窗口程序，在 SceneViewer 中提供本机 GM（运行时调试命令）服务。
- 提供一套命令行工具，支持交互输入、历史、补全、单次调用和 JSON 输出。
- 让 Camera 独立保存姿态，自由飞行控制器只施加输入增量。
- 将当前交换链后台缓冲区保存为 PNG，保留画面中已有的 UI。

## Capabilities

### New Capabilities

- `miniengine-gm` 覆盖实例选择、命令发现、相机控制和截图的端到端行为。

### Modified Capabilities

## Impact

涉及 MiniEngine/Core、SceneViewer 和新增的 Tools/gm 客户端。Python 3 与 prompt_toolkit 只用于客户端。引擎侧通过 Windows 命名管道接收 JSON。共享自由飞行控制器的姿态更新方式会改变，本次验收范围为 SceneViewer。
