#include "GpuDrivenRenderer.h"

#include "MeshPipeline.h"
#include "MeshletSubmission.h"
#include "Renderer.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/CommandSignature.h"
#include "../Core/EngineProfiling.h"
#include "../Core/Math/Frustum.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <unordered_map>

#include "CompiledShaders/GpuDepthOnlyVS.h"
#include "CompiledShaders/GpuCutoutDepthVS.h"
#include "CompiledShaders/GpuCutoutDepthPS.h"
#include "CompiledShaders/GpuDefaultVS.h"
#include "CompiledShaders/GpuDefaultNoUV1VS.h"
#include "CompiledShaders/GpuDefaultNoTangentVS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1VS.h"
#include "CompiledShaders/GpuDefaultPS.h"
#include "CompiledShaders/GpuDefaultNoUV1PS.h"
#include "CompiledShaders/GpuDefaultNoTangentPS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/CullInstancesCS.h"
#include "CompiledShaders/CullMeshletInstancesCS.h"
#include "CompiledShaders/VerifyCullMeshletInstancesCS.h"
#include "CompiledShaders/BuildDrawCommandsCS.h"

using namespace Math;
using namespace Graphics;

namespace
{
    constexpr uint32_t kThreadsPerGroup = 64u;
    constexpr uint32_t kMaxGroupsPerDispatch = 65535u;
    constexpr uint32_t kMaxItemsPerDispatch = kMaxGroupsPerDispatch * kThreadsPerGroup;
    constexpr uint32_t kPassCount = static_cast<uint32_t>(kIndirectPasses.size());

    struct alignas(16) BuildConstants
    {
        uint32_t templateCount;
        uint32_t dispatchBase;
        uint32_t reserved0;
        uint32_t reserved1;
    };

    static_assert(sizeof(CullConstants) == 176, "CullConstants must be 176 bytes");
    static_assert(offsetof(CullConstants, viewCols) == 16, "CullConstants::viewCols offset mismatch");
    static_assert(offsetof(CullConstants, frustumPlanes) == 80, "CullConstants::frustumPlanes offset mismatch");
    static_assert(sizeof(BuildConstants) == 16, "BuildConstants must be 16 bytes");

    enum GpuGraphicsRootBindings
    {
        kGpuVisibleBase = 0,
        kGpuGlobalCBV = 1,
        kGpuObjectsSRV = 2,
        kGpuTransformsSRV = 3,
        kGpuVisibleIDsSRV = 4,
        kGpuMaterialsSRV = 5,
        kGpuTexturesTable = 6,
        kGpuSamplersTable = 7,
        kGpuCommonSRVsTable = 8,

        kNumGpuGraphicsRootBindings
    };

    enum GpuCullRootBindings
    {
        kCullConstantsCBV = 0,
        kCullObjectsSRV = 1,
        kCullGroupsSRV = 2,
        kCullTransformsSRV = 3,
        kCullVisibleIDsUAV = 4,
        kCullInstanceCountsUAV = 5,

        kNumGpuCullRootBindings,
        kMeshGroups = kNumGpuCullRootBindings, kMeshDepth, kMeshColor, kMeshObjectIDs, kMeshCullBindings
    };

    enum GpuBuildRootBindings
    {
        kBuildConstantsCBV = 0,
        kBuildDrawItemsSRV = 1,
        kBuildBinRangesSRV = 2,
        kBuildTemplatesSRV = 3,
        kBuildInstanceCountsSRV = 4,
        kBuildArgsUAV = 5,
        kBuildCommandCountsUAV = 6,

        kNumGpuBuildRootBindings
    };

    std::unique_ptr<RootSignature> s_GpuGraphicsRootSig;
    std::unique_ptr<RootSignature> s_CullRootSig, s_MeshCullRoot;
    std::unique_ptr<RootSignature> s_BuildRootSig;
    std::unique_ptr<ComputePSO> s_CullPSO, s_MeshletCullPSO, s_VerifyMeshCullPSO;
    std::unique_ptr<ComputePSO> s_BuildPSO;
    std::unique_ptr<CommandSignature> s_CommandSignature;
    std::map<MeshPipelineKey, uint32_t> s_PipelineIds;
    std::vector<GraphicsPSO> s_Pipelines;

