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
// Author:   James Stanard
//

#pragma once

#include "../Core/Math/Matrix3.h"
#include "../Core/Math/Matrix4.h"
#include <cstddef>
#include <cstdint>

__declspec(align(256)) struct MeshConstants
{
    Math::Matrix4 World;         // Object to world
    Math::Matrix3 WorldIT;       // Object normal to world normal
};

static_assert(sizeof(MeshConstants) == 256, "MeshConstants must be 256 bytes");
static_assert(offsetof(MeshConstants, World) == 0, "MeshConstants::World offset mismatch");
static_assert(offsetof(MeshConstants, WorldIT) == 64, "MeshConstants::WorldIT offset mismatch");

// The order of textures for PBR materials
enum { kBaseColor, kMetallicRoughness, kOcclusion, kEmissive, kNormal, kNumTextures };

// Runtime GPU material record shared between Model and GPU-driven rendering.
// Layout matches HLSL GpuMaterial (64 bytes, not serialized to .mini cache).
struct GpuMaterial
{
    float baseColorFactor[4];
    float emissiveFactor[3];
    float normalTextureScale;
    float metallicFactor;
    float roughnessFactor;
    uint32_t flags;
    uint32_t textureBase;
    uint32_t samplerBase;
    uint32_t reserved[3];
};

static_assert(sizeof(GpuMaterial) == 64, "GpuMaterial must be 64 bytes");
static_assert(offsetof(GpuMaterial, baseColorFactor) == 0, "GpuMaterial::baseColorFactor offset mismatch");
static_assert(offsetof(GpuMaterial, emissiveFactor) == 16, "GpuMaterial::emissiveFactor offset mismatch");
static_assert(offsetof(GpuMaterial, normalTextureScale) == 28, "GpuMaterial::normalTextureScale offset mismatch");
static_assert(offsetof(GpuMaterial, metallicFactor) == 32, "GpuMaterial::metallicFactor offset mismatch");
static_assert(offsetof(GpuMaterial, roughnessFactor) == 36, "GpuMaterial::roughnessFactor offset mismatch");
static_assert(offsetof(GpuMaterial, flags) == 40, "GpuMaterial::flags offset mismatch");
static_assert(offsetof(GpuMaterial, textureBase) == 44, "GpuMaterial::textureBase offset mismatch");
static_assert(offsetof(GpuMaterial, samplerBase) == 48, "GpuMaterial::samplerBase offset mismatch");
static_assert(offsetof(GpuMaterial, reserved) == 52, "GpuMaterial::reserved offset mismatch");

__declspec(align(256)) struct MaterialConstants
{
    float baseColorFactor[4]; // default=[1,1,1,1]
    float emissiveFactor[3]; // default=[0,0,0]
    float normalTextureScale; // default=1
    float metallicFactor; // default=1
    float roughnessFactor; // default=1
    union
    {
        uint32_t flags;
        struct
        {
            // UV0 or UV1 for each texture
            uint32_t baseColorUV : 1;
            uint32_t metallicRoughnessUV : 1;
            uint32_t occlusionUV : 1;
            uint32_t emissiveUV : 1;
            uint32_t normalUV : 1;

            // Three special modes
            uint32_t twoSided : 1;
            uint32_t alphaTest : 1;
            uint32_t alphaBlend : 1;

            uint32_t _pad : 8;

            uint32_t alphaRef : 16; // half float
        };
    };
};

__declspec(align(256)) struct GlobalConstants
{
    Math::Matrix4 ViewProjMatrix;
    Math::Matrix4 SunShadowMatrix;
    Math::Vector3 CameraPos;
    Math::Vector3 SunDirection;
    Math::Vector3 SunIntensity;
    float IBLRange;
    float IBLBias;
};