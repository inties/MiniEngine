#pragma once

#define MESH_COMMAND_BYTES 24
#define MESH_TASK_BYTES 16
#define MESH_RESERVED_OFFSET 8
#define MESH_X_OFFSET 12
#define MESH_Y_OFFSET 16
#define MESH_SEGMENT_LIMIT 65535u
#define MESH_AS_THREADS 32u

#ifdef __cplusplus
#include "GpuSubmissionTypes.h"

struct MeshletInstance { uint32_t transformIndex, materialIndex; };
struct MeshletGroupInfo
{
    uint32_t geometryIndex, meshletCount;
    std::array<uint32_t, kIndirectPasses.size()> dispatch;
};
struct DispatchHeader
{
    uint32_t taskOffset, taskCapacity, reservedTasks;
    uint32_t x, y, z;
};
static_assert(sizeof(DispatchHeader) == MESH_COMMAND_BYTES && offsetof(DispatchHeader, taskOffset) == 0 &&
    offsetof(DispatchHeader, taskCapacity) == 4 && offsetof(DispatchHeader, reservedTasks) == MESH_RESERVED_OFFSET &&
    offsetof(DispatchHeader, x) == MESH_X_OFFSET && offsetof(DispatchHeader, y) == MESH_Y_OFFSET && offsetof(DispatchHeader, z) == 20);
static_assert(sizeof(MeshletInstance) == 8 && offsetof(MeshletInstance, transformIndex) == 0 && offsetof(MeshletInstance, materialIndex) == 4);
static_assert(sizeof(MeshletGroupInfo) == 20 && offsetof(MeshletGroupInfo, geometryIndex) == 0 &&
    offsetof(MeshletGroupInfo, meshletCount) == 4 && offsetof(MeshletGroupInfo, dispatch) == 8);

#endif