    static_assert(INDIRECT_DRAW_VISIBLE_BASE_WORD * 4u == 0, "Invalid indirect constant offset");
    static_assert(INDIRECT_DRAW_VERTEX_VIEW_WORD * 4u == 4, "Invalid indirect VBV offset");
    static_assert(INDIRECT_DRAW_INDEX_VIEW_WORD * 4u == 20, "Invalid indirect IBV offset");
    static_assert(INDIRECT_DRAW_ARGUMENTS_WORD * 4u == 36, "Invalid indirect draw offset");
    static_assert(INDIRECT_DRAW_INSTANCE_COUNT_WORD * 4u == 40, "Invalid indirect instance count offset");
    static_assert(INDIRECT_DRAW_VERTEX_VIEW_WORD * 4u + sizeof(D3D12_VERTEX_BUFFER_VIEW) ==
        INDIRECT_DRAW_INDEX_VIEW_WORD * 4u, "Invalid indirect VBV layout");
    static_assert(INDIRECT_DRAW_INDEX_VIEW_WORD * 4u + sizeof(D3D12_INDEX_BUFFER_VIEW) ==
        INDIRECT_DRAW_ARGUMENTS_WORD * 4u, "Invalid indirect IBV layout");
    static_assert(INDIRECT_DRAW_ARGUMENTS_WORD * 4u + offsetof(D3D12_DRAW_INDEXED_ARGUMENTS, InstanceCount) ==
        INDIRECT_DRAW_INSTANCE_COUNT_WORD * 4u, "Invalid indirect count layout");
    static_assert(INDIRECT_DRAW_ARGUMENTS_WORD * 4u + sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) ==
        INDIRECT_DRAW_BYTE_STRIDE, "Invalid indirect draw layout");

    bool InitializeCull(bool meshlet)
    {
        auto& root = meshlet ? s_MeshCullRoot : s_CullRootSig;
        if (!root)
        {
            root = std::make_unique<RootSignature>(meshlet ? kMeshCullBindings : kNumGpuCullRootBindings, 0);
            (*root)[kCullConstantsCBV].InitAsConstantBuffer(0);
            (*root)[kCullObjectsSRV].InitAsBufferSRV(0);
            (*root)[kCullGroupsSRV].InitAsBufferSRV(1);
            (*root)[kCullTransformsSRV].InitAsBufferSRV(2);
            (*root)[kCullVisibleIDsUAV].InitAsBufferUAV(0);
            (*root)[kCullInstanceCountsUAV].InitAsBufferUAV(1);
            if (meshlet)
            {
                (*root)[kMeshGroups].InitAsBufferSRV(3);
                (*root)[kMeshDepth].InitAsBufferUAV(2);
                (*root)[kMeshColor].InitAsBufferUAV(3);
                (*root)[kMeshObjectIDs].InitAsBufferUAV(4);
            }
            root->Finalize(meshlet ? L"Meshlet Cull" : L"GpuCullRootSig");
        }
        auto& pso = meshlet ? s_MeshletCullPSO : s_CullPSO;
        if (!pso)
        {
            pso = std::make_unique<ComputePSO>(L"Renderer: Cull Instances CS");
            pso->SetRootSignature(*root);
            if (meshlet)
                pso->SetComputeShader(g_pCullMeshletInstancesCS, sizeof(g_pCullMeshletInstancesCS));
            else
                pso->SetComputeShader(g_pCullInstancesCS, sizeof(g_pCullInstancesCS));
            pso->Finalize();
        }
        if (meshlet && !s_VerifyMeshCullPSO)
        {
            s_VerifyMeshCullPSO = std::make_unique<ComputePSO>(L"Verify Meshlet Cull");
            s_VerifyMeshCullPSO->SetRootSignature(*root);
            s_VerifyMeshCullPSO->SetComputeShader(g_pVerifyCullMeshletInstancesCS, sizeof(g_pVerifyCullMeshletInstancesCS));
            s_VerifyMeshCullPSO->Finalize();
        }
        return pso->GetPipelineStateObject() && (!meshlet || s_VerifyMeshCullPSO->GetPipelineStateObject());
    }

    void InitializeDeviceResources()
    {
        if (s_CommandSignature)
            return;

        s_GpuGraphicsRootSig = std::make_unique<RootSignature>(kNumGpuGraphicsRootBindings, 3);
        Renderer::InitModelSamplers(*s_GpuGraphicsRootSig);
        (*s_GpuGraphicsRootSig)[kGpuVisibleBase].InitAsConstants(0, 1, D3D12_SHADER_VISIBILITY_VERTEX, 0);
        (*s_GpuGraphicsRootSig)[kGpuGlobalCBV].InitAsConstantBuffer(1, D3D12_SHADER_VISIBILITY_ALL, 0);
        (*s_GpuGraphicsRootSig)[kGpuObjectsSRV].InitAsBufferSRV(0, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*s_GpuGraphicsRootSig)[kGpuTransformsSRV].InitAsBufferSRV(1, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*s_GpuGraphicsRootSig)[kGpuVisibleIDsSRV].InitAsBufferSRV(2, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*s_GpuGraphicsRootSig)[kGpuMaterialsSRV].InitAsBufferSRV(3, D3D12_SHADER_VISIBILITY_PIXEL, 2);
        (*s_GpuGraphicsRootSig)[kGpuTexturesTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 1);
        (*s_GpuGraphicsRootSig)[kGpuSamplersTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 1);
        (*s_GpuGraphicsRootSig)[kGpuCommonSRVsTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, Renderer::kCommonTextureCount, D3D12_SHADER_VISIBILITY_PIXEL, 0);

        constexpr uint32_t kDirectTableMask =
            (1u << kGpuTexturesTable) | (1u << kGpuSamplersTable) | (1u << kGpuCommonSRVsTable);
        s_GpuGraphicsRootSig->Finalize(
            L"GpuDrivenGraphicsRootSig",
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            kDirectTableMask);

        s_BuildRootSig = std::make_unique<RootSignature>(kNumGpuBuildRootBindings, 0);
        (*s_BuildRootSig)[kBuildConstantsCBV].InitAsConstantBuffer(0);
        (*s_BuildRootSig)[kBuildDrawItemsSRV].InitAsBufferSRV(0);
        (*s_BuildRootSig)[kBuildBinRangesSRV].InitAsBufferSRV(1);
        (*s_BuildRootSig)[kBuildTemplatesSRV].InitAsBufferSRV(2);
        (*s_BuildRootSig)[kBuildInstanceCountsSRV].InitAsBufferSRV(3);
        (*s_BuildRootSig)[kBuildArgsUAV].InitAsBufferUAV(0);
        (*s_BuildRootSig)[kBuildCommandCountsUAV].InitAsBufferUAV(1);
        s_BuildRootSig->Finalize(L"GpuBuildRootSig");

        s_BuildPSO = std::make_unique<ComputePSO>(L"Renderer: Build Draw Commands CS");
        s_BuildPSO->SetRootSignature(*s_BuildRootSig);
        s_BuildPSO->SetComputeShader(g_pBuildDrawCommandsCS, sizeof(g_pBuildDrawCommandsCS));
        s_BuildPSO->Finalize();

        s_CommandSignature = std::make_unique<CommandSignature>(4);
        (*s_CommandSignature)[0].Constant(kGpuVisibleBase, 0, 1);
        (*s_CommandSignature)[1].VertexBufferView(0);
        (*s_CommandSignature)[2].IndexBufferView();
        (*s_CommandSignature)[3].DrawIndexed();
        s_CommandSignature->Finalize(s_GpuGraphicsRootSig.get());
    }

    uint32_t PassIndex(RenderPass pass)
    {
        return static_cast<uint32_t>(std::find(kIndirectPasses.begin(), kIndirectPasses.end(), pass) - kIndirectPasses.begin());
    }

    uint32_t ResolvePSO(const MeshPipelineKey& key)
    {
        const auto found = s_PipelineIds.find(key);
        if (found != s_PipelineIds.end())
            return found->second;

        GraphicsPSO pso(L"GPU mesh");
        pso.SetRootSignature(*s_GpuGraphicsRootSig);
        ConfigureMeshState(pso, key);
        ConfigureIndexedLayout(pso, key);

        if (key.shader == ShaderFamily::DepthOnly)
        {
            pso.SetVertexShader(g_pGpuDepthOnlyVS, sizeof(g_pGpuDepthOnlyVS));
        }
        else if (key.shader == ShaderFamily::CutoutDepth)
        {
            pso.SetVertexShader(g_pGpuCutoutDepthVS, sizeof(g_pGpuCutoutDepthVS));
            pso.SetPixelShader(g_pGpuCutoutDepthPS, sizeof(g_pGpuCutoutDepthPS));
        }
        else
        {
            const D3D12_SHADER_BYTECODE vertex[4] = {
                {g_pGpuDefaultNoTangentNoUV1VS, sizeof(g_pGpuDefaultNoTangentNoUV1VS)},
                {g_pGpuDefaultNoTangentVS, sizeof(g_pGpuDefaultNoTangentVS)},
                {g_pGpuDefaultNoUV1VS, sizeof(g_pGpuDefaultNoUV1VS)},
                {g_pGpuDefaultVS, sizeof(g_pGpuDefaultVS)},
            };
            const D3D12_SHADER_BYTECODE pixel[4] = {
                {g_pGpuDefaultNoTangentNoUV1PS, sizeof(g_pGpuDefaultNoTangentNoUV1PS)},
                {g_pGpuDefaultNoTangentPS, sizeof(g_pGpuDefaultNoTangentPS)},
                {g_pGpuDefaultNoUV1PS, sizeof(g_pGpuDefaultNoUV1PS)},
                {g_pGpuDefaultPS, sizeof(g_pGpuDefaultPS)},
            };
            const uint32_t variant = ColorShaderIndex(key.vertexFlags);
            pso.SetVertexShader(vertex[variant]);
            pso.SetPixelShader(pixel[variant]);
        }
        pso.Finalize();
        if (pso.GetPipelineStateObject() == nullptr)
            return kInvalidPipeline;
        const auto existing = std::find_if(s_Pipelines.begin(), s_Pipelines.end(), [&](const GraphicsPSO& entry)
        {
            return entry.GetPipelineStateObject() == pso.GetPipelineStateObject();
        });
        const uint32_t id = static_cast<uint32_t>(existing - s_Pipelines.begin());
        if (existing == s_Pipelines.end())
            s_Pipelines.push_back(std::move(pso));
        s_PipelineIds.emplace(key, id);
        return id;
    }

    struct GroupKey
    {
        uint32_t geometryIndex;
        std::array<uint32_t, kIndirectPasses.size()> passPSO;

        bool operator==(const GroupKey& rhs) const
        {
            return geometryIndex == rhs.geometryIndex && passPSO == rhs.passPSO;
        }
    };

    struct GroupKeyHash
    {
        size_t operator()(const GroupKey& key) const
        {
            size_t seed = key.geometryIndex;
            for (uint32_t pso : key.passPSO)
                seed ^= size_t(pso) + 0x9e3779b9u + (seed << 6) + (seed >> 2);
            return seed;
        }
    };

    struct GroupBuilder
    {
        GroupKey key;
        std::vector<GpuObject> members;
        std::vector<uint32_t> itemIndices;
    };

    struct TemplateRow
    {
        uint32_t psoID = 0;
        uint32_t groupID = 0;
        uint32_t drawIndex = 0;
        IndirectDrawCommand command = {};
    };

    bool FitsUint32ByteSize(uint64_t count, uint64_t stride)
    {
        return count <= UINT32_MAX / stride;
    }

    IndirectDrawCommand PackIndirectCommandTemplate(uint32_t visibleBase,
        const IndexedGeometry& geometry, const IndexedDraw& range, RenderPass pass)
    {
        IndirectDrawCommand cmd = {};
        cmd.words[INDIRECT_DRAW_VISIBLE_BASE_WORD] = visibleBase;
        const D3D12_VERTEX_BUFFER_VIEW& vbv = SelectVertexView(geometry, pass);
        const D3D12_DRAW_INDEXED_ARGUMENTS args = {
            range.primCount, 0, range.startIndex, static_cast<INT>(range.baseVertex), 0,
        };
        std::memcpy(&cmd.words[INDIRECT_DRAW_VERTEX_VIEW_WORD], &vbv, sizeof(vbv));
        std::memcpy(&cmd.words[INDIRECT_DRAW_INDEX_VIEW_WORD], &geometry.ib, sizeof(geometry.ib));
        std::memcpy(&cmd.words[INDIRECT_DRAW_ARGUMENTS_WORD], &args, sizeof(args));
        return cmd;
    }

    void StoreVector4(float dst[4], Vector4 v)
    {
        DirectX::XMStoreFloat4(reinterpret_cast<DirectX::XMFLOAT4*>(dst), v);
    }

    bool BuildPassTemplatesAndBatches(
        const IndexedGeometryResources& indexed,
        const std::vector<GroupBuilder>& groupBuilders,
        const std::vector<InstanceGroup>& groups,
        std::vector<DrawItem>& outDrawItems,
        std::vector<BinRange>& outBinRanges,
        std::vector<IndirectDrawCommand>& outTemplates,
        std::vector<PipelineBatch>& outBatches,
        RenderPass pass,
        std::wstring& unavailableReasonOut)
    {
        const uint32_t passIdx = PassIndex(pass);
        std::vector<TemplateRow> rows;

        for (uint32_t g = 0; g < static_cast<uint32_t>(groupBuilders.size()); ++g)
        {
            const GroupBuilder& builder = groupBuilders[g];
            const uint32_t psoID = builder.key.passPSO[passIdx];
            if (psoID == kInvalidPipeline)
                continue;
            const auto& geometry = indexed.geometries[builder.key.geometryIndex];
            if (!FitsUint32ByteSize(uint64_t(rows.size()) + geometry.draws.size(), INDIRECT_DRAW_BYTE_STRIDE))
            {
                unavailableReasonOut = L"Pass command template table exceeds 32-bit byte-addressing limits.";
                return false;
            }

            for (uint32_t drawIdx = 0; drawIdx < geometry.draws.size(); ++drawIdx)
            {
                TemplateRow row;
                row.psoID = psoID;
                row.groupID = g;
                row.drawIndex = drawIdx;
                row.command = PackIndirectCommandTemplate(groups[g].firstObject, geometry, geometry.draws[drawIdx], pass);
                rows.push_back(row);
            }
        }

        std::sort(rows.begin(), rows.end(), [](const TemplateRow& a, const TemplateRow& b)
        {
            if (a.psoID != b.psoID) return a.psoID < b.psoID;
            if (a.groupID != b.groupID) return a.groupID < b.groupID;
            return a.drawIndex < b.drawIndex;
        });

        const uint32_t templateCount = static_cast<uint32_t>(rows.size());
        outDrawItems.resize(static_cast<size_t>(templateCount));
        outTemplates.resize(static_cast<size_t>(templateCount));

        uint32_t runStart = 0;
        while (runStart < templateCount)
        {
            const uint32_t psoID = rows[runStart].psoID;
            uint32_t runEnd = runStart + 1u;
            while (runEnd < templateCount && rows[runEnd].psoID == psoID)
                ++runEnd;

            const uint32_t batchID = static_cast<uint32_t>(outBatches.size());
            const uint32_t capacity = runEnd - runStart;
            outBatches.push_back({ psoID, runStart, capacity });
            outBinRanges.push_back({ runStart, capacity });

            for (uint32_t i = runStart; i < runEnd; ++i)
            {
                outDrawItems[i] = { rows[i].groupID, batchID };
                outTemplates[i] = rows[i].command;
            }

            runStart = runEnd;
        }

        return true;
    }
}

