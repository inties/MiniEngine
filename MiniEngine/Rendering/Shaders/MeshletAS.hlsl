#define MESHLET_AS
#define AMPLIFIED
#ifndef DIRECT_MESHLET_AS
#define GPU_DRIVEN
#endif
#include "../MeshDispatchLayout.h"
#include "MeshletAccess.hlsli"
#include "CullConstants.hlsli"
#include "MeshletFrustum.hlsli"

groupshared MeshletPayload outputPairs;
groupshared uint visibleCount;

[numthreads(MESH_AS_THREADS, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (lane == 0)
        visibleCount = 0;
    GroupMemoryBarrierWithGroupSync();

    uint j = group.x * MESH_AS_THREADS + lane;
#ifdef GPU_DRIVEN
    uint instance = visibleBase + group.y;
#else
    uint instance = transformIndex;
    uint meshletCount = min(MESH_SEGMENT_LIMIT, GeometryTable[geometryIndex].meshletCount - firstMeshlet);
#endif
    if (j < meshletCount)
    {
        uint2 pair = uint2(instance, firstMeshlet + j);
#ifdef VERIFY_MESHLETS
        RecordWork(pair, true);
#endif
        TransformData transform = LoadTransform(LoadObject(pair.x).transformIndex);
        if (IntersectsMeshletSphere(LoadBounds(pair.y), transform))
        {
            uint index;
            InterlockedAdd(visibleCount, 1, index);
            outputPairs.pairs[index] = pair;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    DispatchMesh(visibleCount, 1, 1, outputPairs);
}
