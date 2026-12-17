#ifndef __GPU_SCENE_HLSLI__
#define __GPU_SCENE_HLSLI__

// Shared GPU-driven scene records. Byte layouts match C++ static_asserts in
// Model/ConstantBuffers.h and Rendering/GpuDrivenRenderer.h.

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

struct GpuMaterial
{
    float4 baseColorFactor;
    float3 emissiveFactor;
    float normalTextureScale;
    float2 metallicRoughnessFactor;
    uint flags;
    uint textureBase;
    uint samplerBase;
    uint reserved0;
    uint reserved1;
    uint reserved2;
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

static const uint kIndirectCommandWordCount = 14u;
static const uint kIndirectCommandByteStride = 56u;
static const uint kIndirectCommandInstanceCountWord = 10u;

// Transforms[T] uses the 256-byte MeshConstants layout (World at 0, WorldIT at 64).
// MiniEngine stores matrix columns in consecutive float4 slots.
void LoadObjectWorldColumns(
    ByteAddressBuffer transforms,
    uint transformIndex,
    out float4 col0,
    out float4 col1,
    out float4 col2,
    out float4 col3)
{
    uint baseOffset = transformIndex * 256u;
    col0 = asfloat(transforms.Load4(baseOffset));
    col1 = asfloat(transforms.Load4(baseOffset + 16u));
    col2 = asfloat(transforms.Load4(baseOffset + 32u));
    col3 = asfloat(transforms.Load4(baseOffset + 48u));
}

float4x4 LoadObjectWorldMatrix(ByteAddressBuffer transforms, uint transformIndex)
{
    float4 x, y, z, w;
    LoadObjectWorldColumns(transforms, transformIndex, x, y, z, w);
    return transpose(float4x4(x, y, z, w));
}

float3x3 LoadObjectWorldITMatrix(ByteAddressBuffer transforms, uint transformIndex)
{
    uint baseOffset = transformIndex * 256u;
    float3 x = asfloat(transforms.Load3(baseOffset + 64u));
    float3 y = asfloat(transforms.Load3(baseOffset + 80u));
    float3 z = asfloat(transforms.Load3(baseOffset + 96u));
    return transpose(float3x3(x, y, z));
}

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
