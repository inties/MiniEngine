#pragma once

#include "GpuDrivenRenderer.h"
#include "GpuDrivenDiagnostics.h"
#include "MeshletPipeline.h"
#include "MeshDispatchLayout.h"
#include "../Core/CommandSignature.h"

struct MeshletSubmission
{
    struct Instance { uint32_t transformIndex, materialIndex; };
    struct GroupInfo
    {
        uint32_t geometryIndex, meshletCount, instancesPerSegment;
        std::array<uint32_t, kIndirectPasses.size()> first;
        std::array<uint32_t, kIndirectPasses.size()> dispatch{};
    };
    struct Command
    {
        uint32_t geometryIndex, visibleBase, firstMeshlet, width, validInstances;
        uint32_t x, y, z;
    };
    struct Dispatch
    {
        uint32_t taskOffset, taskCapacity, padding[2], reservedTasks;
        uint32_t x, y, z;
    };
    static_assert(sizeof(Dispatch) == MESH_COMMAND_BYTES && offsetof(Dispatch, taskOffset) == 0 &&
        offsetof(Dispatch, taskCapacity) == 4 && offsetof(Dispatch, reservedTasks) == MESH_VALID_OFFSET &&
        offsetof(Dispatch, x) == MESH_X_OFFSET && offsetof(Dispatch, y) == MESH_Y_OFFSET && offsetof(Dispatch, z) == 28);
    static_assert(sizeof(Instance) == 8 && offsetof(Instance, transformIndex) == 0 && offsetof(Instance, materialIndex) == 4);
    static_assert(sizeof(GroupInfo) == 36 && offsetof(GroupInfo, geometryIndex) == 0 &&
        offsetof(GroupInfo, meshletCount) == 4 && offsetof(GroupInfo, instancesPerSegment) == 8 &&
        offsetof(GroupInfo, first) == 12 && offsetof(GroupInfo, dispatch) == 24);
    static_assert(sizeof(Command) == MESH_COMMAND_BYTES && offsetof(Command, geometryIndex) == 0 &&
        offsetof(Command, visibleBase) == 4 && offsetof(Command, firstMeshlet) == 8 && offsetof(Command, width) == 12 &&
        offsetof(Command, validInstances) == MESH_VALID_OFFSET && offsetof(Command, x) == MESH_X_OFFSET &&
        offsetof(Command, y) == MESH_Y_OFFSET && offsetof(Command, z) == 28);

    struct Pass
    {
        std::vector<PipelineBatch> batches, dispatches;
        ByteAddressBuffer all, zero;
        IndirectArgsBuffer args;
        uint64_t capacity = 0;
        DiagnosticBuffer records;
    };

    explicit MeshletSubmission(const MeshletGeometryResources& resources) : geometry(resources)
    {
        pipeline.Initialize(true);
    }

    GpuInitResult Initialize(std::vector<GroupInfo>& infos, const std::vector<InstanceGroup>& groups,
        const std::vector<GpuObject>& objects, std::wstring& reason);
    bool BeginVerification(bool needColor, bool cull);
    void EndVerification();
    void Draw(GraphicsContext& context, const GpuBuffer& visible, const RenderScene& data,
        const RenderView& view, RenderPass pass, DrawingMode mode, bool verify);

    const MeshletGeometryResources& geometry;
    MeshletPipeline pipeline;
    std::vector<uint32_t> itemIndices;
    ByteAddressBuffer groupTable, allInstances;
    CullConstants constants[GpuDrivenRenderer::kViewCount] = {};
    DiagnosticBuffer objectIDs[GpuDrivenRenderer::kViewCount];
    Pass passes[kIndirectPasses.size()];
    CommandSignature signature{2};
};
