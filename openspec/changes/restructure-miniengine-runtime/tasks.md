## 1. 正式应用程序与工程入口

- [x] 1.1 使用已准备的 Bistro 建立原视角、阴影、性能面板和 GM 截图基线，确认 ModelViewer 独立启动。核对可用的第二模型、蒙皮动画和透明资源，缺失时明确列出未覆盖项。
- [x] 1.2 将 SceneViewer 迁至 Application，建立 MiniEngine.slnx、MiniEngine.vcxproj、Main 和 EngineApp。核对工程引用和启动项目，构建 Release、Profile x64 并确认输出 MiniEngine.exe。
- [x] 1.3 修正 Build.ps1、LaunchBistro.ps1、工作目录和资源复制路径，验证默认 Bistro 与原 -model 输入均能启动，GM、飞行、截图和 CSV 仍可用。

## 2. 渲染模块与模型系统解耦

- [x] 2.1 迁移 Renderer 与模型绘制专用着色器到 Rendering，同步 Model 工程编译项和调用方包含路径。重新生成主应用、ModelViewer 和涉及的转换工具，确认无旧生成头依赖并复查 H3D 共享堆引用。
- [x] 2.2 提取 SceneRenderer 管理视口、抖动、环境贴图、阴影相机与阶段调度。用固定视角对照 Bistro 基线，确认 EngineApp 不再直接发起具体绘制阶段。
- [x] 2.3 由 Model 提供变长网格遍历和只读数据访问，迁移剔除、距离计算和提交到 Renderer，适配两个应用。确认 Model 和 ModelInstance 不再引用 MeshSorter，主视图与阴影均保留。
- [x] 2.4 拆分动画求值、CPU 矩阵计算和实例上传。检查 CPU 接口无需 GraphicsContext，核对骨骼矩阵不再回读映射上传缓冲，用实际动画资产确认骨骼和根变换正确，帧捕获确认主视图与阴影复用变换上传。
- [x] 2.5 让 ModelLoader 通过一次绑定的同步函数调用 Renderer 完成资源初始化。验证两个入口均不传递临时材质数据，失败资源不入表，正式模型加载路径不依赖 Renderer 头文件。核对有效旧 .mini 前后哈希、缓冲布局和纹理绑定，验证强制重建仍走原转换路径，两个应用均能加载。

## 3. 固定场景与节点式文件

- [x] 3.1 实现 Scene、SceneNode 和固定实例表，按父先子后更新局部与世界变换。确认 Scene 是场景实例根变换的唯一写入方，移动分组并核对真实模型后代的位置、组外实例的独立性及 ModelViewer 独立缩放。
- [x] 3.2 将相机、方向光和环境配置归入 Scene，控制器及 GM 绑定同一活动相机。合并实例范围，验证远离首模型的实例进入视野后于主视图可见，且处于阴影视野内时写入阴影深度缓冲（维持既有 DefaultPS 不采样太阳阴影贴图的策略）。
- [x] 3.3 SceneRenderer 对主视图与阴影视图分别收集所有实例。核对 Renderer 不遍历 Scene、SceneRenderer 不解释网格布局或绑定材质描述符。用重叠透明模型交换观察方向并检查排序，验证主视野外但处于阴影视野内的物体仍会写入阴影深度缓冲（不改动既有 DefaultPS 主画面不采样太阳阴影贴图的策略）。
- [x] 3.4 实现 SceneLoader 的 JSON 读写、路径解析与引用校验。对真实场景做保存重读，从不同工作目录加载并比较初始配置。验证重复 ID、缺父、环、缺模型均有定位信息且不会进入就绪状态。
- [x] 3.5 将唯一的模型缓存置于 ModelLoader，SceneLoader 按节点请求并绑定独立实例。检查 EngineApp 只配置加载器并发起整场加载，SceneLoader 不维护第二份去重表。用两个等价路径和另一个不同模型验证只初始化两份静态资源，三个实例的变换与动画互不覆盖。
- [x] 3.6 新增 Assets/Scenes/Bistro.scene.json，切换默认启动及脚本到场景文件。验证 -scene、-model、参数冲突和视角覆盖行为，确认应用源码不再硬编码 Bistro 姿态。

## 4. 集成验收与迁移说明

- [x] 4.1 使用 Release、Profile 运行主程序及独立 ModelViewer，按现有 GM 规格核对就绪、多实例选择、相机、截图，检查 CSV 及固定视角画面与基线一致。
- [x] 4.2 使用 D3D12 调试层检查多模型绘制、失败退出和正常清理，确认无新增资源状态错误或 GPU 在用资源提前释放。
- [x] 4.3 同步 PATH.md、根目录和 Assets/Bistro 的 README、应用说明、引用旧路径的采集工具和 GPU Driven 设计，标明资源容量与已知限制。核对实际命令可启动新入口，文档区分已实现的 CPU 绘制与未来 GPU 方案。
