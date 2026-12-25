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

cbuffer GridConstants : register(b0)
{
    uint Width, Height, TileCountX, TileCountY;
    uint TileDim, SliceCount, PointLightCount, IndexCapacity;
    float2 ViewportOrigin, ProjectionScale;
    float NearZ, FarZ, LogStep, Padding;
    float4x4 View;
};

StructuredBuffer<GpuPointLight> PointLights : register(t0);
RWByteAddressBuffer LightGrid : register(u0);
RWByteAddressBuffer LightIndices : register(u1);
RWByteAddressBuffer Cursor : register(u2);

groupshared float3 boxMin, boxMax;
groupshared uint indices[LocalCapacity];
groupshared uint count, start;

void BuildBounds(uint3 cell)
{
    float nearD = cell.z == 0 ? NearZ : NearZ * exp2(cell.z * LogStep);
    float farD = cell.z + 1 == SliceCount ? FarZ : NearZ * exp2((cell.z + 1) * LogStep);
    float2 size = float2(Width, Height);
    float2 lo = cell.xy * TileDim;
    float2 hi = min(lo + TileDim, size);

    // Each axis is independent, so opposite corners at both depths cover all eight extrema.
    float2 scale = float2(2, -2) / size;
    float2 a = ((lo - 1 - ViewportOrigin) * scale + float2(-1, 1)) / ProjectionScale;
    float2 b = ((hi + 1 - ViewportOrigin) * scale + float2(-1, 1)) / ProjectionScale;
    float2 lower = min(a, b);
    float2 upper = max(a, b);
    boxMin = float3(min(lower * nearD, lower * farD), nearD);
    boxMax = float3(max(upper * nearD, upper * farD), farD);
}

bool IntersectsCluster(GpuPointLight light)
{
    float3 p = mul(View, float4(light.positionWS, 1)).xyz;
    p.z = -p.z;
    float3 delta = p - clamp(p, boxMin, boxMax);
    float radius = sqrt(light.rangeSq);
    radius += 1e-5 * max(1.0, max(boxMax.z, radius));
    return dot(delta, delta) <= radius * radius;
}

[RootSignature("RootFlags(0), CBV(b0), DescriptorTable(SRV(t0)), DescriptorTable(UAV(u0, numDescriptors=3))")]
[numthreads(GROUP_SIZE, 1, 1)]
void main(uint3 cell : SV_GroupID, uint i : SV_GroupIndex)
{
    if (i == 0)
    {
        BuildBounds(cell);
        count = 0;
    }
    GroupMemoryBarrierWithGroupSync();

    for (uint j = i; j < PointLightCount; j += GROUP_SIZE)
    {
        if (IntersectsCluster(PointLights[j]))
        {
            uint slot;
            InterlockedAdd(count, 1, slot);
            if (slot < LocalCapacity)
                indices[slot] = j;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (i == 0)
    {
        start = 0;
        if (count > LocalCapacity)
            count = LocalOverflow;
        else if (count != 0)
        {
            uint offset;
            Cursor.InterlockedAdd(0, count, offset);
            if (offset <= IndexCapacity && count <= IndexCapacity - offset)
                start = offset;
            else
                count = PoolOverflow;
        }
        LightGrid.Store2(8 * GetClusterIndex(cell, TileCountX, TileCountY), uint2(start, count));
    }
    GroupMemoryBarrierWithGroupSync();

    if (count <= LocalCapacity)
        for (uint k = i; k < count; k += GROUP_SIZE)
            LightIndices.Store(4 * (start + k), indices[k]);
}
