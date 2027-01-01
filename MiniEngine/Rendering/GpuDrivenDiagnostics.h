#pragma once

#include "GpuDiagnosticResources.h"

#include <cstdint>
#include <string>
#include <vector>

class GraphicsContext;
class Scene;

namespace Math
{
    class BaseCamera;
}

// Single-frame, stack-scoped diagnostic verifier for GPU-driven culling and indirect
// command generation. Owned strictly by the caller for one frame when explicitly
// triggered via Renderer/Verify GPU Frame; holds no cross-frame state.
class GpuDrivenFrameVerifier
{
public:
    GpuDrivenFrameVerifier() = default;
    ~GpuDrivenFrameVerifier() = default;

    GpuDrivenFrameVerifier(const GpuDrivenFrameVerifier&) = delete;
    GpuDrivenFrameVerifier& operator=(const GpuDrivenFrameVerifier&) = delete;

    static void LogCapacityFailure();
    static void LogSkippedCpuMode(DrawingMode requestedMode, const std::wstring& fallbackReason);

    void RecordCopies(
        GraphicsContext& gfxContext,
        const DiagnosticResources& resources,
        bool includeShadowAndColor);

    bool Verify(
        const Scene& scene,
        const RenderScene& data,
        const Math::BaseCamera& mainCamera,
        const Math::BaseCamera& shadowCamera);

private:
    struct ViewReadback
    {
        DiagnosticBuffer visibleIDs;
        DiagnosticBuffer instanceCounts;
        DiagnosticBuffer instances;
        bool active = false;
    };

    struct PassReadback
    {
        DiagnosticBuffer drawItems;
        DiagnosticBuffer binRanges;
        DiagnosticBuffer templates;
        DiagnosticBuffer records;
        size_t dispatchBytes = 0;
        DiagnosticBuffer args;
        DiagnosticBuffer commandCounts;
        uint32_t templateCount = 0;
        std::vector<PipelineBatch> batches;
        bool active = false;
    };

    void RecordMeshlets(GraphicsContext& context);
    std::wstring VerifyMeshlets(const Scene& scene, const RenderScene& data, const GpuObject* objects,
        const std::vector<Math::AffineTransform>& worlds, const Math::BaseCamera& camera, uint32_t view, const InstanceGroup* ranges, const uint32_t* ids, const uint32_t* counts);

    const std::vector<uint32_t>* m_ItemIndices = nullptr;
    const MeshletGeometryResources* m_Meshlets = nullptr;
    const MeshletPipeline* m_Pipeline = nullptr;
    GeometryPipeline m_Geometry = GeometryPipeline::Indexed;
    DiagnosticBuffer m_GroupInfo, m_Descriptors, m_Bounds;
    std::vector<uint32_t> m_Offsets;
    bool m_Recorded = false;
    bool m_IncludeShadowAndColor = false;
    uint32_t m_ObjectCount = 0;
    uint32_t m_GroupCount = 0;

    DiagnosticBuffer m_ObjectsReadback;
    DiagnosticBuffer m_GroupsReadback;
    ViewReadback m_ViewReadbacks[kViewCount];
    PassReadback m_PassReadbacks[kIndirectPasses.size()];
};
