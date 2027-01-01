#define MESHLET_AS
#define AMPLIFIED
#define GPU_DRIVEN
#include "MeshletAccess.hlsli"
#include "CullConstants.hlsli"
#include "MeshletFrustum.hlsli"

ByteAddressBuffer Tasks : register(t1, space3);
groupshared MeshletPayload outputWork;
groupshared uint visibleCount;

[numthreads(MESH_AS_THREADS, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint4 task = Tasks.Load4(taskOffset + MESH_TASK_BYTES * group.x);
    uint slot = task.y;
    uint meshlet = task.z + lane;
    bool visible = false;
    if (meshlet < task.w)
    {
#ifdef VERIFY_MESHLETS
        RecordWork(task.x, uint2(slot, meshlet), true);
#endif
        TransformData transform = LoadTransform(LoadObject(slot).transformIndex);
        visible = IntersectsMeshletSphere(LoadBounds(task.x, meshlet), transform);
    }

    if (lane == 0)
    {
        outputWork.visibleSlot = slot;
        outputWork.geometry = task.x;
    }

    uint count;
    if (WaveGetLaneCount() >= MESH_AS_THREADS)
    {
        uint index = WavePrefixCountBits(visible);
        count = WaveActiveCountBits(visible);
        if (visible)
            outputWork.meshlets[index] = meshlet;
    }
    else
    {
        if (lane == 0)
            visibleCount = 0;
        GroupMemoryBarrierWithGroupSync();
        if (visible)
        {
            uint index;
            InterlockedAdd(visibleCount, 1, index);
            outputWork.meshlets[index] = meshlet;
        }
        GroupMemoryBarrierWithGroupSync();
        count = visibleCount;
    }
    DispatchMesh(count, 1, 1, outputWork);
}
