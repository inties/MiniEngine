# 0004 主视图共用分层点光列表

状态：已采纳 ｜ 日期：2026-12-23

**决策**　沿用 Scene 管理点光、Rendering 上传的分工。默认启用 Clustered Forward+，按相机视锥构建三维网格，不透明、镂空和透明片元按自身深度查表。
**原因**　同一屏幕块的远近表面需要不同候选，主深度也无法代表玻璃位置。
**影响**　关闭独立深度预绘制不再触发光照回退。场景灯数与单格暂存容量独立，局部超限时该格遍历全部点光。空区域也需建表。

关联：[原决策](0003-scene-point-lights.md) · [光照调度](../../MiniEngine/Rendering/SceneRenderer.cpp) · [建表](../../MiniEngine/Rendering/LightManager.cpp)
