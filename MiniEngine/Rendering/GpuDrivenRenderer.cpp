#include "GpuDrivenRenderer.h"

#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/EngineProfiling.h"
#include "../Core/Math/Frustum.h"
#include "../Core/UploadBuffer.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <unordered_map>

using namespace Math;
using namespace Graphics;

namespace
{
    constexpr uint32_t kThreadsPerGroup = 64u;
    constexpr uint32_t kMaxGroupsPerDispatch = 65535u;
    constexpr uint32_t kMaxItemsPerDispatch = kMaxGroupsPerDispatch * kThreadsPerGroup;
    constexpr uint32_t kPassCount = static_cast<uint32_t>(Renderer::Pass::Count);

    struct alignas(16) CullConstants
    {
        uint32_t objectCount;
        uint32_t dispatchBase;
        uint32_t forceAll;
        uint32_t reserved;
        float viewCols[4][4];
        float frustumPlanes[6][4];
    };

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

    struct GroupKey
    {
        const Model* model = nullptr;
        uint32_t vbOffset = 0;
        uint32_t vbSize = 0;
        uint32_t vbStride = 0;
        uint32_t vbDepthOffset = 0;
        uint32_t vbDepthSize = 0;
        uint32_t ibOffset = 0;
        uint32_t ibSize = 0;
        uint32_t ibFormat = 0;
        uint32_t psoDepth = 0;
        uint32_t psoOpaque = 0;
        uint32_t psoShadow = 0;
        std::vector<Mesh::Draw> draws;

        bool operator==(const GroupKey& other) const
        {
            if (model != other.model ||
                vbOffset != other.vbOffset ||
                vbSize != other.vbSize ||
                vbStride != other.vbStride ||
                vbDepthOffset != other.vbDepthOffset ||
                vbDepthSize != other.vbDepthSize ||
                ibOffset != other.ibOffset ||
                ibSize != other.ibSize ||
                ibFormat != other.ibFormat ||
                psoDepth != other.psoDepth ||
                psoOpaque != other.psoOpaque ||
                psoShadow != other.psoShadow ||
                draws.size() != other.draws.size())
            {
                return false;
            }

            for (size_t i = 0; i < draws.size(); ++i)
            {
                if (draws[i].primCount != other.draws[i].primCount ||
                    draws[i].startIndex != other.draws[i].startIndex ||
                    draws[i].baseVertex != other.draws[i].baseVertex)
                {
                    return false;
                }
            }
            return true;
        }
    };

    struct GroupKeyHash
    {
        static void HashCombine(size_t& seed, size_t value)
        {
            seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2);
        }

