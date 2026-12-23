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
//				Alex Nankervis
//
// Thanks to Michal Drobot for his feedback.

#include "LightGrid.hlsli"

StructuredBuffer<GpuPointLight> PointLights : register(t14);
ByteAddressBuffer LightGrid : register(t16);
ByteAddressBuffer LightIndices : register(t17);

float3 EvaluatePointLight(SurfaceProperties surface, float3 worldPos, GpuPointLight light)
{
    float3 delta = light.positionWS - worldPos;
    float distanceSq = dot(delta, delta);
    if (distanceSq >= light.rangeSq || distanceSq == 0)
        return 0;

    LightProperties terms;
    terms.L = delta * rsqrt(distanceSq);
    terms.NdotL = saturate(dot(surface.N, terms.L));
    if (terms.NdotL == 0)
        return 0;

    float3 H = terms.L + surface.V;
    float lengthSq = dot(H, H);
    float3 specular = 0;
    terms.LdotH = 0;
    terms.NdotH = 0;
    if (lengthSq >= 1e-12)
    {
        H *= rsqrt(lengthSq);
        terms.LdotH = saturate(dot(terms.L, H));
        terms.NdotH = saturate(dot(surface.N, H));
        float visibility = 0.25 / max(lerp(terms.LdotH * terms.LdotH, 1, surface.alphaSqr * 0.25), 1e-6);
        specular = Specular_D_GGX(surface, terms) * Fresnel_Shlick(surface.c_spec, 1, terms.LdotH) * visibility;
    }

    float ratio = distanceSq / light.rangeSq;
    float attenuation = saturate(1 - ratio * ratio) / max(distanceSq, 1e-6);
    return light.intensityRGB * attenuation * terms.NdotL * (Diffuse_Burley(surface, terms) / PI + specular);
}

float3 EvaluatePointLights(SurfaceProperties surface, float3 worldPos, uint2 pixelPos, float depth)
{
    uint base = 0;
    uint count = PointLightCount;
    bool useList = false;
    [branch]
    if (UseLightGrid)
    {
        float slice = floor(log2(max(depth, NearZ) / NearZ) * InvLogStep);
        uint z = (uint)clamp(slice, 0.0, float(SliceCount - 1));
        uint cell = GetClusterIndex(uint3(pixelPos / TileDim, z), TileCountX, TileCountY);
        uint2 header = LightGrid.Load2(8 * cell);
        useList = header.y != LocalOverflow && header.y != PoolOverflow;
        if (useList)
        {
            base = header.x;
            count = header.y;
        }
    }

    float3 direct = 0;
    for (uint i = 0; i < count; ++i)
    {
        uint index = i;
        [branch]
        if (useList)
            index = LightIndices.Load(4 * (base + i));
        direct += EvaluatePointLight(surface, worldPos, PointLights[index]);
    }
    return direct;
}
