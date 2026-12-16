---
name: repository-layout
description: 以 MiniEngine 为主要开发区域，构建依赖和 Bistro 资源仍从仓库根目录定位。
metadata:
  type: rule
---

# 项目根目录与开发范围

## 规则与事实

以 Git 仓库根目录作为项目根目录，主要在 `MiniEngine/` 开发。构建依赖和 `Assets/Bistro/` 沿用仓库根目录下的相对路径。

## Why

这是用户明确选择的开发范围。MiniEngine 的构建配置引用仓库根目录的 NuGet 包和 vcpkg 配置，正式应用 `MiniEngine/Application/` 也通过 `Assets/Scenes/` 和 `Assets/Bistro/` 引用仓库资源；保留结构可维持这些相对路径。

## How to apply

以仓库根目录解析项目路径，通过 `PATH.md` 定位开发入口和依赖。修改项目引用或资源路径前核对现有关系；仅在用户明确要求改变布局时进行拆分或迁移。
