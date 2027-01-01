#pragma once

#include "GpuSubmissionTypes.h"
#include "../Core/GpuBuffer.h"

#include <memory>
#include <string>
#include <vector>

class GraphicsContext;
class IndexedSubmission;
struct DiagnosticResources;
struct RenderScene;
struct IndexedGeometryResources;
struct SceneTransforms;
struct MeshletGeometryResources;
struct MeshletSubmission;

// Fixed-topology scene tables and per-view culling shared by both submission paths.
class GpuDrivenRenderer
{
public:
    GpuDrivenRenderer();
    ~GpuDrivenRenderer();

    GpuDrivenRenderer(const GpuDrivenRenderer&) = delete;
    GpuDrivenRenderer& operator=(const GpuDrivenRenderer&) = delete;

    static bool QuerySupport(std::wstring& reason);
    GpuInitResult Initialize(const RenderScene& data, const IndexedGeometryResources& geometry,
        const std::vector<uint32_t>& candidates, std::wstring& reason);
    GpuInitResult Initialize(const RenderScene& data, const MeshletGeometryResources& geometry,
        const std::vector<uint32_t>& candidates, std::wstring& reason);
    void Prepare(GraphicsContext& context, const RenderScene& data, const RenderView& view, const FrameOptions& options, bool verify);
    void Draw(GraphicsContext& context, const RenderScene& data, const RenderView& view, RenderPass pass, bool verify);
    void Shutdown();
    static void ShutdownDeviceResources();

    bool BeginVerification(const FrameOptions& options);
    DiagnosticResources GetDiagnosticResources();
    void EndVerification();

private:
    struct ViewBuffers
    {
        CullConstants constants = {};
        ByteAddressBuffer visibleInstances;
        ByteAddressBuffer instanceCounts;

        void Destroy()
        {
            visibleInstances.Destroy();
            instanceCounts.Destroy();
        }
    };

    bool CheckCandidates(const std::vector<uint32_t>& candidates, std::wstring& reason);
    GpuInitResult InitializeGroups(const RenderScene& data, const std::vector<uint32_t>& candidates, std::wstring& reason);
    void DispatchCull(GraphicsContext& gfxContext, uint32_t viewIndex, const Math::BaseCamera& camera,
        const SceneTransforms& transforms, bool needColor, bool verify);

    GeometryPipeline m_Geometry = GeometryPipeline::Indexed;
    std::unique_ptr<IndexedSubmission> m_Indexed;
    std::vector<uint32_t> m_ItemIndices;
    std::unique_ptr<MeshletSubmission> m_Mesh;
    bool m_Available = false;

    ByteAddressBuffer m_ObjectsBuffer;
    ByteAddressBuffer m_GroupsBuffer;
    uint32_t m_ObjectCount = 0;
    uint32_t m_GroupCount = 0;

    ViewBuffers m_Views[kViewCount];
};