        size_t operator()(const GroupKey& key) const
        {
            size_t seed = std::hash<const Model*>{}(key.model);
            HashCombine(seed, key.vbOffset);
            HashCombine(seed, key.vbSize);
            HashCombine(seed, key.vbStride);
            HashCombine(seed, key.vbDepthOffset);
            HashCombine(seed, key.vbDepthSize);
            HashCombine(seed, key.ibOffset);
            HashCombine(seed, key.ibSize);
            HashCombine(seed, key.ibFormat);
            HashCombine(seed, key.psoDepth);
            HashCombine(seed, key.psoOpaque);
            HashCombine(seed, key.psoShadow);
            for (const Mesh::Draw& draw : key.draws)
            {
                HashCombine(seed, draw.primCount);
                HashCombine(seed, draw.startIndex);
                HashCombine(seed, draw.baseVertex);
            }
            return seed;
        }
    };

    struct GroupBuilder
    {
        const Model* model = nullptr;
        const Mesh* representative = nullptr;
        uint32_t passPSO[kPassCount] = {};
        std::vector<GpuObject> members;
    };

    struct TemplateRow
    {
        uint32_t psoID = 0;
        uint32_t groupID = 0;
        uint32_t drawIndex = 0;
        IndirectDrawCommand command = {};
    };

    bool IsModelSkinned(const Model& model)
    {
        if (model.m_NumJoints > 0)
            return true;

        bool hasSkinnedMesh = false;
        model.ForEachMesh([&](const Mesh& mesh)
        {
            if (mesh.numJoints > 0 || (mesh.psoFlags & PSOFlags::kHasSkin) != 0)
                hasSkinnedMesh = true;
        });
        return hasSkinnedMesh;
    }

    bool FitsUint32ByteSize(uint64_t elementCount, uint64_t elementSize)
    {
        if (elementCount == 0)
            return true;
        if (elementCount > UINT32_MAX || elementSize > UINT32_MAX)
            return false;
        return elementCount <= (static_cast<uint64_t>(UINT32_MAX) / elementSize);
    }

    IndirectDrawCommand PackIndirectCommandTemplate(
        uint32_t visibleBase,
        D3D12_GPU_VIRTUAL_ADDRESS dataBufferVA,
        const Mesh& mesh,
        const Mesh::Draw& draw,
        Renderer::Pass pass)
    {
        IndirectDrawCommand cmd = {};
        cmd.words[IndirectDrawCommand::kWordVisibleBase] = visibleBase;

        D3D12_VERTEX_BUFFER_VIEW vbv = {};
        if (pass == Renderer::Pass::Opaque)
        {
            vbv.BufferLocation = dataBufferVA + mesh.vbOffset;
            vbv.SizeInBytes = mesh.vbSize;
            vbv.StrideInBytes = mesh.vbStride;
        }
        else
        {
            vbv.BufferLocation = dataBufferVA + mesh.vbDepthOffset;
            vbv.SizeInBytes = mesh.vbDepthSize;
            vbv.StrideInBytes = mesh.GetDepthVertexStride();
        }

        D3D12_INDEX_BUFFER_VIEW ibv = {};
        ibv.BufferLocation = dataBufferVA + mesh.ibOffset;
        ibv.SizeInBytes = mesh.ibSize;
        ibv.Format = static_cast<DXGI_FORMAT>(mesh.ibFormat);

        D3D12_DRAW_INDEXED_ARGUMENTS drawArgs = {};
        drawArgs.IndexCountPerInstance = draw.primCount;
        drawArgs.InstanceCount = 0u; // Filled per frame by BuildDrawCommandsCS
        drawArgs.StartIndexLocation = draw.startIndex;
        drawArgs.BaseVertexLocation = static_cast<INT>(draw.baseVertex);
        drawArgs.StartInstanceLocation = 0u;

        std::memcpy(&cmd.words[IndirectDrawCommand::kWordVbv], &vbv, sizeof(vbv));
        std::memcpy(&cmd.words[IndirectDrawCommand::kWordIbv], &ibv, sizeof(ibv));
        std::memcpy(&cmd.words[IndirectDrawCommand::kWordDrawArgs], &drawArgs, sizeof(drawArgs));
        return cmd;
    }

    void CreateStaticBuffer(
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

    void StoreVector4(float dst[4], Vector4 v)
    {
        DirectX::XMStoreFloat4(reinterpret_cast<DirectX::XMFLOAT4*>(dst), v);
    }

    bool ValidateGpuMeshContract(
        const Model& model,
        const Mesh& mesh,
        uint32_t instanceTransformBase,
        uint32_t totalNodeCount,
        std::wstring& errorOut)
    {
        if (mesh.numDraws == 0)
        {
            errorOut = L"Encountered a mesh with zero draw ranges during GPU scene initialization.";
            return false;
        }
        if (mesh.meshCBV >= model.m_NumNodes ||
            static_cast<uint64_t>(instanceTransformBase) + mesh.meshCBV >= totalNodeCount)
        {
            errorOut = L"Mesh transform index out of SceneTransforms range.";
            return false;
        }
        if (mesh.materialCBV >= model.m_GpuMaterials.size())
        {
            errorOut = L"Mesh material index out of Model GpuMaterial table range.";
            return false;
        }
        if (static_cast<size_t>(mesh.pso) + 1u >= Renderer::sm_PSOs.size())
        {
            errorOut = L"Mesh CPU PSO index is uninitialized or out of range.";
            return false;
        }
        if (model.m_DataBuffer.GetResource() == nullptr)
        {
            errorOut = L"Model geometry GPU buffer is missing.";
            return false;
        }
        return true;
    }

    bool BuildPassTemplatesAndBatches(
        const std::vector<GroupBuilder>& groupBuilders,
        const std::vector<InstanceGroup>& groups,
        std::vector<DrawItem>& outDrawItems,
        std::vector<BinRange>& outBinRanges,
        std::vector<IndirectDrawCommand>& outTemplates,
        std::vector<PipelineBatch>& outBatches,
        Renderer::Pass pass,
        std::wstring& unavailableReasonOut)
    {
        const uint32_t passIdx = static_cast<uint32_t>(pass);
        std::vector<TemplateRow> rows;

        for (uint32_t g = 0; g < static_cast<uint32_t>(groupBuilders.size()); ++g)
        {
            const GroupBuilder& builder = groupBuilders[g];
            const Mesh& rep = *builder.representative;
            const D3D12_GPU_VIRTUAL_ADDRESS dataVA = builder.model->m_DataBuffer.GetGpuVirtualAddress();
            const uint32_t psoID = builder.passPSO[passIdx];

            for (uint32_t drawIdx = 0; drawIdx < rep.numDraws; ++drawIdx)
            {
                TemplateRow row;
                row.psoID = psoID;
                row.groupID = g;
                row.drawIndex = drawIdx;
                row.command = PackIndirectCommandTemplate(groups[g].firstObject, dataVA, rep, rep.draw[drawIdx], pass);
                rows.push_back(row);
            }
        }

        std::sort(rows.begin(), rows.end(), [](const TemplateRow& a, const TemplateRow& b)
        {
            if (a.psoID != b.psoID) return a.psoID < b.psoID;
            if (a.groupID != b.groupID) return a.groupID < b.groupID;
            return a.drawIndex < b.drawIndex;
        });

        const uint64_t templateCount = rows.size();
        if (!FitsUint32ByteSize(templateCount, sizeof(IndirectDrawCommand)) ||
            !FitsUint32ByteSize(templateCount, sizeof(DrawItem)))
        {
            unavailableReasonOut = L"Pass command template table exceeds 32-bit byte-addressing limits.";
            return false;
        }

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

        if (!FitsUint32ByteSize(outBinRanges.size(), sizeof(BinRange)))
        {
            unavailableReasonOut = L"Pass bin range table exceeds 32-bit byte-addressing limits.";
            return false;
        }

        return true;
    }
}

