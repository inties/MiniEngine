#ifndef __GPU_SCENE_HLSLI__
#define __GPU_SCENE_HLSLI__

// Indirect submission records. Layouts match GpuDrivenRenderer.h.

struct GpuObject
{
    float4 localSphere; // xyz = local center, w = local radius
    uint transformIndex;
    uint materialIndex;
    uint groupID;
    uint reserved;
};

struct InstanceGroup
{
    uint firstObject;
    uint objectCount;
};

struct DrawItem
{
    uint groupID;
    uint batchID;
};

struct BinRange
{
    uint firstCommand;
    uint capacity;
};

// Per-key Wave aggregation for equal-length (+1 per active lane) counter reservations.
// Callers must exclude out-of-bounds, culled, or empty-group threads before entering.
uint WaveReserveOne(RWByteAddressBuffer counterBuffer, uint key)
{
    uint slot = 0;
    bool pending = true;
    while (WaveActiveAnyTrue(pending))
    {
        if (pending)
        {
            uint chosen = WaveReadLaneFirst(key);
            if (key == chosen)
            {
                uint count = WaveActiveCountBits(true);
                uint rank = WavePrefixCountBits(true);
                uint base = 0;
                if (WaveIsFirstLane())
                    counterBuffer.InterlockedAdd(4u * chosen, count, base);
                slot = WaveReadLaneFirst(base) + rank;
                pending = false;
            }
        }
    }
    return slot;
}

#endif // __GPU_SCENE_HLSLI__
