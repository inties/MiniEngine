#include "SceneData.hlsli"
#include "GpuScene.hlsli"
#include "MeshletData.hlsli"
#include "CullConstants.hlsli"
#include "MeshletFrustum.hlsli"

StructuredBuffer<MeshletCandidate> Candidates : register(t0);
StructuredBuffer<uint> CandidateCount : register(t1);
StructuredBuffer<GpuObject> Objects : register(t2);
StructuredBuffer<GroupInfo> GroupTable : register(t3);
StructuredBuffer<TransformData> Transforms : register(t4);
StructuredBuffer<GpuMeshletGeometry> GeometryTable : register(t5);
ByteAddressBuffer Models[] : register(t0, space4);
RWStructuredBuffer<MeshletCandidate> Visible : register(u0);
RWByteAddressBuffer VisibleCount : register(u1);

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint i = dispatchBase + tid.x;
    if (i >= CandidateCount[0])
        return;

    MeshletCandidate pair = Candidates[i];
    if (!forceAll)
    {
        GpuObject obj = Objects[pair.instanceID];
        GpuMeshletGeometry g = GeometryTable[GroupTable[obj.groupID].geometryIndex];
        float4 bounds = asfloat(Models[NonUniformResourceIndex(g.bufferIndex)].Load4(g.meshletBoundsOffset + pair.meshletID * 16));
        if (!IntersectsMeshletSphere(bounds, Transforms[obj.transformIndex]))
            return;
    }
    uint rank = WavePrefixCountBits(true);
    uint count = WaveActiveCountBits(true);
    uint first = 0;
    if (WaveIsFirstLane())
        VisibleCount.InterlockedAdd(0, count, first);
    Visible[WaveReadLaneFirst(first) + rank] = pair;
}