bool GpuDrivenRenderer::Initialize(const Scene& scene, const SceneTransforms& transforms, std::wstring& errorOut)
{
    Shutdown();

    if (!Renderer::SupportsGpuDrawing(&m_UnavailableReason))
        return true;

    const uint32_t instanceCount = scene.GetInstanceCount();
    if (transforms.transformBase.size() != instanceCount)
    {
        errorOut = L"SceneTransforms layout does not match Scene instance count.";
        return false;
    }

    std::unordered_map<const Model*, uint32_t> modelMaterialBase;
    std::vector<GpuMaterial> materials;
    std::unordered_map<GroupKey, uint32_t, GroupKeyHash> groupTable;
    std::vector<GroupBuilder> groupBuilders;

    for (uint32_t instanceIdx = 0; instanceIdx < instanceCount; ++instanceIdx)
    {
        const ModelInstance& instance = scene.GetInstance(instanceIdx);
        const Model* model = instance.GetModel();
        if (model == nullptr || model->m_NumMeshes == 0)
            continue;

        if (IsModelSkinned(*model))
        {
            model->ForEachMesh([&](const Mesh& mesh)
            {
                m_CpuSubset.push_back({ instanceIdx, &mesh });
            });
            continue;
        }

        const uint32_t instanceTransformBase = transforms.transformBase[instanceIdx];
        bool contractFailed = false;

        model->ForEachMesh([&](const Mesh& mesh)
        {
            if (contractFailed)
                return;

            if ((mesh.psoFlags & PSOFlags::kAlphaBlend) != 0)
            {
                m_CpuSubset.push_back({ instanceIdx, &mesh });
                return;
            }

            if (!ValidateGpuMeshContract(*model, mesh, instanceTransformBase, transforms.totalNodeCount, errorOut))
            {
                contractFailed = true;
                return;
            }

            uint32_t matBase = 0;
            auto matIt = modelMaterialBase.find(model);
            if (matIt == modelMaterialBase.end())
            {
                matBase = static_cast<uint32_t>(materials.size());
                modelMaterialBase.emplace(model, matBase);
                materials.insert(materials.end(), model->m_GpuMaterials.begin(), model->m_GpuMaterials.end());
            }
            else
            {
                matBase = matIt->second;
            }

            const uint32_t psoDepth = Renderer::ResolveGpuPSO(Renderer::Pass::Depth, mesh);
            const uint32_t psoOpaque = Renderer::ResolveGpuPSO(Renderer::Pass::Opaque, mesh);
            const uint32_t psoShadow = Renderer::ResolveGpuPSO(Renderer::Pass::Shadow, mesh);

            GroupKey key;
            key.model = model;
            key.vbOffset = mesh.vbOffset;
            key.vbSize = mesh.vbSize;
            key.vbStride = mesh.vbStride;
            key.vbDepthOffset = mesh.vbDepthOffset;
            key.vbDepthSize = mesh.vbDepthSize;
            key.ibOffset = mesh.ibOffset;
            key.ibSize = mesh.ibSize;
            key.ibFormat = mesh.ibFormat;
            key.psoDepth = psoDepth;
            key.psoOpaque = psoOpaque;
            key.psoShadow = psoShadow;
            key.draws.assign(mesh.draw, mesh.draw + mesh.numDraws);

            uint32_t groupID = 0;
            auto groupIt = groupTable.find(key);
            if (groupIt == groupTable.end())
            {
                groupID = static_cast<uint32_t>(groupBuilders.size());
                groupTable.emplace(std::move(key), groupID);

                GroupBuilder builder;
                builder.model = model;
                builder.representative = &mesh;
                builder.passPSO[static_cast<uint32_t>(Renderer::Pass::Depth)] = psoDepth;
                builder.passPSO[static_cast<uint32_t>(Renderer::Pass::Opaque)] = psoOpaque;
                builder.passPSO[static_cast<uint32_t>(Renderer::Pass::Shadow)] = psoShadow;
                groupBuilders.push_back(std::move(builder));
            }
            else
            {
                groupID = groupIt->second;
            }

            GpuObject obj = {};
            std::memcpy(obj.localSphere, mesh.bounds, sizeof(obj.localSphere));
            obj.transformIndex = instanceTransformBase + mesh.meshCBV;
            obj.materialIndex = matBase + mesh.materialCBV;
            obj.groupID = groupID;
            obj.reserved = 0u;
            groupBuilders[groupID].members.push_back(obj);
        });

        if (contractFailed)
        {
            Shutdown();
            return false;
        }
    }

    if (groupBuilders.empty())
    {
        m_CpuSubset.clear();
        m_UnavailableReason = L"Scene contains no supported opaque or alpha-test geometry for GPU drawing.";
        return true;
    }

    uint64_t totalObjects = 0;
    for (const GroupBuilder& builder : groupBuilders)
        totalObjects += builder.members.size();

    if (!FitsUint32ByteSize(totalObjects, sizeof(GpuObject)) ||
        !FitsUint32ByteSize(groupBuilders.size(), sizeof(InstanceGroup)) ||
        !FitsUint32ByteSize(materials.size(), sizeof(GpuMaterial)) ||
        !FitsUint32ByteSize(transforms.totalNodeCount, sizeof(MeshConstants)))
    {
        Shutdown();
        m_UnavailableReason = L"Scene GPU-driven tables exceed 32-bit byte-addressing limits.";
        return true;
    }

    std::vector<GpuObject> objects;
    std::vector<InstanceGroup> groups;
    objects.reserve(static_cast<size_t>(totalObjects));
    groups.reserve(groupBuilders.size());

    for (const GroupBuilder& builder : groupBuilders)
    {
        InstanceGroup group = {};
        group.firstObject = static_cast<uint32_t>(objects.size());
        group.objectCount = static_cast<uint32_t>(builder.members.size());
        groups.push_back(group);
        objects.insert(objects.end(), builder.members.begin(), builder.members.end());
    }

    PassBuildData passData[kPassCount];
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        std::wstring reason;
        if (!BuildPassTemplatesAndBatches(
                groupBuilders,
                groups,
                passData[p].drawItems,
                passData[p].binRanges,
                passData[p].templates,
                passData[p].batches,
                static_cast<Renderer::Pass>(p),
                reason))
        {
            Shutdown();
            m_UnavailableReason = std::move(reason);
            return true;
        }
    }

    CreateGpuResources(objects, groups, materials, passData);
    m_Available = true;
    m_UnavailableReason.clear();
    return true;
}

