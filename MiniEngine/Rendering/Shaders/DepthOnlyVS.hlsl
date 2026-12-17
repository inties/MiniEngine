//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author(s):  James Stanard
//

#include "Common.hlsli"

#ifdef GPU_DRIVEN
#include "GpuScene.hlsli"
#endif

#ifdef ENABLE_SKINNING
//#undef ENABLE_SKINNING
#endif

#ifdef GPU_DRIVEN
cbuffer DrawConstants : register(b0)
{
    uint visibleBase;
};

StructuredBuffer<GpuObject> Objects : register(t0, space2);
ByteAddressBuffer Transforms : register(t1, space2);
StructuredBuffer<uint> VisibleIDs : register(t2, space2);
#else
cbuffer MeshConstants : register(b0)
{
    float4x4 WorldMatrix;   // Object to world
    float3x3 WorldIT;       // Object normal to world normal
};
#endif

cbuffer GlobalConstants : register(b1)
{
    float4x4 ViewProjMatrix;
}

#ifdef ENABLE_SKINNING
struct Joint
{
    float4x4 PosMatrix;
    float4x3 NrmMatrix; // Inverse-transpose of PosMatrix
};

StructuredBuffer<Joint> Joints : register(t20);
#endif

struct VSInput
{
    float3 position : POSITION;
#ifdef ENABLE_ALPHATEST
    float2 uv0 : TEXCOORD0;
#endif
#ifdef ENABLE_SKINNING
    uint4 jointIndices : BLENDINDICES;
    float4 jointWeights : BLENDWEIGHT;
#endif
};

struct VSOutput
{
    float4 position : SV_POSITION;
#ifdef ENABLE_ALPHATEST
    float2 uv0 : TEXCOORD0;
#ifdef GPU_DRIVEN
    nointerpolation uint materialID : TEXCOORD4;
#endif
#endif
};

#ifdef GPU_DRIVEN
[RootSignature(GpuDriven_RootSig)]
VSOutput main(VSInput vsInput, uint instanceID : SV_InstanceID)
#else
[RootSignature(Renderer_RootSig)]
VSOutput main(VSInput vsInput)
#endif
{
    VSOutput vsOutput;

    float4 position = float4(vsInput.position, 1.0);

#ifdef GPU_DRIVEN
    uint objectID = VisibleIDs[visibleBase + instanceID];
    GpuObject obj = Objects[objectID];
    float4x4 WorldMatrix = LoadObjectWorldMatrix(Transforms, obj.transformIndex);
#elif defined(ENABLE_SKINNING)
    // I don't like this hack.  The weights should be normalized already, but something is fishy.
    float4 weights = vsInput.jointWeights / dot(vsInput.jointWeights, 1);

    float4x4 skinPosMat =
        Joints[vsInput.jointIndices.x].PosMatrix * weights.x +
        Joints[vsInput.jointIndices.y].PosMatrix * weights.y +
        Joints[vsInput.jointIndices.z].PosMatrix * weights.z +
        Joints[vsInput.jointIndices.w].PosMatrix * weights.w;

    position = mul(skinPosMat, position);

#endif

    float3 worldPos = mul(WorldMatrix, position).xyz;
    vsOutput.position = mul(ViewProjMatrix, float4(worldPos, 1.0));

#ifdef ENABLE_ALPHATEST
    vsOutput.uv0 = vsInput.uv0;
#ifdef GPU_DRIVEN
    vsOutput.materialID = obj.materialIndex;
#endif
#endif

    return vsOutput;
}
