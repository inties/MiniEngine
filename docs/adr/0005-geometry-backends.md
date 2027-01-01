# 0005 几何后端与绘制提交独立选择

状态　已采纳 ｜ 日期　2026-12-27

**决策**　场景共享几何编号、材质与变换。Indexed 和 Meshlet 各自持有编码、缓冲与管线，均支持 CPU 直接绘制和 GPU 间接提交。

**原因**　两者的几何粒度和命令布局不同。沿用按管线分批的决策，可保留 Indexed 现有命令，并让 Meshlet 在实例剔除后继续剔除局部几何。

**影响**　双编码增加存储和显存占用。全场景统一选择后端。间接能力不足时保留后端，透明与蒙皮始终直接绘制。

关联：[0002 管线分批](0002-gpu-pipeline-batches.md) · [场景调度](../../MiniEngine/Rendering/SceneRenderer.cpp) · [Meshlet 提交](../../MiniEngine/Rendering/MeshletSubmission.cpp)
