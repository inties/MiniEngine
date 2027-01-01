#pragma once

#include "GpuSubmissionTypes.h"
#include "../Core/GpuBuffer.h"

#include <vector>

struct MeshletGeometryResources;
class MeshletPipeline;
struct RenderScene;

// Only verification may skip allocation. Regular rendering retains Core's creation contract.
class DiagnosticBuffer final : public ByteAddressBuffer
{
public:
    HRESULT TryCreate(const wchar_t* name, uint32_t count, uint32_t stride, D3D12_HEAP_TYPE heap);
};

struct DiagnosticResources
{
    struct BufferEntry
    {
        GpuBuffer* buffer = nullptr;
        D3D12_RESOURCE_STATES restoreState = D3D12_RESOURCE_STATE_GENERIC_READ;
        bool requiresTransition = false;
    };

    GeometryPipeline geometry = GeometryPipeline::Indexed;
    const MeshletGeometryResources* meshlets = nullptr;
    const MeshletPipeline* pipeline = nullptr;
    const std::vector<uint32_t>* itemIndices = nullptr;
    BufferEntry meshGroups;
    BufferEntry objects;
    BufferEntry groups;
    uint32_t objectCount = 0;
    uint32_t groupCount = 0;

    struct ViewBuffers
    {
        BufferEntry visibleInstances;
        BufferEntry objectIDs;
        BufferEntry instanceCounts;
    } views[kViewCount] = {};

    struct PassBuffers
    {
        BufferEntry drawItems;
        BufferEntry binRanges;
        BufferEntry templates;
        BufferEntry args;
        BufferEntry commandCounts;
        BufferEntry records;
        uint32_t templateCount = 0;
        const PipelineBatch* batches = nullptr;
        uint32_t batchCount = 0;
    } passes[kIndirectPasses.size()] = {};
};
