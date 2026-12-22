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

// keep in sync with C code
#define MAX_LIGHTS 128
#define TILE_SIZE (4 + MAX_LIGHTS * 4)

struct GpuPointLight
{
    float3 positionWS;
    float rangeSq;
    float3 intensityRGB;
    float padding;
};

uint2 GetTilePos(uint2 pos, uint tileDim)
{
    return pos / tileDim;
}

uint GetTileIndex(uint2 tilePos, uint tileCountX)
{
    return tilePos.y * tileCountX + tilePos.x;
}
uint GetTileOffset(uint tileIndex)
{
    return tileIndex * TILE_SIZE;
}
