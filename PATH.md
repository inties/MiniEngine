# 项目路径地图

## 开发入口

- `MiniEngine/MiniEngine.slnx`：正式主解决方案，生成 `MiniEngine.exe`；构建、启动和场景文件说明见 [Application 说明](MiniEngine/Application/README.md)。
- `MiniEngine/ModelViewer/ModelViewer.slnx`：独立模型查看示例入口；基础用法见 [MiniEngine 说明](MiniEngine/readme.md)。

## 目录职责

| 路径 | 职责 |
| --- | --- |
| `MiniEngine/Application/` | 正式应用程序入口（`Main.cpp`、`EngineApp`）、构建与启动脚本、GM 命令、性能面板与截图导出。 |
| `MiniEngine/Scene/` | 静态场景运行时（`Scene`、`SceneNode`）与节点式 `.scene.json` 读写校验（`SceneLoader`）。 |
| `MiniEngine/Rendering/` | 场景级多视图调度（`SceneRenderer`）、单实例渲染器与排序提交（`Renderer`）及模型绘制专用着色器（`Shaders/`）。 |
| `MiniEngine/Model/` | 模型资产（`Model`、`ModelInstance`）、CPU 动画求值、统一去重加载（`ModelLoader`）以及 glTF / H3D 离线转换与旧 Sponza 兼容路径。 |
| `MiniEngine/Core/` | DirectX 12 基础设施、资源与命令管理、输入、相机、性能统计和基础着色器。 |
| `MiniEngine/GM/` | 本机命名管道 GM 服务与协议库。 |
| `MiniEngine/ModelViewer/` | 独立模型查看示例和共享环境贴图。Sponza 场景资源由本地提供。 |
| `MiniEngine/ModelConverter/`、`MiniEngine/Tools/` | 模型转换、GM 命令行工具、字体生成和项目模板等辅助工具。 |
| `MiniEngine/PropertySheets/` | MiniEngine 共用的 MSBuild 编译与着色器设置。 |
| `Packages/` | 由 NuGet 提供的本地依赖包；MiniEngine 项目包含对该目录的相对引用。 |
| `vcpkg/` | 共用的 MSBuild 依赖集成配置；仓库根目录的 `vcpkg.json` 定义依赖。 |
| `Assets/Scenes/` | 节点式 `.scene.json` 场景入口文件（默认场景为 `Bistro.scene.json`）。 |
| `Assets/Bistro/` | Bistro 场景的源资源、加载资源和转换工具；来源与转换约束见 [资源说明](Assets/Bistro/README.md)。 |
| `Tools/nsight-trace/` | MiniEngine 的 Nsight 性能与 GPU Trace 采集和报告工具。 |
| `memory/` | 项目长期规则和事实的完整记忆。 |
| `docs/` | 技术设计文档；`docs/adr/` 保存架构取舍、决策状态和取代关系。 |
| `tmp/`、`outputs/` | 临时工作资料与需保留的非客户端成果；存放规则见 `AGENTS.md`。 |

## 外部工具定位

- Visual Studio 安装定位：`C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe`；通过它查找 MSBuild，避免绑定具体编译器版本。
- vcpkg 工具：优先使用 `VCPKG_ROOT`，否则由构建配置定位 Visual Studio 安装目录下的 `VC\vcpkg\`；仓库内的 `vcpkg/` 仅存放集成配置。
- Windows SDK：`C:\Program Files (x86)\Windows Kits\10\`，由项目设置选择 SDK 和着色器编译工具。
- Nsight Graphics：本机安装于 `C:\Program Files\NVIDIA Corporation\Nsight Graphics 2026.3.1\`；`host/windows-desktop-nomad-x64/` 为帧捕获、GPU Trace 和回放命令行工具入口。
