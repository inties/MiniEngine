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

#include "VertexTransform.hlsli"

struct VSInput
{
    float3 position : POSITION;
    float3 normal : NORMAL;
#ifndef NO_TANGENT_FRAME
    float4 tangent : TANGENT;
#endif
    float2 uv0 : TEXCOORD0;
#ifndef NO_SECOND_UV
    float2 uv1 : TEXCOORD1;
#endif
#ifdef ENABLE_SKINNING
    uint4 jointIndices : BLENDINDICES;
    float4 jointWeights : BLENDWEIGHT;
#endif
};

struct VSOutput
{
    float4 position : SV_POSITION;
    float3 normal : NORMAL;
#ifndef NO_TANGENT_FRAME
    float4 tangent : TANGENT;
#endif
    float2 uv0 : TEXCOORD0;
#ifndef NO_SECOND_UV
    float2 uv1 : TEXCOORD1;
#endif
    float3 worldPos : TEXCOORD2;
    float3 sunShadowCoord : TEXCOORD3;
    nointerpolation uint materialID : TEXCOORD4;
};

VSOutput main(VSInput input, uint instanceID : SV_InstanceID)
{
    VSOutput output;
    const ObjectIndices drawObject = LoadObject(instanceID);
    const TransformData transform = LoadTransform(drawObject.transformIndex);
    float4 position = float4(input.position, 1);
    float3 normal = input.normal * 2 - 1;
#ifndef NO_TANGENT_FRAME
    float4 tangent = input.tangent * 2 - 1;
#endif
#ifdef ENABLE_SKINNING
    const float4 weights = NormalizeWeights(input.jointWeights);
    position = mul(SkinPositionMatrix(input.jointIndices, weights), position);
    const float4x3 skinNormal = SkinNormalMatrix(input.jointIndices, weights);
    normal = mul(skinNormal, normal).xyz;
#ifndef NO_TANGENT_FRAME
    tangent.xyz = mul(skinNormal, tangent.xyz).xyz;
#endif
#endif
    output.position = TransformPosition(transform, position, output.worldPos);
    output.sunShadowCoord = mul(SunShadowMatrix, float4(output.worldPos, 1)).xyz;
    output.normal = mul(NormalMatrix(transform), normal);
#ifndef NO_TANGENT_FRAME
    output.tangent = float4(mul(NormalMatrix(transform), tangent.xyz), tangent.w);
#endif
    output.uv0 = input.uv0;
#ifndef NO_SECOND_UV
    output.uv1 = input.uv1;
#endif
    output.materialID = drawObject.materialIndex;
    return output;
}
