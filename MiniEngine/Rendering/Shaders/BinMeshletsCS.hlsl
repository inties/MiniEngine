#include "GpuScene.hlsli"
#include "MeshletData.hlsli"

cbuffer BinConstants : register(b0) { uint reserved, dispatchBase, forceAll, passIndex; }
StructuredBuffer<MeshletCandidate> Visible : register(t0);
StructuredBuffer<uint> VisibleCount : register(t1);
StructuredBuffer<GpuObject> Objects : register(t2);
StructuredBuffer<GroupInfo> GroupTable : register(t3);
StructuredBuffer<BinRange> BinRanges : register(t4);
RWStructuredBuffer<uint> BinnedIndices : register(u0);
RWByteAddressBuffer BinCounts : register(u1);

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint i = dispatchBase + tid.x;
    if (i >= VisibleCount[0])
        return;
    GroupInfo group = GroupTable[Objects[Visible[i].instanceID].groupID];
    uint bin = passIndex == 0 ? group.depthBin : (passIndex == 1 ? group.opaqueBin : group.shadowBin);
    if (bin == 0xffffffff)
        return;
    uint rank = WaveReserveOne(BinCounts, bin);
    BinnedIndices[BinRanges[bin].firstCommand + rank] = i;
}
