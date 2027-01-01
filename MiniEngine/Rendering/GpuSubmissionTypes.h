#pragma once

#include "RenderTypes.h"

struct alignas(16) CullConstants
{
    uint32_t objectCount;
    uint32_t dispatchBase;
    uint32_t passIndex;
    alignas(16) float viewCols[4][4];
    float frustumPlanes[6][4];
};

constexpr std::array<RenderPass, 3> kIndirectPasses = {
    RenderPass::Depth, RenderPass::Opaque, RenderPass::Shadow,
};

enum class GpuInitResult { Ready, Unavailable, Error };

struct InstanceGroupKey
{
    uint32_t geometryIndex;
    std::array<uint32_t, kIndirectPasses.size()> passPSO;

    bool operator==(const InstanceGroupKey& rhs) const
    {
        return geometryIndex == rhs.geometryIndex && passPSO == rhs.passPSO;
    }
};

// Shared GPU scene records (matching Rendering/Shaders/GpuScene.hlsli).
struct GpuObject
{
    float localSphere[4];
    uint32_t transformIndex;
    uint32_t materialIndex;
    uint32_t groupID;
    uint32_t reserved;
};

struct InstanceGroup
{
    uint32_t firstObject;
    uint32_t objectCount;
};

static_assert(sizeof(GpuObject) == 32, "GpuObject must be 32 bytes");
static_assert(offsetof(GpuObject, localSphere) == 0, "GpuObject::localSphere offset mismatch");
static_assert(offsetof(GpuObject, transformIndex) == 16, "GpuObject::transformIndex offset mismatch");
static_assert(offsetof(GpuObject, materialIndex) == 20, "GpuObject::materialIndex offset mismatch");
static_assert(offsetof(GpuObject, groupID) == 24, "GpuObject::groupID offset mismatch");
static_assert(offsetof(GpuObject, reserved) == 28, "GpuObject::reserved offset mismatch");

static_assert(sizeof(InstanceGroup) == 8, "InstanceGroup must be 8 bytes");
static_assert(offsetof(InstanceGroup, firstObject) == 0, "InstanceGroup::firstObject offset mismatch");
static_assert(offsetof(InstanceGroup, objectCount) == 4, "InstanceGroup::objectCount offset mismatch");

struct PipelineBatch
{
    uint32_t psoID = 0;
    uint32_t firstCommand = 0;
    uint32_t capacity = 0;
};

enum GpuCullRootBindings
{
    kCullConstantsCBV, kCullObjectsSRV, kCullGroupsSRV, kCullTransformsSRV,
    kCullVisibleIDsUAV, kCullInstanceCountsUAV, kNumGpuCullRootBindings
};

static_assert(sizeof(CullConstants) == 176, "CullConstants must be 176 bytes");
static_assert(offsetof(CullConstants, viewCols) == 16, "CullConstants::viewCols offset mismatch");
static_assert(offsetof(CullConstants, frustumPlanes) == 80, "CullConstants::frustumPlanes offset mismatch");

constexpr uint32_t kViewMain = static_cast<uint32_t>(ViewId::Main);
constexpr uint32_t kViewShadow = static_cast<uint32_t>(ViewId::Shadow);
constexpr uint32_t kViewCount = 2;

constexpr uint32_t GetViewForPass(RenderPass pass)
{
    return pass == RenderPass::Shadow ? kViewShadow : kViewMain;
}

constexpr uint32_t kThreadsPerGroup = 64u;
constexpr uint32_t kMaxGroupsPerDispatch = 65535u;
constexpr uint32_t kMaxItemsPerDispatch = kMaxGroupsPerDispatch * kThreadsPerGroup;
constexpr uint32_t kPassCount = static_cast<uint32_t>(kIndirectPasses.size());

constexpr bool FitsUint32ByteSize(uint64_t count, uint64_t stride)
{
    return count <= UINT32_MAX / stride;
}
