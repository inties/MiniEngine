#pragma once

#include "../Core/VectorMath.h"
#include "../Model/Material.h"

#include <array>
#include <cstddef>
#include <cstdint>

enum class RenderPass { Depth, Opaque, Shadow, Transparent, Count };
enum class ViewId { Main, Shadow };
enum class GeometryPipeline { Indexed, Meshlet };
enum class DrawingMode { CPU, IndirectAll, GpuCull };

inline const wchar_t* DrawingModeName(DrawingMode mode)
{
    switch (mode)
    {
    case DrawingMode::CPU: return L"CPU";
    case DrawingMode::IndirectAll: return L"Indirect All";
    case DrawingMode::GpuCull: return L"GPU Cull";
    default: return L"Unknown";
    }
}

constexpr uint32_t kInvalidPipeline = UINT32_MAX;

namespace Math { class BaseCamera; }

struct alignas(256) GlobalConstants
{
    Math::Matrix4 ViewProjMatrix;
    Math::Matrix4 SunShadowMatrix;
    Math::Vector3 CameraPos;
    Math::Vector3 SunDirection;
    Math::Vector3 SunIntensity;
    float IBLRange;
    float IBLBias;
    uint32_t PointLightCount;
    uint32_t UseLightGrid;
    uint32_t TileCountX;
    uint32_t TileDim;
    uint32_t TileCountY;
    uint32_t SliceCount;
    float NearZ;
    float InvLogStep;
};

static_assert(sizeof(GlobalConstants) == 256);
static_assert(offsetof(GlobalConstants, IBLRange) == 176);
static_assert(offsetof(GlobalConstants, IBLBias) == 180);
static_assert(offsetof(GlobalConstants, PointLightCount) == 184);
static_assert(offsetof(GlobalConstants, UseLightGrid) == 188);
static_assert(offsetof(GlobalConstants, TileCountX) == 192);
static_assert(offsetof(GlobalConstants, TileDim) == 196);
static_assert(offsetof(GlobalConstants, TileCountY) == 200);
static_assert(offsetof(GlobalConstants, SliceCount) == 204);
static_assert(offsetof(GlobalConstants, NearZ) == 208);
static_assert(offsetof(GlobalConstants, InvLogStep) == 212);

struct alignas(16) CullConstants
{
    uint32_t objectCount;
    uint32_t dispatchBase;
    uint32_t forceAll;
    uint32_t passIndex;
    float viewCols[4][4];
    float frustumPlanes[6][4];

    void SetView(const Math::BaseCamera& camera);
};

struct RenderView
{
    ViewId id;
    const Math::BaseCamera& camera;
    GlobalConstants globals;
};

struct FrameOptions
{
    GeometryPipeline geometry;
    DrawingMode mode;
    bool separateZ, needColor;
};

struct TransformData
{
    float world[4][4];
    float worldIT[3][4];
    float padding[4];
};

struct GpuMaterial
{
    MaterialConstantData values;
    uint32_t textureBase, samplerBase;
    uint32_t reserved[3];
};

static_assert(sizeof(TransformData) == 128, "Invalid node stride");
static_assert(offsetof(TransformData, world) == 0, "Invalid world offset");
static_assert(offsetof(TransformData, worldIT) == 64, "Invalid normal matrix offset");
static_assert(offsetof(TransformData, padding) == 112, "Invalid padding offset");
static_assert(sizeof(GpuMaterial) == 64, "Invalid material stride");
static_assert(offsetof(GpuMaterial, values) == 0, "Invalid material offset");
static_assert(offsetof(GpuMaterial, textureBase) == 44, "Invalid texture offset");
static_assert(offsetof(GpuMaterial, samplerBase) == 48, "Invalid sampler offset");
