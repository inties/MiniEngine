#pragma once

#include "GpuDrivenRenderer.h"
#include "../Core/GpuBuffer.h"

#include <cstdint>
#include <string>
#include <vector>

class GraphicsContext;
class Scene;

namespace Math
{
    class BaseCamera;
}

// Only verification may skip allocation. Regular rendering retains Core's creation contract.
class DiagnosticBuffer final : public ByteAddressBuffer
{
public:
    HRESULT TryCreate(const wchar_t* name, uint32_t count, uint32_t stride, D3D12_HEAP_TYPE heap);
};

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
        const GpuDrivenRenderer::DiagnosticResources& resources,
        bool includeShadowAndColor, DrawingMode mode);

    bool WaitAndVerify(
        uint64_t fenceValue,
        const Scene& scene,
        const RenderScene& data,
        const Math::BaseCamera& mainCamera,
        const Math::BaseCamera& shadowCamera,
        DrawingMode effectiveMode);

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
        DiagnosticBuffer args;
        DiagnosticBuffer commandCounts;
        uint32_t templateCount = 0;
        std::vector<PipelineBatch> batches;
        bool active = false;
    };

    void RecordMeshlets(GraphicsContext& context, bool all);
    std::wstring VerifyMeshlets(const Scene& scene, const RenderScene& data, const GpuObject* objects,
        const std::vector<Math::AffineTransform>& worlds, const Math::BaseCamera& camera, uint32_t view, DrawingMode mode, const InstanceGroup* ranges, const uint32_t* ids, const uint32_t* counts);

    MeshletSubmission* m_Mesh = nullptr;
    DiagnosticBuffer m_GroupInfo, m_Descriptors, m_Bounds;
    std::vector<uint32_t> m_Offsets;
    bool m_Recorded = false;
    bool m_IncludeShadowAndColor = false;
    uint32_t m_ObjectCount = 0;
    uint32_t m_GroupCount = 0;

    DiagnosticBuffer m_ObjectsReadback;
    DiagnosticBuffer m_GroupsReadback;
    ViewReadback m_ViewReadbacks[GpuDrivenRenderer::kViewCount];
    PassReadback m_PassReadbacks[kIndirectPasses.size()];
};