void GpuDrivenRenderer::CreateGpuResources(
    const std::vector<GpuObject>& objects,
    const std::vector<InstanceGroup>& groups,
    const std::vector<GpuMaterial>& materials,
    PassBuildData passData[kPassCount])
{
    m_ObjectCount = static_cast<uint32_t>(objects.size());
    m_GroupCount = static_cast<uint32_t>(groups.size());

    CreateStaticBuffer(m_ObjectsBuffer, L"GPU Objects", m_ObjectCount, sizeof(GpuObject), objects.data());
    CreateStaticBuffer(m_GroupsBuffer, L"GPU Groups", m_GroupCount, sizeof(InstanceGroup), groups.data());
    CreateStaticBuffer(m_MaterialsBuffer, L"GPU Materials",
        static_cast<uint32_t>(materials.size()), sizeof(GpuMaterial), materials.data());

    const wchar_t* viewNames[kViewCount] = { L"Main", L"Shadow" };
    for (uint32_t v = 0; v < kViewCount; ++v)
    {
        m_Views[v].visibleIDs.Create(std::wstring(L"GPU VisibleIDs ") + viewNames[v], m_ObjectCount, sizeof(uint32_t));
        m_Views[v].instanceCounts.Create(std::wstring(L"GPU InstanceCounts ") + viewNames[v], m_GroupCount, sizeof(uint32_t));
    }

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

    m_CommandSignature = std::make_unique<CommandSignature>(4);
    (*m_CommandSignature)[0].Constant(Renderer::kGpuVisibleBase, 0, 1);
    (*m_CommandSignature)[1].VertexBufferView(0);
    (*m_CommandSignature)[2].IndexBufferView();
    (*m_CommandSignature)[3].DrawIndexed();
    m_CommandSignature->Finalize(&Renderer::GetGpuGraphicsRoot());
}

