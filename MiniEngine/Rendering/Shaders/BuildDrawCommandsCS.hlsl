#include "GpuScene.hlsli"
#include "../IndirectDrawLayout.h"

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
    uint dst = INDIRECT_DRAW_BYTE_STRIDE * (bin.firstCommand + local);
    uint src = INDIRECT_DRAW_BYTE_STRIDE * templateIdx;

    [unroll]
    for (uint word = 0u; word < INDIRECT_DRAW_WORD_COUNT; ++word)
    {
        uint value = (word == INDIRECT_DRAW_INSTANCE_COUNT_WORD) ? instances : Templates.Load(src + 4u * word);
        Args.Store(dst + 4u * word, value);
    }
}
