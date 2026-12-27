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
StructuredBuffer<BinRange> DepthOrShadowRanges : register(t6);
StructuredBuffer<BinRange> OpaqueRanges : register(t7);
ByteAddressBuffer Models[] : register(t0, space4);
RWStructuredBuffer<MeshletCandidate> Visible : register(u0);
RWByteAddressBuffer VisibleCount : register(u1);

RWStructuredBuffer<uint> DepthOrShadowIndices : register(u2);
RWByteAddressBuffer DepthOrShadowCounts : register(u3);
RWStructuredBuffer<uint> OpaqueIndices : register(u4);
RWByteAddressBuffer OpaqueCounts : register(u5);

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint i = dispatchBase + tid.x;
    if (i >= CandidateCount[0])
        return;

    MeshletCandidate pair = Candidates[i];
    GpuObject obj = Objects[pair.instanceID];
    GroupInfo group = GroupTable[obj.groupID];
    if (!forceAll)
    {
        GpuMeshletGeometry g = GeometryTable[group.geometryIndex];
        float4 bounds = asfloat(Models[NonUniformResourceIndex(g.bufferIndex)].Load4(g.meshletBoundsOffset + pair.meshletID * 16));
        if (!IntersectsMeshletSphere(bounds, Transforms[obj.transformIndex]))
            return;
    }
    uint rank = WavePrefixCountBits(true);
    uint count = WaveActiveCountBits(true);
    uint first = 0;
    if (WaveIsFirstLane())
        VisibleCount.InterlockedAdd(0, count, first);
    uint visibleIndex = WaveReadLaneFirst(first) + rank;
    Visible[visibleIndex] = pair;

    // Last active pass: depth only (0), depth + opaque (1), or shadow (2).
    uint bin = passIndex == 2 ? group.shadowBin : group.depthBin;
    if (bin != 0xffffffff)
    {
        uint slot = WaveReserveOne(DepthOrShadowCounts, bin);
        DepthOrShadowIndices[DepthOrShadowRanges[bin].firstCommand + slot] = visibleIndex;
    }
    if (passIndex == 1 && group.opaqueBin != 0xffffffff)
    {
        uint slot = WaveReserveOne(OpaqueCounts, group.opaqueBin);
        OpaqueIndices[OpaqueRanges[group.opaqueBin].firstCommand + slot] = visibleIndex;
    }
}