void GpuDrivenRenderer::Shutdown()
{
    m_CommandSignature.reset();
    m_CpuSubset.clear();

    for (uint32_t p = 0; p < kPassCount; ++p)
        m_Passes[p].Destroy();

    for (uint32_t v = 0; v < kViewCount; ++v)
        m_Views[v].Destroy();

    m_ObjectsBuffer.Destroy();
    m_GroupsBuffer.Destroy();
    m_MaterialsBuffer.Destroy();

    m_ObjectCount = 0;
    m_GroupCount = 0;
    m_Available = false;
    m_UnavailableReason.clear();
}

DrawingMode GpuDrivenRenderer::ResolveMode(DrawingMode requested, bool separateZPass, std::wstring* reasonOut) const
{
    if (reasonOut != nullptr)
        reasonOut->clear();

    if (requested == DrawingMode::CPU)
        return DrawingMode::CPU;

    if (!m_Available)
    {
        if (reasonOut != nullptr)
            *reasonOut = m_UnavailableReason.empty() ? L"GPU-driven renderer is not initialized." : m_UnavailableReason;
        return DrawingMode::CPU;
    }

    if (!separateZPass)
    {
        if (reasonOut != nullptr)
            *reasonOut = L"Renderer/Separate Z Pass is disabled.";
        return DrawingMode::CPU;
    }

    return requested;
}

void GpuDrivenRenderer::SubmitCpuSubset(
    Renderer::MeshSorter& sorter,
    const Scene& scene,
    const SceneTransforms& transforms,
    bool shadow) const
{
    if (m_CpuSubset.empty() || transforms.totalNodeCount == 0)
        return;

    for (const CpuSubsetEntry& entry : m_CpuSubset)
    {
        if (shadow && (entry.mesh->psoFlags & PSOFlags::kAlphaBlend) != 0)
            continue;

        const ModelInstance& instance = scene.GetInstance(entry.instanceIndex);
        const Model* model = instance.GetModel();
        if (model == nullptr)
            continue;

        Renderer::SubmitMesh(
            sorter,
            *model,
            *entry.mesh,
            transforms.GetInstanceGpuAddress(entry.instanceIndex),
            instance.GetNodeWorldTransforms(),
            instance.GetSkeleton());
    }
}

