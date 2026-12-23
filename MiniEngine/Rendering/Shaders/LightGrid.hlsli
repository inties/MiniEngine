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

static const uint LocalCapacity = 256;
static const uint LocalOverflow = 0xffffffffu;
static const uint PoolOverflow = 0xfffffffeu;

struct GpuPointLight
{
    float3 positionWS;
    float rangeSq;
    float3 intensityRGB;
    float padding;
};

uint GetClusterIndex(uint3 cell, uint tileCountX, uint tileCountY)
{
    return (cell.z * tileCountY + cell.y) * tileCountX + cell.x;
}
