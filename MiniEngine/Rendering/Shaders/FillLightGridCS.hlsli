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
// Author(s):	Alex Nankervis
//

#include "LightGrid.hlsli"

#ifndef GROUP_X
#define GROUP_X 8
#endif
#define GROUP_Y 8
#define GROUP_SIZE (GROUP_X * GROUP_Y)

cbuffer GridConstants : register(b0)
{
    uint Width, Height, TileCountX, PointLightCount;
    float2 ViewportOrigin, ProjectionScale;
    float Q1, Q2;
    float2 Padding;
    float4x4 View;
};

StructuredBuffer<GpuPointLight> PointLights : register(t0);
Texture2D<float> Depth : register(t1);
RWByteAddressBuffer LightGrid : register(u0);

groupshared float3 side[4];
groupshared uint zMinBits, zMaxBits;
groupshared float nearD, farD;
groupshared uint count;
groupshared uint indices[MAX_LIGHTS];

bool IntersectsTile(GpuPointLight light)
{
    float3 p = mul(View, float4(light.positionWS, 1)).xyz;
    p.z = -p.z;
    float radius = sqrt(light.rangeSq);
    float epsilon = 1e-5 * max(1.0, max(abs(p.z), radius));
    if (p.z + radius < nearD - epsilon || p.z - radius > farD + epsilon)
        return false;
    [unroll]
    for (uint k = 0; k < 4; ++k)
        if (dot(side[k], p) < -radius - epsilon)
            return false;
    return true;
}

[RootSignature("RootFlags(0), CBV(b0), DescriptorTable(SRV(t0, numDescriptors=2)), DescriptorTable(UAV(u0))")]
[numthreads(GROUP_X, GROUP_Y, 1)]
void main(uint3 groupID : SV_GroupID, uint i : SV_GroupIndex)
{
    uint2 lo = groupID.xy * TILE_DIM;
    uint2 hi = min(lo + TILE_DIM, uint2(Width, Height));
    uint base = GetTileOffset(GetTileIndex(groupID.xy, TileCountX));
    if (i == 0)
    {
        count = 0;
        zMinBits = 0xffffffff;
        zMaxBits = 0;
    }

    // Expand the four tile edges by one pixel for conservative sphere tests.
    if (i < 2)
    {
        float x = i == 0 ? float(lo.x) - 1 : float(hi.x) + 1;
        float slope = (2 * (x - ViewportOrigin.x) / Width - 1) / ProjectionScale.x;
        side[i] = normalize(float3(1, 0, -slope)) * (i == 0 ? 1 : -1);
    }
    else if (i < 4)
    {
        float y = i == 2 ? float(hi.y) + 1 : float(lo.y) - 1;
        float slope = (1 - 2 * (y - ViewportOrigin.y) / Height) / ProjectionScale.y;
        side[i] = normalize(float3(0, 1, -slope)) * (i == 2 ? 1 : -1);
    }

    uint localMin = 0xffffffff, localMax = 0;
    for (uint p = i; p < TILE_DIM * TILE_DIM; p += GROUP_SIZE)
    {
        uint2 pixel = lo + uint2(p % TILE_DIM, p / TILE_DIM);
        if (all(pixel < hi))
        {
            uint z = asuint(Depth[pixel]);
            if (z != 0)
            {
                localMin = min(localMin, z);
                localMax = max(localMax, z);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();
#ifdef WAVE_DEPTH
    localMin = WaveActiveMin(localMin);
    localMax = WaveActiveMax(localMax);
    if (WaveIsFirstLane() && localMax != 0)
#else
    if (localMax != 0)
#endif
    {
        InterlockedMin(zMinBits, localMin);
        InterlockedMax(zMaxBits, localMax);
    }
    GroupMemoryBarrierWithGroupSync();
    if (zMaxBits == 0)
    {
        if (i == 0)
            LightGrid.Store(base, 0);
        return;
    }
    if (i == 0)
    {
        nearD = Q2 / (asfloat(zMaxBits) + Q1);
        farD = Q2 / (asfloat(zMinBits) + Q1);
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint first = 0; first < PointLightCount; first += GROUP_SIZE)
    {
        uint j = first + i;
        bool hit = false;
        if (j < PointLightCount)
            hit = IntersectsTile(PointLights[j]);
#ifdef WAVE_INDICES
        uint n = WaveActiveCountBits(hit);
        uint rank = WavePrefixCountBits(hit);
        uint start = 0;
        if (n > 0 && WaveIsFirstLane())
            InterlockedAdd(count, n, start);
        start = WaveReadLaneFirst(start);
        if (hit)
            indices[start + rank] = j;
#else
        if (hit)
        {
            uint slot;
            InterlockedAdd(count, 1, slot);
            indices[slot] = j;
        }
#endif
    }
    GroupMemoryBarrierWithGroupSync();
    if (i == 0)
        LightGrid.Store(base, count);
    for (uint k = i; k < count; k += GROUP_SIZE)
        LightGrid.Store(base + 4 + 4 * k, indices[k]);
}
