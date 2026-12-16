## Purpose
开发者可以从统一的 MiniEngine 入口启动指定场景，继续使用已有的相机控制、性能采集和本机调试工具，独立模型示例仍然可用。

## ADDED Requirements

### Requirement: 正式入口与启动选择
主解决方案 SHALL 位于 MiniEngine/MiniEngine.slnx，生成 MiniEngine.exe。资源已准备时默认打开 Bistro，支持 `-scene` 和原有 `-model` 两种互斥输入。

#### Scenario: 默认启动
- **WHEN** 通过主工程或 Bistro 启动脚本以 Release 或 Profile 启动
- **THEN** 显示原 Bistro 初始视角并可自由飞行，性能面板和按选项开启的 CSV 可用

#### Scenario: 指定输入
- **WHEN** 单独指定场景文件或旧的单模型参数，并提供 eye、target 和 speed 参数
- **THEN** 分别加载指定场景或单实例场景，命令行覆盖初始视角与移动速度

#### Scenario: 启动参数冲突
- **WHEN** 同时提供两种输入
- **THEN** 明确报告冲突并停止启动

### Requirement: 应用生命周期与工具兼容
应用 SHALL 在场景可操作后才报告就绪，保持原有本机调试命令和独立模型示例可用。

#### Scenario: 相机与截图
- **WHEN** 等待就绪成功后设置视角、继续飞行并请求截图
- **THEN** 命令、键鼠和主视图使用同一相机，PNG 包含最终画面与已显示的面板

#### Scenario: 独立示例
- **WHEN** 单独构建并用原有模型输入运行 ModelViewer
- **THEN** 示例可独立查看模型，无需提供场景文件
