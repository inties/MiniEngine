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
// Author(s):	James Stanard
//

#include "Common.hlsli"

#ifdef GPU_DRIVEN
#include "GpuScene.hlsli"
#endif

struct VSOutput
{
    float4 pos : SV_Position;
    float2 uv : TexCoord0;
#ifdef GPU_DRIVEN
    nointerpolation uint materialID : TEXCOORD4;
#endif
};

#ifdef GPU_DRIVEN
StructuredBuffer<GpuMaterial> Materials : register(t3, space2);
Texture2D<float4> Textures[] : register(t0, space1);
SamplerState Samplers[] : register(s0, space1);

[RootSignature(GpuDriven_RootSig)]
void main(VSOutput vsOutput)
{
    GpuMaterial mat = Materials[vsOutput.materialID];
    float cutoff = f16tof32(mat.flags >> 16);
    float alpha = Textures[NonUniformResourceIndex(mat.textureBase)].Sample(
        Samplers[NonUniformResourceIndex(mat.samplerBase)], vsOutput.uv).a;
    if (alpha < cutoff)
        discard;
}
#else
Texture2D<float4> baseColorTexture          : register(t0);
SamplerState baseColorSampler               : register(s0);

cbuffer MaterialConstants : register(b0)
{
    float4 baseColorFactor;
    float3 emissiveFactor;
    float normalTextureScale;
    float2 metallicRoughnessFactor;
    uint flags;
}

[RootSignature(Renderer_RootSig)]
void main(VSOutput vsOutput)
{
    float cutoff = f16tof32(flags >> 16);
    if (baseColorTexture.Sample(baseColorSampler, vsOutput.uv).a < cutoff)
        discard;
}
#endif
