# 0002 GPU 剔除后由 CPU 按管线状态分批提交

状态：已采纳 ｜ 实现日期：2026-12-17（据提交 `a8006f5e` 补记）

**决策**　GPU 剔除网格实例并生成间接绘制命令。CPU 在每个绘制阶段按管线状态分批提交，着色器按索引读取材质表。

**原因**　间接命令不能切换管线状态。材质查表让同一管线下的不同材质共用批次，无需按材质拆分提交。

**影响**　CPU 仍需逐批切换管线。修改材质布局时，须保持 CPU 写入与着色器读取一致。

关联：[取代 0001](0001-gpu-driven-indirect-batches.md) · [0005 双后端适用范围](0005-geometry-backends.md) · [分批与提交](../../MiniEngine/Rendering/GpuDrivenRenderer.cpp) · [材质读取](../../MiniEngine/Rendering/Shaders/DefaultPS.hlsl)