void GpuDrivenRenderer::DispatchCull(
    GraphicsContext& gfxContext,
    View viewIndex,
    const BaseCamera& camera,
    const SceneTransforms& transforms,
    bool forceAll)
{
    if (!m_Available || m_ObjectCount == 0 || m_GroupCount == 0)
        return;

    ViewBuffers& view = m_Views[viewIndex];

    gfxContext.FillBuffer(view.instanceCounts, 0, 0u, static_cast<size_t>(m_GroupCount) * sizeof(uint32_t));
    gfxContext.TransitionResource(view.instanceCounts, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.TransitionResource(view.visibleIDs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.FlushResourceBarriers();

    ComputeContext& compute = gfxContext.GetComputeContext();
    const ComputePSO& cullPSO = Renderer::GetCullPSO();
    compute.SetRootSignature(cullPSO.GetRootSignature());
    compute.SetPipelineState(cullPSO);
    compute.SetBufferSRV(Renderer::kCullObjectsSRV, m_ObjectsBuffer);
    compute.SetBufferSRV(Renderer::kCullGroupsSRV, m_GroupsBuffer);
    compute.SetBufferSRV(Renderer::kCullTransformsSRV, transforms.gpuBuffer);
    compute.SetBufferUAV(Renderer::kCullVisibleIDsUAV, view.visibleIDs);
    compute.SetBufferUAV(Renderer::kCullInstanceCountsUAV, view.instanceCounts);

    CullConstants constants = {};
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
        }

        constants.dispatchBase = base;
        const uint32_t count = std::min(m_ObjectCount - base, kMaxItemsPerDispatch);
        const uint32_t groupCount = (count + kThreadsPerGroup - 1u) / kThreadsPerGroup;
        compute.SetDynamicConstantBufferView(Renderer::kCullConstantsCBV, sizeof(constants), &constants);
        compute.Dispatch(groupCount, 1, 1);
    }

    gfxContext.TransitionResource(view.visibleIDs, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gfxContext.TransitionResource(view.instanceCounts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    gfxContext.FlushResourceBarriers();
}

void GpuDrivenRenderer::DispatchBuild(GraphicsContext& gfxContext, Renderer::Pass passId, View viewIndex)
{
    PassBuffers& pass = m_Passes[static_cast<uint32_t>(passId)];
    if (!m_Available || pass.templateCount == 0 || pass.batches.empty())
        return;

    ViewBuffers& view = m_Views[viewIndex];

    gfxContext.FillBuffer(pass.commandCountsBuffer, 0, 0u, pass.batches.size() * sizeof(uint32_t));
    gfxContext.TransitionResource(pass.commandCountsBuffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.TransitionResource(pass.argsBuffer, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    gfxContext.FlushResourceBarriers();

    ComputeContext& compute = gfxContext.GetComputeContext();
    const ComputePSO& buildPSO = Renderer::GetBuildPSO();
    compute.SetRootSignature(buildPSO.GetRootSignature());
    compute.SetPipelineState(buildPSO);
    compute.SetBufferSRV(Renderer::kBuildDrawItemsSRV, pass.drawItemsBuffer);
    compute.SetBufferSRV(Renderer::kBuildBinRangesSRV, pass.binRangesBuffer);
    compute.SetBufferSRV(Renderer::kBuildTemplatesSRV, pass.templatesBuffer);
    compute.SetBufferSRV(Renderer::kBuildInstanceCountsSRV, view.instanceCounts);
    compute.SetBufferUAV(Renderer::kBuildArgsUAV, pass.argsBuffer);
    compute.SetBufferUAV(Renderer::kBuildCommandCountsUAV, pass.commandCountsBuffer);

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
        compute.SetDynamicConstantBufferView(Renderer::kBuildConstantsCBV, sizeof(constants), &constants);
        compute.Dispatch(groupCount, 1, 1);
    }

    gfxContext.TransitionResource(pass.argsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    gfxContext.TransitionResource(pass.commandCountsBuffer, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    gfxContext.FlushResourceBarriers();
}

void GpuDrivenRenderer::PrepareMain(
    GraphicsContext& gfxContext,
    const BaseCamera& camera,
    const SceneTransforms& transforms,
    DrawingMode mode,
    bool needColor)
{
    if (!m_Available || mode == DrawingMode::CPU)
        return;

    const bool forceAll = (mode == DrawingMode::IndirectAll);

    {
        ScopedTimer _prof(L"GPU Cull Main", gfxContext);
        DispatchCull(gfxContext, kViewMain, camera, transforms, forceAll);
    }
    {
        ScopedTimer _prof(L"GPU Build Depth", gfxContext);
        DispatchBuild(gfxContext, Renderer::Pass::Depth, kViewMain);
    }
    if (needColor)
    {
        ScopedTimer _prof(L"GPU Build Opaque", gfxContext);
        DispatchBuild(gfxContext, Renderer::Pass::Opaque, kViewMain);
    }
}

void GpuDrivenRenderer::PrepareShadow(
    GraphicsContext& gfxContext,
    const BaseCamera& shadowCamera,
    const SceneTransforms& transforms,
    DrawingMode mode)
{
    if (!m_Available || mode == DrawingMode::CPU)
        return;

    const bool forceAll = (mode == DrawingMode::IndirectAll);

    {
        ScopedTimer _prof(L"GPU Cull Shadow", gfxContext);
        DispatchCull(gfxContext, kViewShadow, shadowCamera, transforms, forceAll);
    }
    {
        ScopedTimer _prof(L"GPU Build Shadow", gfxContext);
        DispatchBuild(gfxContext, Renderer::Pass::Shadow, kViewShadow);
    }
}

void GpuDrivenRenderer::Draw(
    GraphicsContext& gfxContext,
    Renderer::Pass passId,
    const BaseCamera& camera,
    const SceneTransforms& transforms,
    const GlobalConstants& globals)
{
    PassBuffers& pass = m_Passes[static_cast<uint32_t>(passId)];
    if (!m_Available || pass.batches.empty())
        return;

    const ViewBuffers& view = m_Views[GetViewForPass(passId)];

    Renderer::UpdateGlobalDescriptors();

    gfxContext.SetRootSignature(Renderer::GetGpuGraphicsRoot());
    gfxContext.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    // Clear IA slot 1 explicitly so meshes without UV0 cannot inherit stale vertex data.
    const D3D12_VERTEX_BUFFER_VIEW nullVB = {};
    gfxContext.SetVertexBuffer(1, nullVB);

    Renderer::BindGpuGraphicsDescriptorTables(gfxContext);

    GlobalConstants viewGlobals = globals;
    Renderer::FillViewConstants(viewGlobals, camera);
    gfxContext.SetDynamicConstantBufferView(Renderer::kGpuGlobalCBV, sizeof(GlobalConstants), &viewGlobals);

    gfxContext.SetBufferSRV(Renderer::kGpuObjectsSRV, m_ObjectsBuffer);
    gfxContext.SetBufferSRV(Renderer::kGpuTransformsSRV, transforms.gpuBuffer);
    gfxContext.SetBufferSRV(Renderer::kGpuVisibleIDsSRV, view.visibleIDs);
    gfxContext.SetBufferSRV(Renderer::kGpuMaterialsSRV, m_MaterialsBuffer);

    for (uint32_t b = 0; b < static_cast<uint32_t>(pass.batches.size()); ++b)
    {
        const PipelineBatch& bin = pass.batches[b];
        gfxContext.SetPipelineState(Renderer::GetGpuPSO(bin.psoID));
        gfxContext.ExecuteIndirect(
            *m_CommandSignature,
            pass.argsBuffer,
            static_cast<uint64_t>(sizeof(IndirectDrawCommand)) * bin.firstCommand,
            bin.capacity,
            &pass.commandCountsBuffer,
            static_cast<uint64_t>(sizeof(uint32_t)) * b);
    }
}

GpuDrivenRenderer::DiagnosticResources GpuDrivenRenderer::GetDiagnosticResources()
{
    DiagnosticResources res = {};
    if (!m_Available)
        return res;

    res.objects = { &m_ObjectsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
    res.groups = { &m_GroupsBuffer, D3D12_RESOURCE_STATE_GENERIC_READ, false };
    res.objectCount = m_ObjectCount;
    res.groupCount = m_GroupCount;

    for (uint32_t v = 0; v < kViewCount; ++v)
    {
        res.views[v].visibleIDs = { &m_Views[v].visibleIDs, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true };
        res.views[v].instanceCounts = { &m_Views[v].instanceCounts, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, true };
    }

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
