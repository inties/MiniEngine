#include "GpuScene.hlsli"
#include "MeshletData.hlsli"
#include "CullConstants.hlsli"

StructuredBuffer<GpuObject> Objects : register(t0);
StructuredBuffer<InstanceGroup> Groups : register(t1);
StructuredBuffer<uint> VisibleIDs : register(t2);
StructuredBuffer<uint> InstanceCounts : register(t3);
StructuredBuffer<GroupInfo> GroupTable : register(t4);
StructuredBuffer<GpuMeshletGeometry> GeometryTable : register(t5);
RWStructuredBuffer<MeshletCandidate> Candidates : register(u0);
RWByteAddressBuffer CandidateCount : register(u1);

groupshared uint first;

[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint slot = dispatchBase + group.x;
    uint g = Objects[slot].groupID;
    if (slot - Groups[g].firstObject >= InstanceCounts[g])
        return;

    uint objectID = VisibleIDs[slot];
    uint count = GeometryTable[GroupTable[g].geometryIndex].meshletCount;
    if (lane == 0)
        CandidateCount.InterlockedAdd(0, count, first);
    GroupMemoryBarrierWithGroupSync();
    for (uint i = lane; i < count; i += 64)
    {
        MeshletCandidate pair = {objectID, i};
        Candidates[first + i] = pair;
    }
}
