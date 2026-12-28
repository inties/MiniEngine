#pragma once

#include "MeshletPipeline.h"

#include <string>
#include <vector>

class GraphicsContext;
class Scene;
struct RenderScene;
struct IndexedGeometryResources;

class CpuRenderer
{
public:
    bool Initialize(const RenderScene& data, const IndexedGeometryResources* indexed,
        const MeshletGeometryResources* meshlets, const std::vector<uint32_t>& meshletCullItems, std::wstring& error);
    void Prepare(const Scene& scene, const RenderScene& data, const RenderView& view,
        const FrameOptions& options, const std::vector<uint32_t>& directOnly);
    void Draw(GraphicsContext& context, const Scene& scene, const RenderScene& data,
        const RenderView& view, RenderPass pass) const;
    void Shutdown();
    static void ShutdownDeviceResources();

private:
    struct CpuItemPipelines
    {
        uint32_t depthWithPrepass = kInvalidPipeline;
        uint32_t depthWithoutPrepass = kInvalidPipeline;
        uint32_t shadow = kInvalidPipeline;
        uint32_t opaqueWrite = kInvalidPipeline;
        uint32_t opaqueEqual = kInvalidPipeline;
        uint32_t transparent = kInvalidPipeline;
        uint32_t transparentOrder = 0;
        bool cullMeshlets = false;
    };

    struct CpuDrawItem
    {
        uint32_t itemIndex, psoIndex;
        float distance;
    };

    void DrawMeshlets(GraphicsContext& context, const Scene& scene, const RenderScene& data,
        const RenderView& view, RenderPass pass) const;

    const IndexedGeometryResources* m_Indexed = nullptr;
    const MeshletGeometryResources* m_Meshlets = nullptr;
    MeshletPipeline m_MeshletPipeline;
    std::vector<CpuItemPipelines> m_Pipelines;
    std::array<std::vector<CpuDrawItem>, size_t(RenderPass::Count)> m_Draws;
};
