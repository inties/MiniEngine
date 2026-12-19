#ifndef MINIENGINE_SCENE_DATA_HLSLI
#define MINIENGINE_SCENE_DATA_HLSLI

struct TransformData
{
    float4 world[4];
    float4 worldIT[3];
    float4 padding;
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
    uint3 reserved;
};

float4x4 WorldMatrix(TransformData transform)
{
    return transpose(float4x4(transform.world[0], transform.world[1], transform.world[2], transform.world[3]));
}

float3x3 NormalMatrix(TransformData transform)
{
    return transpose(float3x3(transform.worldIT[0].xyz, transform.worldIT[1].xyz, transform.worldIT[2].xyz));
}

#endif
