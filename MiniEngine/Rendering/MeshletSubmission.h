#pragma once

#include "GpuDrivenRenderer.h"
#include "GpuDrivenDiagnostics.h"
#include "MeshletPipeline.h"
#include "MeshDispatchLayout.h"
#include "../Core/CommandSignature.h"

class ComputeContext;

struct MeshletSubmission
{
    struct Instance { uint32_t transformIndex, materialIndex; };
    struct GroupInfo
    {
        uint32_t geometryIndex, meshletCount;
        std::array<uint32_t, kIndirectPasses.size()> dispatch;
    };
    struct Dispatch
    {
        uint32_t taskOffset, taskCapacity, reservedTasks;
        uint32_t x, y, z;
    };
    static_assert(sizeof(Dispatch) == MESH_COMMAND_BYTES && offsetof(Dispatch, taskOffset) == 0 &&
        offsetof(Dispatch, taskCapacity) == 4 && offsetof(Dispatch, reservedTasks) == MESH_RESERVED_OFFSET &&
        offsetof(Dispatch, x) == MESH_X_OFFSET && offsetof(Dispatch, y) == MESH_Y_OFFSET && offsetof(Dispatch, z) == 20);
    static_assert(sizeof(Instance) == 8 && offsetof(Instance, transformIndex) == 0 && offsetof(Instance, materialIndex) == 4);
    static_assert(sizeof(GroupInfo) == 20 && offsetof(GroupInfo, geometryIndex) == 0 &&
        offsetof(GroupInfo, meshletCount) == 4 && offsetof(GroupInfo, dispatch) == 8);

    explicit MeshletSubmission(const MeshletGeometryResources& resources) : geometry(resources)
    {
        pipeline.Initialize(true);
    }

    uint32_t ResolvePipeline(MeshPipelineKey key, uint32_t attributes, std::wstring& reason)
    {
        return pipeline.Resolve(key, attributes, reason);
    }
    GpuInitResult Initialize(const std::vector<InstanceGroupKey>& keys, const std::vector<InstanceGroup>& groups,
        std::vector<uint32_t>&& items, std::wstring& reason);
    static void ShutdownDeviceResources();

    void BeginCull(ComputeContext& context, GpuDrivenRenderer::View view, bool color, bool verify);
    void InsertCullBarriers(ComputeContext& context, GpuDrivenRenderer::View view, bool color, bool verify);
    void EndCull(ComputeContext& context, GpuDrivenRenderer::View view, bool color);
    void Draw(GraphicsContext& context, const GpuBuffer& visible, const CullConstants& constants,
        const RenderScene& data, const RenderView& view, RenderPass pass, bool verify);

    bool BeginVerification(bool needColor);
    void GetDiagnosticResources(GpuDrivenRenderer::DiagnosticResources& resources);
    void EndVerification();

    const MeshletGeometryResources& Geometry() const { return geometry; }
    const std::vector<uint32_t>& ItemIndices() const { return itemIndices; }
    uint32_t FindPipeline(MeshPipelineKey key, uint32_t attributes) const { return pipeline.Find(key, attributes); }

private:
    struct Pass
    {
        std::vector<PipelineBatch> batches;
        ByteAddressBuffer zero;
        IndirectArgsBuffer args;
        uint64_t capacity = 0;
        DiagnosticBuffer records;
    };

    const MeshletGeometryResources& geometry;
    MeshletPipeline pipeline;
    std::vector<uint32_t> itemIndices;
    ByteAddressBuffer groupTable;
    DiagnosticBuffer objectIDs[GpuDrivenRenderer::kViewCount];
    Pass passes[kIndirectPasses.size()];
    CommandSignature signature{2};
};
