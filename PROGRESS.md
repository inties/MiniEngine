# 项目里程碑


- 2026-12-15｜运行时架构：已将正式入口迁移至 `MiniEngine/MiniEngine.slnx`（`MiniEngine.exe`），按 `Application`、`Scene`、`Model`、`Rendering`、`Core` 拆分职责；支持节点式 `.scene.json`（默认 `Assets/Scenes/Bistro.scene.json`）、固定层级、模型实例间的资源共享、CPU 姿态与 GPU 上传分离及多实例逐视图统一排序，保留 `.mini` 兼容、GM、性能面板与截图。
- 2026-12-18｜性能观测：Profile 与 Release 使用相同优化。Profile 和 Debug 保留 CPU、GPU 计时、性能面板、CSV 和 PIX 标记，Release 关闭性能采集和调试符号。
- 2026-12-27｜几何渲染　Indexed 与 Meshlet 共享场景、材质和光照，支持 CPU 直接绘制、GPU 剔除间接绘制和单帧核验。模型使用 v15 双编码缓存，并保留 v14 读取。
