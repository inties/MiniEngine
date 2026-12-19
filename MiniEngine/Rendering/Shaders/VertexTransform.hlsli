#ifndef MINIENGINE_VERTEX_TRANSFORM_HLSLI
#define MINIENGINE_VERTEX_TRANSFORM_HLSLI

#include "ObjectAccess.hlsli"

cbuffer GlobalConstants : register(b1)
{
    float4x4 ViewProjMatrix;
    float4x4 SunShadowMatrix;
    float3 ViewerPos;
    float3 SunDirection;
    float3 SunIntensity;
    float _pad;
    float IBLRange;
    float IBLBias;
}

#ifdef ENABLE_SKINNING
struct Joint
{
    float4x4 PosMatrix;
    float4x3 NrmMatrix;
};

StructuredBuffer<Joint> Joints : register(t20);

float4 NormalizeWeights(float4 weights)
{
    return weights / dot(weights, 1);
}

float4x4 SkinPositionMatrix(uint4 indices, float4 weights)
{
    return Joints[indices.x].PosMatrix * weights.x + Joints[indices.y].PosMatrix * weights.y +
        Joints[indices.z].PosMatrix * weights.z + Joints[indices.w].PosMatrix * weights.w;
}

float4x3 SkinNormalMatrix(uint4 indices, float4 weights)
{
    return Joints[indices.x].NrmMatrix * weights.x + Joints[indices.y].NrmMatrix * weights.y +
        Joints[indices.z].NrmMatrix * weights.z + Joints[indices.w].NrmMatrix * weights.w;
}
#endif

float4 TransformPosition(TransformData transform, float4 position, out float3 worldPos)
{
    worldPos = mul(WorldMatrix(transform), position).xyz;
    return mul(ViewProjMatrix, float4(worldPos, 1.0));
}

#endif