void GpuDrivenRenderer::CreateStaticBuffer(
    ByteAddressBuffer& dest,
    const std::wstring& name,
    uint32_t elementCount,
    uint32_t elementSize,
    const void* initialData)
{
    ASSERT(elementCount > 0 && initialData != nullptr);
    const size_t totalBytes = static_cast<size_t>(elementCount) * elementSize;
    UploadBuffer upload;
    upload.Create(name + L" Upload", totalBytes);
    std::memcpy(upload.Map(), initialData, totalBytes);
    upload.Unmap();
    dest.Create(name, elementCount, elementSize, upload);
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

GpuInitResult GpuDrivenRenderer::Initialize(const RenderScene& data,
    const IndexedGeometryResources* indexed, const MeshletGeometryResources* meshlets,
    const std::vector<uint32_t>& candidates, std::wstring& reason)
{
    Shutdown();
    if (candidates.empty())
    {
        reason = L"Scene contains no supported opaque or alpha-test geometry for GPU drawing.";
        return GpuInitResult::Unavailable;
    }
    if (!FitsUint32ByteSize(candidates.size(), sizeof(GpuObject)))
    {
        reason = L"Scene GPU object table exceeds 32-bit byte-addressing limits.";
        return GpuInitResult::Unavailable;
    }

    if (!InitializeCull(meshlets != nullptr))
    {
        reason = L"Could not create the instance culling pipeline.";
        return GpuInitResult::Error;
    }

    std::unique_ptr<MeshletSubmission> mesh;
    if (meshlets)
    {
        if (meshlets->firstSRV == UINT32_MAX)
        {
            reason = L"Insufficient descriptors for the Meshlet model table.";
            return GpuInitResult::Unavailable;
        }
        mesh = std::make_unique<MeshletSubmission>(*meshlets);
    }
    else
    {
        InitializeDeviceResources();
        if (!s_CommandSignature->GetSignature() || !s_BuildPSO->GetPipelineStateObject())
        {
            reason = L"Could not create GPU indirect command or compute pipelines.";
            return GpuInitResult::Error;
        }
    }

    std::unordered_map<GroupKey, uint32_t, GroupKeyHash> groupTable;
    std::vector<GroupBuilder> builders;
    for (uint32_t itemIndex : candidates)
    {
        const RenderItem& item = data.items[itemIndex];
        const auto& geometry = data.geometries[item.geometryIndex];
        const RenderMaterial& material = data.materials[item.materialIndex];
        GroupKey key{item.geometryIndex, {}};
        key.passPSO.fill(kInvalidPipeline);
        for (uint32_t p = 0; p < kPassCount; ++p)
        {
            MeshPipelineKey pipeline;
            if (!SelectPipeline(kIndirectPasses[p], true, geometry.attributeFlags, material, pipeline))
                continue;
            key.passPSO[p] = mesh ? mesh->pipeline.Resolve(pipeline, geometry.attributeFlags, reason) : ResolvePSO(pipeline);
            if (key.passPSO[p] == kInvalidPipeline)
            {
                if (reason.empty())
                    reason = L"Could not create an indirect pipeline.";
                reason += L" Render item " + std::to_wstring(itemIndex) + L".";
                return GpuInitResult::Error;
            }
        }
        const auto result = groupTable.emplace(key, static_cast<uint32_t>(builders.size()));
        if (result.second)
            builders.push_back({key, {}, {}});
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
    std::vector<MeshletSubmission::GroupInfo> infos;
    objects.reserve(candidates.size());
    groups.reserve(builders.size());
    for (const GroupBuilder& builder : builders)
    {
        groups.push_back({static_cast<uint32_t>(objects.size()), static_cast<uint32_t>(builder.members.size())});
        objects.insert(objects.end(), builder.members.begin(), builder.members.end());
        if (mesh)
        {
            infos.push_back({builder.key.geometryIndex, 0, 0, builder.key.passPSO});
            mesh->itemIndices.insert(mesh->itemIndices.end(), builder.itemIndices.begin(), builder.itemIndices.end());
        }
    }

    PassBuildData passData[kPassCount];
    if (mesh)
    {
        const auto result = mesh->Initialize(infos, groups, objects, reason);
        if (result != GpuInitResult::Ready)
            return result;
        m_Mesh = std::move(mesh);
    }
    else
    {
        for (uint32_t p = 0; p < kPassCount; ++p)
        {
            auto& pass = passData[p];
            if (!BuildPassTemplatesAndBatches(*indexed, builders, groups, pass.drawItems, pass.binRanges,
                pass.templates, pass.batches, kIndirectPasses[p], reason))
                return GpuInitResult::Unavailable;
        }
    }

    CreateGpuResources(objects, groups, passData);
    m_Available = true;
    reason.clear();
    return GpuInitResult::Ready;
}

void GpuDrivenRenderer::CreateGpuResources(
    const std::vector<GpuObject>& objects,
    const std::vector<InstanceGroup>& groups,
    PassBuildData passData[kPassCount])
{
    m_ObjectCount = static_cast<uint32_t>(objects.size());
    m_GroupCount = static_cast<uint32_t>(groups.size());

    CreateStaticBuffer(m_ObjectsBuffer, L"GPU Objects", m_ObjectCount, sizeof(GpuObject), objects.data());
    CreateStaticBuffer(m_GroupsBuffer, L"GPU Groups", m_GroupCount, sizeof(InstanceGroup), groups.data());
    const wchar_t* viewNames[kViewCount] = { L"Main", L"Shadow" };
    for (uint32_t v = 0; v < kViewCount; ++v)
    {
        m_Views[v].visibleIDs.Create(std::wstring(L"GPU VisibleIDs ") + viewNames[v], m_ObjectCount,
            m_Mesh ? sizeof(MeshletSubmission::Instance) : sizeof(uint32_t));
        m_Views[v].instanceCounts.Create(std::wstring(L"GPU InstanceCounts ") + viewNames[v], m_GroupCount, sizeof(uint32_t));
    }

    if (m_Mesh)
        return;

    const wchar_t* passNames[kPassCount] = { L"Depth", L"Opaque", L"Shadow" };
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        PassBuffers& dst = m_Passes[p];
        dst.templateCount = static_cast<uint32_t>(passData[p].templates.size());
        dst.batches = std::move(passData[p].batches);

        if (dst.templateCount > 0)
        {
            const std::wstring prefix = std::wstring(L"GPU ") + passNames[p];
            CreateStaticBuffer(dst.drawItemsBuffer, prefix + L" DrawItems",
                dst.templateCount, sizeof(DrawItem), passData[p].drawItems.data());
            CreateStaticBuffer(dst.binRangesBuffer, prefix + L" BinRanges",
                static_cast<uint32_t>(passData[p].binRanges.size()), sizeof(BinRange), passData[p].binRanges.data());
            CreateStaticBuffer(dst.templatesBuffer, prefix + L" Templates",
                dst.templateCount, sizeof(IndirectDrawCommand), passData[p].templates.data());
            dst.argsBuffer.Create(prefix + L" Args", dst.templateCount, sizeof(IndirectDrawCommand));
            dst.commandCountsBuffer.Create(prefix + L" CommandCounts",
                static_cast<uint32_t>(dst.batches.size()), sizeof(uint32_t));
        }
    }

}

void GpuDrivenRenderer::Shutdown()
{
    m_Mesh.reset();
    for (uint32_t p = 0; p < kPassCount; ++p)
        m_Passes[p].Destroy();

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
    s_Pipelines.clear();
    s_PipelineIds.clear();
    s_CommandSignature.reset();
    s_BuildPSO.reset();
    s_CullPSO.reset();
    s_MeshletCullPSO.reset();
    s_VerifyMeshCullPSO.reset();
    s_MeshCullRoot.reset();
    s_BuildRootSig.reset();
    s_CullRootSig.reset();
    s_GpuGraphicsRootSig.reset();
}

void GpuDrivenRenderer::DispatchCull(
    GraphicsContext& gfxContext,
    View viewIndex,
    const BaseCamera& camera,
    const SceneTransforms& transforms,
    bool forceAll, CullConstants& constants, bool verify)
{
    if (!m_Available || m_ObjectCount == 0 || m_GroupCount == 0)
        return;

    ViewBuffers& view = m_Views[viewIndex];

    const uint32_t depth = viewIndex == kViewShadow ? uint32_t(RenderPass::Shadow) : uint32_t(RenderPass::Depth);
    const bool color = constants.passIndex == 1;
    const auto forMeshOutputs = [&](auto action)
    {
        if (!m_Mesh)
            return;
        action(m_Mesh->passes[depth]);
        if (color)
            action(m_Mesh->passes[size_t(RenderPass::Opaque)]);
    };
    forMeshOutputs([&](MeshletSubmission::Pass& pass)
    {
        gfxContext.CopyBufferRegion(pass.args, 0, pass.zero, 0, pass.zero.GetBufferSize());
        gfxContext.TransitionResource(pass.args, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    });
    if (m_Mesh && verify)
        gfxContext.TransitionResource(m_Mesh->objectIDs[viewIndex], D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.FillBuffer(view.instanceCounts, 0, 0u, static_cast<size_t>(m_GroupCount) * sizeof(uint32_t));
    gfxContext.TransitionResource(view.instanceCounts, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.TransitionResource(view.visibleIDs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.FlushResourceBarriers();

    ComputeContext& compute = gfxContext.GetComputeContext();
    const ComputePSO& cullPSO = m_Mesh ? (verify ? *s_VerifyMeshCullPSO : *s_MeshletCullPSO) : *s_CullPSO;
    compute.SetRootSignature(cullPSO.GetRootSignature());
    compute.SetPipelineState(cullPSO);
    compute.SetBufferSRV(kCullObjectsSRV, m_ObjectsBuffer);
    compute.SetBufferSRV(kCullGroupsSRV, m_GroupsBuffer);
    compute.SetBufferSRV(kCullTransformsSRV, transforms.buffer);
    compute.SetBufferUAV(kCullVisibleIDsUAV, view.visibleIDs);
    compute.SetBufferUAV(kCullInstanceCountsUAV, view.instanceCounts);

    if (m_Mesh)
    {
        compute.SetBufferSRV(kMeshGroups, m_Mesh->groupTable);
        compute.SetBufferUAV(kMeshDepth, m_Mesh->passes[depth].args);
        compute.SetBufferUAV(kMeshColor, m_Mesh->passes[color ? uint32_t(RenderPass::Opaque) : depth].args);
        if (verify)
            compute.SetBufferUAV(kMeshObjectIDs, m_Mesh->objectIDs[viewIndex]);
    }

    constants.objectCount = m_ObjectCount;
    constants.forceAll = forceAll ? 1u : 0u;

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
            compute.InsertUAVBarrier(view.visibleIDs);
            compute.InsertUAVBarrier(view.instanceCounts);
            forMeshOutputs([&](MeshletSubmission::Pass& pass) { compute.InsertUAVBarrier(pass.args); });
            if (m_Mesh && verify)
                compute.InsertUAVBarrier(m_Mesh->objectIDs[viewIndex]);
        }

        constants.dispatchBase = base;
        const uint32_t count = std::min(m_ObjectCount - base, kMaxItemsPerDispatch);
        const uint32_t groupCount = (count + kThreadsPerGroup - 1u) / kThreadsPerGroup;
        compute.SetDynamicConstantBufferView(kCullConstantsCBV, sizeof(constants), &constants);
        compute.Dispatch(groupCount, 1, 1);
    }

    forMeshOutputs([&](MeshletSubmission::Pass& pass)
    {
        gfxContext.TransitionResource(pass.args, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT |
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    });
    gfxContext.TransitionResource(view.visibleIDs, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gfxContext.TransitionResource(view.instanceCounts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gfxContext.FlushResourceBarriers();
}

void GpuDrivenRenderer::DispatchBuild(GraphicsContext& gfxContext, RenderPass passId, View viewIndex)
{
    PassBuffers& pass = m_Passes[PassIndex(passId)];
    if (!m_Available || pass.templateCount == 0 || pass.batches.empty())
        return;

    ViewBuffers& view = m_Views[viewIndex];

    gfxContext.FillBuffer(pass.commandCountsBuffer, 0, 0u, pass.batches.size() * sizeof(uint32_t));
    gfxContext.TransitionResource(pass.commandCountsBuffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.TransitionResource(pass.argsBuffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.FlushResourceBarriers();

    ComputeContext& compute = gfxContext.GetComputeContext();
    const ComputePSO& buildPSO = *s_BuildPSO;
    compute.SetRootSignature(buildPSO.GetRootSignature());
    compute.SetPipelineState(buildPSO);
    compute.SetBufferSRV(kBuildDrawItemsSRV, pass.drawItemsBuffer);
    compute.SetBufferSRV(kBuildBinRangesSRV, pass.binRangesBuffer);
    compute.SetBufferSRV(kBuildTemplatesSRV, pass.templatesBuffer);
    compute.SetBufferSRV(kBuildInstanceCountsSRV, view.instanceCounts);
    compute.SetBufferUAV(kBuildArgsUAV, pass.argsBuffer);
    compute.SetBufferUAV(kBuildCommandCountsUAV, pass.commandCountsBuffer);

    BuildConstants constants = {};
    constants.templateCount = pass.templateCount;

    for (uint32_t base = 0; base < pass.templateCount; base += kMaxItemsPerDispatch)
    {
        if (base > 0)
        {
            compute.InsertUAVBarrier(pass.argsBuffer);
            compute.InsertUAVBarrier(pass.commandCountsBuffer);
        }

        constants.dispatchBase = base;
        const uint32_t count = std::min(pass.templateCount - base, kMaxItemsPerDispatch);
        const uint32_t groupCount = (count + kThreadsPerGroup - 1u) / kThreadsPerGroup;
        compute.SetDynamicConstantBufferView(kBuildConstantsCBV, sizeof(constants), &constants);
        compute.Dispatch(groupCount, 1, 1);
    }

    gfxContext.TransitionResource(pass.argsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    gfxContext.TransitionResource(pass.commandCountsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    gfxContext.FlushResourceBarriers();
}

void GpuDrivenRenderer::Prepare(GraphicsContext& context, const RenderScene& data,
    const RenderView& view, const FrameOptions& options, bool verify)
{
    const bool shadow = view.id == ViewId::Shadow;
    const View viewIndex = shadow ? kViewShadow : kViewMain;
    if (m_Mesh && options.mode == DrawingMode::IndirectAll)
        return;
    {
        ScopedTimer _prof(shadow ? L"GPU Cull Shadow" : L"GPU Cull Main", context);
        CullConstants indexed = {};
        auto& constants = m_Mesh ? m_Mesh->constants[viewIndex] : indexed;
        constants.passIndex = shadow ? 2u : uint32_t(options.needColor);
        DispatchCull(context, viewIndex, view.camera, data.transforms, options.mode == DrawingMode::IndirectAll, constants, verify);
    }
    if (m_Mesh)
        return;

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const RenderPass pass = kIndirectPasses[p];
        if (GetViewForPass(pass) != viewIndex || (pass == RenderPass::Opaque && !options.needColor) ||
            m_Passes[p].templateCount == 0)
            continue;
        const wchar_t* timers[] = {L"GPU Build Depth", L"GPU Build Opaque", L"GPU Build Shadow"};
        ScopedTimer _prof(timers[p], context);
        DispatchBuild(context, pass, viewIndex);
    }
}

void GpuDrivenRenderer::Draw(GraphicsContext& context, const RenderScene& data,
    const RenderView& view, RenderPass passId, DrawingMode mode, bool verify)
{
    if (m_Mesh)
    {
        m_Mesh->Draw(context, m_Views[GetViewForPass(passId)].visibleIDs, data, view, passId, mode, verify);
        return;
    }

    PassBuffers& pass = m_Passes[PassIndex(passId)];
    if (pass.batches.empty())
        return;

    const ViewBuffers& buffers = m_Views[GetViewForPass(passId)];
    context.SetRootSignature(*s_GpuGraphicsRootSig);
    Renderer::BindSceneHeaps(context);
    context.SetDescriptorTable(kGpuTexturesTable, Renderer::TextureHandle(Renderer::kCommonTextureCount));
    context.SetDescriptorTable(kGpuSamplersTable, Renderer::SamplerHandle(0));
    context.SetDescriptorTable(kGpuCommonSRVsTable, Renderer::TextureHandle(0));
    context.SetDynamicConstantBufferView(kGpuGlobalCBV, sizeof(view.globals), &view.globals);
    context.SetBufferSRV(kGpuObjectsSRV, m_ObjectsBuffer);
    context.SetBufferSRV(kGpuTransformsSRV, data.transforms.buffer);
    context.SetBufferSRV(kGpuVisibleIDsSRV, buffers.visibleIDs);
    context.SetBufferSRV(kGpuMaterialsSRV, data.materialBuffer);
    context.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context.SetVertexBuffer(1, D3D12_VERTEX_BUFFER_VIEW{});

    for (uint32_t i = 0; i < pass.batches.size(); ++i)
    {
        const PipelineBatch& batch = pass.batches[i];
        context.SetPipelineState(s_Pipelines[batch.psoID]);
        context.ExecuteIndirect(*s_CommandSignature, pass.argsBuffer,
            uint64_t(batch.firstCommand) * INDIRECT_DRAW_BYTE_STRIDE, batch.capacity,
            &pass.commandCountsBuffer, uint64_t(i) * sizeof(uint32_t));
    }
}

bool GpuDrivenRenderer::BeginVerification(const FrameOptions& options)
{
    return !m_Mesh || m_Mesh->BeginVerification(options.needColor, options.mode == DrawingMode::GpuCull);
}

GpuDrivenRenderer::DiagnosticResources GpuDrivenRenderer::GetDiagnosticResources()
{
    DiagnosticResources res = {};
    if (!m_Available)
        return res;
    res.mesh = m_Mesh.get();

    res.objects = { &m_ObjectsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
    res.groups = { &m_GroupsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
    res.objectCount = m_ObjectCount;
    res.groupCount = m_GroupCount;

    for (uint32_t v = 0; v < kViewCount; ++v)
    {
        res.views[v].visibleIDs = { &m_Views[v].visibleIDs, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true };
        res.views[v].instanceCounts = { &m_Views[v].instanceCounts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true };
    }

    if (m_Mesh)
        return res;

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        res.passes[p].drawItems = { &m_Passes[p].drawItemsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
        res.passes[p].binRanges = { &m_Passes[p].binRangesBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
        res.passes[p].templates = { &m_Passes[p].templatesBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
        res.passes[p].args = { &m_Passes[p].argsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, true };
        res.passes[p].commandCounts = { &m_Passes[p].commandCountsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, true };
        res.passes[p].templateCount = m_Passes[p].templateCount;
        res.passes[p].batches = m_Passes[p].batches.empty() ? nullptr : m_Passes[p].batches.data();
        res.passes[p].batchCount = static_cast<uint32_t>(m_Passes[p].batches.size());
    }

    return res;
}
