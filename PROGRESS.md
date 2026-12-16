# 项目里程碑


- 2026-12-15｜运行时架构：已将正式入口迁移至 `MiniEngine/MiniEngine.slnx`（`MiniEngine.exe`），按 `Application`、`Scene`、`Model`、`Rendering`、`Core` 拆分职责；支持节点式 `.scene.json`（默认 `Assets/Scenes/Bistro.scene.json`）、固定层级、单缓存模型共享、CPU 姿态与 GPU 上传分离及多实例逐视图统一排序，保留 `.mini` 兼容、`ModelViewer`、GM、性能面板与截图。
- 2026-11-04｜性能观测：已实现 CPU、GPU、帧间隔、进程内存和显存统计面板及 CSV 记录，支持 Release 和 Profile 配置。
