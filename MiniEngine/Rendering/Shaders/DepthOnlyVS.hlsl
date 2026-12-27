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

#include "ObjectAccess.hlsli"
#include "VertexTransform.hlsli"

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
    nointerpolation uint materialID : TEXCOORD4;
#endif
};

VSOutput main(VSInput input, uint instanceID : SV_InstanceID)
{
    VSOutput output;
    const ObjectIndices drawObject = LoadObject(instanceID);
    const TransformData transform = LoadTransform(drawObject.transformIndex);
    float4 position = float4(input.position, 1);
#ifdef ENABLE_SKINNING
    position = mul(SkinPositionMatrix(input.jointIndices, NormalizeWeights(input.jointWeights)), position);
#endif
    float3 worldPos;
    output.position = TransformPosition(transform, position, worldPos);
#ifdef ENABLE_ALPHATEST
    output.uv0 = input.uv0;
    output.materialID = drawObject.materialIndex;
#endif
    return output;
}
