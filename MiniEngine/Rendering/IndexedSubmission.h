#pragma once

#include "GpuSubmissionTypes.h"
#include "../Core/GpuBuffer.h"

#include <vector>

class ComputeContext;
class GraphicsContext;
struct DiagnosticResources;
struct IndexedGeometryResources;
struct MeshPipelineKey;
struct RenderScene;

class IndexedSubmission
{
public:
    explicit IndexedSubmission(const IndexedGeometryResources& indexed) : m_Geometry(indexed) {}
    static constexpr uint32_t kVisibleStride = sizeof(uint32_t);

    static bool InitializeDeviceResources(std::wstring& reason);
    static void ShutdownDeviceResources();
    static uint32_t ResolvePipeline(const MeshPipelineKey& key);
    GpuInitResult Initialize(const std::vector<InstanceGroupKey>& keys,
        const std::vector<InstanceGroup>& groups, std::wstring& reason);

    void BeginCull(ComputeContext& compute);
    void BuildCommands(GraphicsContext& context, uint32_t viewIndex, bool needColor, const GpuBuffer& instanceCounts);
    void Draw(GraphicsContext& context, const RenderScene& data, const RenderView& view, RenderPass pass,
        const GpuBuffer& objects, const GpuBuffer& visibleInstances);
    void GetDiagnosticResources(DiagnosticResources& resources);

private:
    struct PassBuffers
    {
        ByteAddressBuffer drawItemsBuffer;
        ByteAddressBuffer binRangesBuffer;
        ByteAddressBuffer templatesBuffer;
        IndirectArgsBuffer argsBuffer;
        ByteAddressBuffer commandCountsBuffer;
        std::vector<PipelineBatch> batches;
        uint32_t templateCount = 0;
    };

    void DispatchBuild(GraphicsContext& context, RenderPass pass, const GpuBuffer& instanceCounts);
    const IndexedGeometryResources& m_Geometry;
    PassBuffers m_Passes[kIndirectPasses.size()];
};
