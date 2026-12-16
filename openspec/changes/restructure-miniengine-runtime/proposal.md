## Why

MiniEngine 已有 GameCore 主循环，但 SceneViewer 仍把应用入口、Bistro 配置、单个模型实例和全部场景绘制阶段写在一起。增加第二个模型就会牵动相机、阴影、动画和绘制提交，而替换 CPU 剔除又需要修改 Model。此次重构要让应用启动、场景内容和渲染实现可以独立演进。

## What Changes

- **BREAKING** 将 SceneViewer 迁至 Application，以 MiniEngine/MiniEngine.slnx 和 MiniEngine.exe 作为正式入口。Main 注册 EngineApp，GameCore 继续驱动主循环。同步构建、启动、采集工具与说明，保留 ModelViewer 示例、GM、截图和性能面板。
- 按 Application、Scene、Model、Rendering、Core 组织源码。新增 Scene 接管模型集合、场景层级、相机、方向光、环境配置和世界范围。启动时一次构建固定层级，运行期间更新姿态，退出时统一释放。
- EngineApp 发起整场加载，SceneLoader 读取节点式 .scene.json 并构建实例。ModelLoader 统一去重，在 Renderer 完成资源初始化后才交付共享模型。多个实例共享几何和材质，分别维护变换和动画。沿用 .mini 的读写、版本、内部节点和既有 GPU 布局。
- **BREAKING** 移除 Model 和 ModelInstance 接收 MeshSorter 的绘制入口，适配两个应用。分离动画求值、CPU 矩阵计算和 GPU 上传。Renderer 接管具体提交和资源操作，SceneRenderer 组织视图与阶段。每个视图统一收集所有实例。
- 对齐现有 GPU Driven 设计的单实例假设，明确未来场景级数据引用原资源。保留现有 CPU 绘制算法与容量上限。

## Capabilities

### New Capabilities

- `engine-application` — 正式开发入口、生命周期、应用工具及示例兼容。
- `static-scene` — 场景文件的读写、固定层级、模型共享与实例更新。
- `scene-rendering` — 模型与绘制解耦、每帧数据准备及多视图绘制。

### Modified Capabilities

无。现有 miniengine-gm 的就绪、命令、相机和截图契约保持有效。

## Impact

当前由 SceneViewer 加载一个模型并逐视图调用实例 Render。调整后由 EngineApp 加载 Scene，Scene 统一写入实例根变换并更新姿态，SceneRenderer 按视图遍历实例，Renderer 按实例处理网格并绘制，GameCore 完成通用后处理和呈现。旧程序路径和共享 C++ 调用点需要迁移，既有模型缓存无需重建。详见 [架构与数据边界](design.md) 和 [实施顺序](tasks.md)。

本次不引入动态装卸、ECS、反射、动画格式修复、GPU Driven 实现或全局几何内存池。
