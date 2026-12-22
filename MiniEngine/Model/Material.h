#pragma once

#include <cstdint>

enum { kBaseColor, kMetallicRoughness, kOcclusion, kEmissive, kNormal, kNumTextures };

enum MaterialFlags : uint32_t
{
    kMaterialTwoSided = 1u << 5,
    kMaterialAlphaTest = 1u << 6,
    kMaterialAlphaBlend = 1u << 7,
};

constexpr uint16_t kMissingTexture = UINT16_MAX;

struct MaterialConstantData
{
    float baseColorFactor[4];
    float emissiveFactor[3];
    float normalTextureScale;
    float metallicFactor;
    float roughnessFactor;
    uint32_t flags;
};

struct MaterialTextureData
{
    uint16_t stringIdx[kNumTextures];
    uint32_t addressModes;
};

static_assert(sizeof(MaterialConstantData) == 44);
static_assert(sizeof(MaterialTextureData) == 16);
