#pragma once

#include "GpuDiagnosticResources.h"
#include "MeshletPipeline.h"
#include "MeshDispatchLayout.h"
#include "../Core/CommandSignature.h"

class ComputeContext;

struct MeshletSubmission
{
    static constexpr uint32_t kVisibleStride = sizeof(MeshletInstance);

    explicit MeshletSubmission(const MeshletGeometryResources& resources) : geometry(resources)
    {
        pipeline.Initialize(true);
    }

    uint32_t ResolvePipeline(MeshPipelineKey key, std::wstring& reason)
    {
        return pipeline.Resolve(key, reason);
    }
    GpuInitResult Initialize(const std::vector<InstanceGroupKey>& keys, const std::vector<InstanceGroup>& groups,
        std::wstring& reason);
    static void ShutdownDeviceResources();

    void BeginCull(ComputeContext& context, uint32_t view, bool color, bool verify);
    void InsertCullBarriers(ComputeContext& context, uint32_t view, bool color, bool verify);
    void EndCull(ComputeContext& context, uint32_t view, bool color);
    void Draw(GraphicsContext& context, const GpuBuffer& visible, const CullConstants& constants,
        const RenderScene& data, const RenderView& view, RenderPass pass, bool verify);

    bool BeginVerification(uint32_t objectCount, bool needColor);
    void GetDiagnosticResources(DiagnosticResources& resources);
    void EndVerification();

    const MeshletGeometryResources& Geometry() const { return geometry; }
    uint32_t FindPipeline(MeshPipelineKey key) const { return pipeline.Find(key); }

private:
    struct Pass
    {
        std::vector<PipelineBatch> batches;
        ByteAddressBuffer dispatchTemplate;
        IndirectArgsBuffer args;
        uint64_t verificationMeshletCapacity = 0;
        DiagnosticBuffer records;
    };

    const MeshletGeometryResources& geometry;
    MeshletPipeline pipeline;
    ByteAddressBuffer groupTable;
    DiagnosticBuffer objectIDs[kViewCount];
    Pass passes[kIndirectPasses.size()];
    CommandSignature signature{2};
};
