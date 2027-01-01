#include "GpuDrivenRenderer.h"

#include "IndexedSubmission.h"
#include "MeshletSubmission.h"
#include "Renderer.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/EngineProfiling.h"
#include "../Core/Math/Frustum.h"

#include <algorithm>
#include <cstring>
#include <unordered_map>

using namespace Math;
using namespace Graphics;

namespace
{
    struct GroupKeyHash
    {
        size_t operator()(const InstanceGroupKey& key) const
        {
            size_t seed = key.geometryIndex;
            for (uint32_t pso : key.passPSO)
                seed ^= size_t(pso) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
            return seed;
        }
    };

    struct GroupBuilder
    {
        std::vector<GpuObject> members;
        std::vector<uint32_t> itemIndices;
    };

    void StoreVector4(float dst[4], Vector4 v)
    {
        DirectX::XMStoreFloat4(reinterpret_cast<DirectX::XMFLOAT4*>(dst), v);
    }
}

GpuDrivenRenderer::GpuDrivenRenderer() = default;
GpuDrivenRenderer::~GpuDrivenRenderer() { Shutdown(); }

bool GpuDrivenRenderer::QuerySupport(std::wstring& reasonOut)
{
    reasonOut.clear();

    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    if (FAILED(g_Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
        options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_2)
    {
        reasonOut = L"Device requires D3D12 Resource Binding Tier 2 or higher for bindless GPU-driven rendering.";
        return false;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
    if (FAILED(g_Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1))) ||
        !options1.WaveOps)
    {
        reasonOut = L"Device does not support HLSL Wave operations required by GPU culling and command building.";
        return false;
    }

#if defined(_M_X64)
    constexpr D3D_SHADER_MODEL kRequiredShaderModel = D3D_SHADER_MODEL_6_2;
    constexpr const wchar_t* kRequiredShaderModelName = L"6.2";
#else
    constexpr D3D_SHADER_MODEL kRequiredShaderModel = D3D_SHADER_MODEL_6_0;
    constexpr const wchar_t* kRequiredShaderModelName = L"6.0";
#endif
    D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = { kRequiredShaderModel };
    if (FAILED(g_Device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))) ||
        shaderModel.HighestShaderModel < kRequiredShaderModel)
    {
        reasonOut = std::wstring(L"Device does not support required Shader Model ") + kRequiredShaderModelName + L".";
        return false;
    }

    return true;
}

bool GpuDrivenRenderer::CheckCandidates(const std::vector<uint32_t>& candidates, std::wstring& reason)
{
    Shutdown();
    if (candidates.empty())
    {
        reason = L"Scene contains no supported opaque or alpha-test geometry for GPU drawing.";
        return false;
    }
    if (!FitsUint32ByteSize(candidates.size(), sizeof(GpuObject)))
    {
        reason = L"Scene GPU object table exceeds 32-bit byte-addressing limits.";
        return false;
    }
    return true;
}

GpuInitResult GpuDrivenRenderer::Initialize(const RenderScene& data, const IndexedGeometryResources& geometry,
    const std::vector<uint32_t>& candidates, std::wstring& reason)
{
    if (!CheckCandidates(candidates, reason))
        return GpuInitResult::Unavailable;
    if (!IndexedSubmission::InitializeDeviceResources(reason))
        return GpuInitResult::Error;
    m_Geometry = GeometryPipeline::Indexed;
    m_Indexed = std::make_unique<IndexedSubmission>(geometry);
    return InitializeGroups(data, candidates, reason);
}

GpuInitResult GpuDrivenRenderer::Initialize(const RenderScene& data, const MeshletGeometryResources& geometry,
    const std::vector<uint32_t>& candidates, std::wstring& reason)
{
    if (!CheckCandidates(candidates, reason))
        return GpuInitResult::Unavailable;
    if (geometry.firstSRV == UINT32_MAX)
    {
        reason = L"Insufficient descriptors for the Meshlet model table.";
        return GpuInitResult::Unavailable;
    }
    m_Geometry = GeometryPipeline::Meshlet;
    m_Mesh = std::make_unique<MeshletSubmission>(geometry);
    return InitializeGroups(data, candidates, reason);
}

