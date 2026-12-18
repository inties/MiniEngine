# 项目里程碑


- 2026-12-15｜运行时架构：已将正式入口迁移至 `MiniEngine/MiniEngine.slnx`（`MiniEngine.exe`），按 `Application`、`Scene`、`Model`、`Rendering`、`Core` 拆分职责；支持节点式 `.scene.json`（默认 `Assets/Scenes/Bistro.scene.json`）、固定层级、单缓存模型共享、CPU 姿态与 GPU 上传分离及多实例逐视图统一排序，保留 `.mini` 兼容、GM、性能面板与截图。
- 2026-12-18｜性能观测：Profile 与 Release 使用相同优化。Profile 和 Debug 保留 CPU、GPU 计时、性能面板、CSV 和 PIX 标记，Release 关闭性能采集和调试符号。
