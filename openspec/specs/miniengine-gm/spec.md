# miniengine-gm Specification

## Purpose

MiniEngine GM 让开发者与本机自动化工具通过同一套终端命令连接正在运行的 SceneViewer，在无需重启场景的情况下查询和设置自由飞行视角，并保存当前显示画面。

## Requirements

### Requirement: 本机实例选择与就绪

系统 SHALL 仅允许本机当前用户连接，支持列出实例、按 PID 选择和等待场景就绪。

#### Scenario: 场景加载与就绪
- **WHEN** 在场景加载期间执行 `gm wait --pid <PID>`
- **THEN** 仅在该实例可执行场景命令后返回成功，等待超时返回失败

#### Scenario: 多实例选择
- **WHEN** 两个实例已就绪
- **THEN** `gm list` 列出两个 PID，未指定 PID 的相机命令报告歧义，指定 PID 后仅操作所选实例

#### Scenario: 单实例自动连接
- **WHEN** 仅一个实例就绪且调用者未指定 PID
- **THEN** 客户端自动连接该实例

### Requirement: 统一命令行

交互和单次调用 SHALL 支持同一套命令、参数、帮助与可选 JSON 输出。

#### Scenario: 连续交互与命令发现
- **WHEN** 用户启动 `gm` 并输入 `help` 和 `help camera.set`
- **THEN** 终端列出可用命令和指定命令的参数说明，支持历史回调、命令与参数补全，并可继续输入

#### Scenario: 两种入口同时可用
- **WHEN** 交互终端停在提示符，另一进程执行 `gm camera.get --json`
- **THEN** 单次调用返回与交互查询相同结构的 JSON 成功结果并以 0 退出，关闭终端后查看器继续运行

#### Scenario: 命令失败
- **WHEN** 单次调用带有未知命令或缺失参数并指定 `--json`
- **THEN** 返回含 `ok=false` 和错误说明的 JSON，进程退出码非零，同类错误在交互模式下允许继续输入

### Requirement: 自由飞行相机姿态

系统 SHALL 支持用世界坐标位置和目标点设置视角，并返回当前世界坐标位置和单位前向量。

#### Scenario: 静止时维持新视角
- **WHEN** 相机静止且无输入，执行 `gm camera.set --eye -20 3 10 --target 0 2 0` 后经过多帧再执行 `gm camera.get`
- **THEN** 位置仍为 (-20, 3, 10)，前向量与 (20, -1, -10) 同向且长度为 1，允许浮点舍入误差

#### Scenario: 继续自由飞行
- **WHEN** 设置视角后用户继续移动或转向
- **THEN** 相机从新姿态继续运动，保留原有惯性和俯仰限制，无需切换控制模式

### Requirement: 当前帧截图

系统 SHALL 将处理截图请求当帧的最终后台缓冲区保存成显示分辨率的 PNG，包含已绘制的 UI。

#### Scenario: 截图成功
- **WHEN** 性能面板可见，在终端执行 `gm screenshot "tmp/gm/frame 01.png"` 且目录存在并可写
- **THEN** 命令在文件写完后返回绝对路径和宽高，文件可立即从终端工作目录下的指定位置读取，画面包含性能面板

#### Scenario: 截图失败
- **WHEN** 指定的文件无法写入
- **THEN** 调用返回失败和原因，查看器继续渲染