GpuInitResult GpuDrivenRenderer::InitializeGroups(const RenderScene& data, const std::vector<uint32_t>& candidates,
    std::wstring& reason)
{
    const bool mesh = m_Geometry == GeometryPipeline::Meshlet;
    std::vector<InstanceGroupKey> keys;
    std::unordered_map<InstanceGroupKey, uint32_t, GroupKeyHash> groupTable;
    std::vector<GroupBuilder> builders;
    for (uint32_t itemIndex : candidates)
    {
        const RenderItem& item = data.items[itemIndex];
        const auto& geometry = data.geometries[item.geometryIndex];
        const RenderMaterial& material = data.materials[item.materialIndex];
        InstanceGroupKey key{item.geometryIndex, {}};
        key.passPSO.fill(kInvalidPipeline);
        for (uint32_t p = 0; p < kPassCount; ++p)
        {
            MeshPipelineKey pipeline;
            if (!SelectPipeline(kIndirectPasses[p], true, geometry.attributeFlags, material, pipeline))
                continue;
            key.passPSO[p] = mesh ? m_Mesh->ResolvePipeline(pipeline, reason) : IndexedSubmission::ResolvePipeline(pipeline);
            if (key.passPSO[p] == kInvalidPipeline)
            {
                if (reason.empty())
                    reason = L"Could not create an indirect pipeline.";
                reason += L" Render item " + std::to_wstring(itemIndex) + L".";
                Shutdown();
                return GpuInitResult::Error;
            }
        }
        const auto result = groupTable.emplace(key, static_cast<uint32_t>(builders.size()));
        if (result.second)
        {
            keys.push_back(key);
            builders.emplace_back();
        }
        const uint32_t groupID = result.first->second;
        GpuObject object = {};
        std::memcpy(object.localSphere, &geometry.localSphere, sizeof(object.localSphere));
        object.transformIndex = item.transformIndex;
        object.materialIndex = item.materialIndex;
        object.groupID = groupID;
        builders[groupID].members.push_back(object);
        if (mesh)
            builders[groupID].itemIndices.push_back(itemIndex);
    }

    std::vector<GpuObject> objects;
    std::vector<InstanceGroup> groups;
    if (mesh)
        m_ItemIndices.reserve(candidates.size());
    objects.reserve(candidates.size());
    groups.reserve(builders.size());
    for (const GroupBuilder& builder : builders)
    {
        groups.push_back({static_cast<uint32_t>(objects.size()), static_cast<uint32_t>(builder.members.size())});
        objects.insert(objects.end(), builder.members.begin(), builder.members.end());
        if (mesh)
            m_ItemIndices.insert(m_ItemIndices.end(), builder.itemIndices.begin(), builder.itemIndices.end());
    }

    const auto result = mesh ? m_Mesh->Initialize(keys, groups, reason) : m_Indexed->Initialize(keys, groups, reason);
    if (result != GpuInitResult::Ready)
    {
        Shutdown();
        return result;
    }

    const uint32_t stride = mesh ? MeshletSubmission::kVisibleStride : IndexedSubmission::kVisibleStride;
    m_ObjectCount = static_cast<uint32_t>(objects.size());
    m_GroupCount = static_cast<uint32_t>(groups.size());

    Renderer::CreateStaticBuffer(m_ObjectsBuffer, L"GPU Objects", m_ObjectCount, sizeof(GpuObject), objects.data());
    Renderer::CreateStaticBuffer(m_GroupsBuffer, L"GPU Groups", m_GroupCount, sizeof(InstanceGroup), groups.data());
    const wchar_t* viewNames[kViewCount] = { L"Main", L"Shadow" };
    for (uint32_t v = 0; v < kViewCount; ++v)
    {
        m_Views[v].visibleInstances.Create(std::wstring(L"GPU Visible Instances ") + viewNames[v], m_ObjectCount, stride);
        m_Views[v].instanceCounts.Create(std::wstring(L"GPU InstanceCounts ") + viewNames[v], m_GroupCount, sizeof(uint32_t));
    }

    m_Available = true;
    reason.clear();
    return GpuInitResult::Ready;
}

void GpuDrivenRenderer::Shutdown()
{
    m_Mesh.reset();
    m_Indexed.reset();
    m_ItemIndices.clear();
    for (uint32_t v = 0; v < kViewCount; ++v)
        m_Views[v].Destroy();

    m_ObjectsBuffer.Destroy();
    m_GroupsBuffer.Destroy();

    m_ObjectCount = 0;
    m_GroupCount = 0;
    m_Available = false;
}

void GpuDrivenRenderer::ShutdownDeviceResources()
{
    IndexedSubmission::ShutdownDeviceResources();
    MeshletSubmission::ShutdownDeviceResources();
}

