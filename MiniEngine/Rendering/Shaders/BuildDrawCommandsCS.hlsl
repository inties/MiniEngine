#include "GpuScene.hlsli"

#define BuildDrawCommands_RootSig \
    "CBV(b0), " \
    "SRV(t0), " \
    "SRV(t1), " \
    "SRV(t2), " \
    "SRV(t3), " \
    "UAV(u0), " \
    "UAV(u1)"

cbuffer BuildConstants : register(b0)
{
    uint templateCount;
    uint dispatchBase;
    uint _pad0;
    uint _pad1;
};

StructuredBuffer<DrawItem> DrawItems        : register(t0);
StructuredBuffer<BinRange> BinRanges        : register(t1);
ByteAddressBuffer Templates                 : register(t2);
ByteAddressBuffer InstanceCounts            : register(t3);
RWByteAddressBuffer Args                    : register(u0);
RWByteAddressBuffer CommandCounts           : register(u1);

[RootSignature(BuildDrawCommands_RootSig)]
[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint templateIdx = dispatchBase + dispatchThreadID.x;
    if (templateIdx >= templateCount)
        return;

    DrawItem item = DrawItems[templateIdx];
    uint instances = InstanceCounts.Load(4u * item.groupID);
    if (instances == 0u)
        return;

    BinRange bin = BinRanges[item.batchID];
    uint local = WaveReserveOne(CommandCounts, item.batchID);
    uint dst = kIndirectCommandByteStride * (bin.firstCommand + local);
    uint src = kIndirectCommandByteStride * templateIdx;

    [unroll]
    for (uint word = 0u; word < kIndirectCommandWordCount; ++word)
    {
        uint value = (word == kIndirectCommandInstanceCountWord) ? instances : Templates.Load(src + 4u * word);
        Args.Store(dst + 4u * word, value);
    }
}
