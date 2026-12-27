#pragma once

#include "GpuDrivenRenderer.h"
#include "MeshletPipeline.h"
#include "../Core/CommandSignature.h"

// Meshlet-only outputs following the shared per-instance visibility pass.
struct MeshletSubmission
{
    struct GroupInfo
    {
        uint32_t geometryIndex;
        std::array<uint32_t, kIndirectPasses.size()> bins;
    };

    struct Segment { uint32_t bin, offset; };
    struct Pair { uint32_t instanceID, meshletID; };
    static_assert(sizeof(GroupInfo) == 16 && sizeof(Segment) == 8 && sizeof(Pair) == 8);

    struct View
    {
        ByteAddressBuffer candidates, candidateCount, visible, visibleCount;
        IndirectArgsBuffer computeArgs;
        ByteAddressBuffer computeCounts;
    };

    struct Pass
    {
        std::vector<PipelineBatch> batches;
        std::vector<Segment> segments;
        ByteAddressBuffer ranges, segmentTable, indices, binCounts, commandCounts;
        IndirectArgsBuffer args;
    };

    explicit MeshletSubmission(const MeshletGeometryResources& resources) : geometry(resources)
    {
        pipeline.Initialize(true);
    }

    GpuInitResult Initialize(std::vector<GroupInfo>& infos, const std::vector<InstanceGroup>& groups,
        std::wstring& reason);
    void Prepare(GraphicsContext& context, GpuDrivenRenderer& gpu, const RenderScene& scene,
        GpuDrivenRenderer::View view, bool needColor, CullConstants& constants);
    void Draw(GraphicsContext& context, const GpuBuffer& objects, const RenderScene& data,
        const RenderView& view, RenderPass pass);

    const MeshletGeometryResources& geometry;
    MeshletPipeline pipeline;
    std::vector<uint32_t> itemIndices;
    ByteAddressBuffer groupTable;
    View views[GpuDrivenRenderer::kViewCount];
    Pass passes[kIndirectPasses.size()];

private:
    struct Kernel
    {
        RootSignature root;
        ComputePSO pso;

        bool Initialize(const wchar_t* name, uint32_t inputCount, D3D12_SHADER_BYTECODE shader, bool models = false);
        void Bind(GraphicsContext& context, std::initializer_list<const GpuBuffer*> inputs,
            std::initializer_list<GpuBuffer*> outputs, uint32_t firstModel = UINT32_MAX);
    };

    Kernel expand, buildCompute, cull, buildMesh;
    CommandSignature signature{1};
};