void GpuDrivenRenderer::DispatchCull(
    GraphicsContext& gfxContext,
    uint32_t viewIndex,
    const BaseCamera& camera,
    const SceneTransforms& transforms,
    bool needColor, bool verify)
{
    if (!m_Available || m_ObjectCount == 0 || m_GroupCount == 0)
        return;

    ViewBuffers& view = m_Views[viewIndex];

    ComputeContext& compute = gfxContext.GetComputeContext();
    auto& constants = view.constants;
    constants.passIndex = viewIndex == kViewShadow ? 2u : uint32_t(needColor);
    const bool color = constants.passIndex == 1;
    if (m_Geometry == GeometryPipeline::Meshlet)
        m_Mesh->BeginCull(compute, viewIndex, color, verify);
    else
        m_Indexed->BeginCull(compute);

    gfxContext.FillBuffer(view.instanceCounts, 0, 0u, static_cast<size_t>(m_GroupCount) * sizeof(uint32_t));
    gfxContext.TransitionResource(view.instanceCounts, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.TransitionResource(view.visibleInstances, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.FlushResourceBarriers();

    compute.SetBufferSRV(kCullObjectsSRV, m_ObjectsBuffer);
    compute.SetBufferSRV(kCullGroupsSRV, m_GroupsBuffer);
    compute.SetBufferSRV(kCullTransformsSRV, transforms.buffer);
    compute.SetBufferUAV(kCullVisibleIDsUAV, view.visibleInstances);
    compute.SetBufferUAV(kCullInstanceCountsUAV, view.instanceCounts);

    constants.objectCount = m_ObjectCount;

    const Matrix4& viewMatrix = camera.GetViewMatrix();
    StoreVector4(constants.viewCols[0], viewMatrix.GetX());
    StoreVector4(constants.viewCols[1], viewMatrix.GetY());
    StoreVector4(constants.viewCols[2], viewMatrix.GetZ());
    StoreVector4(constants.viewCols[3], viewMatrix.GetW());

    const Frustum& frustum = camera.GetViewSpaceFrustum();
    constexpr Frustum::PlaneID kPlaneOrder[6] =
    {
        Frustum::kNearPlane,
        Frustum::kFarPlane,
        Frustum::kLeftPlane,
        Frustum::kRightPlane,
        Frustum::kTopPlane,
        Frustum::kBottomPlane
    };
    for (uint32_t p = 0; p < 6u; ++p)
        StoreVector4(constants.frustumPlanes[p], Vector4(frustum.GetFrustumPlane(kPlaneOrder[p])));

    for (uint32_t base = 0; base < m_ObjectCount; base += kMaxItemsPerDispatch)
    {
        if (base > 0)
        {
            compute.InsertUAVBarrier(view.visibleInstances);
            compute.InsertUAVBarrier(view.instanceCounts);
            if (m_Geometry == GeometryPipeline::Meshlet)
                m_Mesh->InsertCullBarriers(compute, viewIndex, color, verify);
        }

        constants.dispatchBase = base;
        const uint32_t count = std::min(m_ObjectCount - base, kMaxItemsPerDispatch);
        const uint32_t groupCount = (count + kThreadsPerGroup - 1u) / kThreadsPerGroup;
        compute.SetDynamicConstantBufferView(kCullConstantsCBV, sizeof(constants), &constants);
        compute.Dispatch(groupCount, 1, 1);
    }

    if (m_Geometry == GeometryPipeline::Meshlet)
        m_Mesh->EndCull(compute, viewIndex, color);
    gfxContext.TransitionResource(view.visibleInstances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gfxContext.TransitionResource(view.instanceCounts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gfxContext.FlushResourceBarriers();
}

void GpuDrivenRenderer::Prepare(GraphicsContext& context, const RenderScene& data,
    const RenderView& view, const FrameOptions& options, bool verify)
{
    const bool shadow = view.id == ViewId::Shadow;
    const uint32_t viewIndex = shadow ? kViewShadow : kViewMain;
    {
        ScopedTimer _prof(shadow ? L"GPU Cull Shadow" : L"GPU Cull Main", context);
        DispatchCull(context, viewIndex, view.camera, data.transforms, options.needColor, verify);
    }
    if (m_Geometry == GeometryPipeline::Indexed)
        m_Indexed->BuildCommands(context, viewIndex, options.needColor, m_Views[viewIndex].instanceCounts);
}

void GpuDrivenRenderer::Draw(GraphicsContext& context, const RenderScene& data,
    const RenderView& view, RenderPass passId, bool verify)
{
    const auto& buffers = m_Views[GetViewForPass(passId)];
    if (m_Geometry == GeometryPipeline::Meshlet)
        m_Mesh->Draw(context, buffers.visibleInstances, buffers.constants, data, view, passId, verify);
    else
        m_Indexed->Draw(context, data, view, passId, m_ObjectsBuffer, buffers.visibleInstances);
}

bool GpuDrivenRenderer::BeginVerification(const FrameOptions& options)
{
    return m_Geometry == GeometryPipeline::Indexed || m_Mesh->BeginVerification(m_ObjectCount, options.needColor);
}

DiagnosticResources GpuDrivenRenderer::GetDiagnosticResources()
{
    DiagnosticResources res = {};
    if (!m_Available)
        return res;

    res.geometry = m_Geometry;
    res.objects = { &m_ObjectsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
    res.groups = { &m_GroupsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
    res.objectCount = m_ObjectCount;
    res.groupCount = m_GroupCount;

    for (uint32_t v = 0; v < kViewCount; ++v)
    {
        res.views[v].visibleInstances = { &m_Views[v].visibleInstances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true };
        res.views[v].instanceCounts = { &m_Views[v].instanceCounts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true };
    }

    if (m_Geometry == GeometryPipeline::Meshlet)
    {
        res.itemIndices = &m_ItemIndices;
        m_Mesh->GetDiagnosticResources(res);
    }
    else
        m_Indexed->GetDiagnosticResources(res);
    return res;
}

void GpuDrivenRenderer::EndVerification()
{
    if (m_Geometry == GeometryPipeline::Meshlet)
        m_Mesh->EndVerification();
}
