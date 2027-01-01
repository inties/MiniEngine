#include "GpuDrivenDiagnostics.h"
#include "RenderScene.h"
#include "MeshletSubmission.h"

#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/CommandListManager.h"
#include "../Core/GraphicsCore.h"
#include "../Core/Utility.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>

using namespace Math;
using namespace Graphics;

HRESULT DiagnosticBuffer::TryCreate(const wchar_t* name, uint32_t count, uint32_t stride, D3D12_HEAP_TYPE heap)
{
    Destroy();
    const bool readback = heap == D3D12_HEAP_TYPE_READBACK;
    m_ElementCount = count;
    m_ElementSize = stride;
    m_BufferSize = size_t(count) * stride;
    m_ResourceFlags = readback ? D3D12_RESOURCE_FLAG_NONE : D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    m_UsageState = readback ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
    const auto desc = DescribeBuffer();
    const CD3DX12_HEAP_PROPERTIES props(heap);
    const HRESULT hr = g_Device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc,
        m_UsageState, nullptr, IID_PPV_ARGS(GetAddressOf()));
    if (FAILED(hr))
        return hr;
    m_pResource->SetName(name);
    m_GpuVirtualAddress = m_pResource->GetGPUVirtualAddress();
    if (!readback)
        CreateDerivedViews();
    return S_OK;
}

namespace
{
    constexpr uint32_t kPassCount = static_cast<uint32_t>(kIndirectPasses.size());

    void EmitDiagnosticLine(const std::wstring& line)
    {
        Utility::Print((line + L"\n").c_str());
        fwprintf(stderr, L"%ls\n", line.c_str());
        fflush(stderr);
    }

    const wchar_t* ViewName(uint32_t view)
    {
        return (view == GpuDrivenRenderer::kViewShadow) ? L"Shadow" : L"Main";
    }

    const wchar_t* PassName(RenderPass pass)
    {
        switch (pass)
        {
        case RenderPass::Depth: return L"Depth";
        case RenderPass::Opaque: return L"Opaque";
        case RenderPass::Shadow: return L"Shadow";
        default: return L"Unknown";
        }
    }

    bool HasValidDiagnosticBuffer(const GpuDrivenRenderer::DiagnosticResources::BufferEntry& src)
    {
        return src.buffer != nullptr && src.buffer->GetResource() != nullptr;
    }

    void CopyDiagnosticBuffer(
        bool& recorded,
        GraphicsContext& gfxContext,
        DiagnosticBuffer& dst,
        const wchar_t* name,
        const GpuDrivenRenderer::DiagnosticResources::BufferEntry& src,
        uint32_t elementCount,
        uint32_t elementSize)
    {
        ASSERT(elementCount > 0 && HasValidDiagnosticBuffer(src));
        if (!recorded || FAILED(dst.TryCreate(name, elementCount, elementSize, D3D12_HEAP_TYPE_READBACK)))
        {
            recorded = false;
            return;
        }
        const size_t byteSize = static_cast<size_t>(elementCount) * elementSize;
        if (src.requiresTransition)
        {
            gfxContext.TransitionResource(*src.buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, true);
            gfxContext.CopyBufferRegion(dst, 0, *src.buffer, 0, byteSize);
            gfxContext.TransitionResource(*src.buffer, src.restoreState, true);
        }
        else
        {
            gfxContext.CopyBufferRegion(dst, 0, *src.buffer, 0, byteSize);
        }
    }

    bool CompareIndirectCommandsLess(const IndirectDrawCommand& a, const IndirectDrawCommand& b)
    {
        return std::memcmp(a.words, b.words, sizeof(a.words)) < 0;
    }

    bool IndirectCommandsEqual(const IndirectDrawCommand& a, const IndirectDrawCommand& b)
    {
        return std::memcmp(a.words, b.words, sizeof(a.words)) == 0;
    }

    std::wstring FormatCommandWords(const IndirectDrawCommand& cmd)
    {
        std::wostringstream ss;
        ss << L"[vb=" << cmd.words[INDIRECT_DRAW_VISIBLE_BASE_WORD]
           << L", idxCount=" << cmd.words[INDIRECT_DRAW_ARGUMENTS_WORD]
           << L", instCount=" << cmd.words[INDIRECT_DRAW_INSTANCE_COUNT_WORD]
           << L", startIdx=" << cmd.words[INDIRECT_DRAW_ARGUMENTS_WORD + 2u]
           << L", baseVtx=" << static_cast<int32_t>(cmd.words[INDIRECT_DRAW_ARGUMENTS_WORD + 3u])
           << L", startInst=" << cmd.words[INDIRECT_DRAW_ARGUMENTS_WORD + 4u] << L"]";
        return ss.str();
    }

    struct ScopedReadbackMap
    {
        DiagnosticBuffer* buffer = nullptr;
        const void* data = nullptr;

        explicit ScopedReadbackMap(DiagnosticBuffer& buf)
        {
            if (buf.GetResource() != nullptr)
            {
                void* mapped = nullptr;
                const D3D12_RANGE range{0, buf.GetBufferSize()};
                if (SUCCEEDED(buf->Map(0, &range, &mapped)))
                {
                    buffer = &buf;
                    data = mapped;
                }
            }
        }

        ~ScopedReadbackMap()
        {
            if (buffer != nullptr)
            {
                const D3D12_RANGE written{0, 0};
                (*buffer)->Unmap(0, &written);
            }
        }

        template <typename T>
        const T* As() const
        {
            return reinterpret_cast<const T*>(data);
        }
    };

    struct FailureRecorder
    {
        bool passed = true;
        std::wstring firstError;

        void Fail(const std::wstring& msg)
        {
            if (passed)
            {
                passed = false;
                firstError = msg;
            }
        }
    };

    std::vector<AffineTransform> FlattenNodeWorldTransforms(const Scene& scene, const SceneTransforms& transforms)
    {
        std::vector<AffineTransform> allNodeWorlds(transforms.nodeCount, AffineTransform(kIdentity));
        const uint32_t instanceCount = scene.GetInstanceCount();
        for (uint32_t i = 0; i < instanceCount; ++i)
        {
            const ModelInstance& instance = scene.GetInstance(i);
            const Model* model = instance.GetModel();
            if (model == nullptr || model->m_NumNodes == 0)
                continue;
            const AffineTransform* nodeWorlds = instance.GetNodeWorldTransforms();
            const uint32_t base = transforms.base[i];
            for (uint32_t n = 0; n < model->m_NumNodes; ++n)
                allNodeWorlds[base + n] = nodeWorlds[n];
        }
        return allNodeWorlds;
    }

    void VerifyStaticGroups(
        const InstanceGroup* groups,
        uint32_t groupCount,
        uint32_t objectCount,
        FailureRecorder& failure)
    {
        uint64_t coveredObjects = 0;
        for (uint32_t g = 0; g < groupCount; ++g)
        {
            if (groups[g].firstObject != coveredObjects)
            {
                std::wostringstream ss;
                ss << L"Static group=" << g << L" firstObject mismatch: expected=" << coveredObjects
                   << L" actual=" << groups[g].firstObject;
                failure.Fail(ss.str());
                break;
            }
            coveredObjects += groups[g].objectCount;
        }
        if (coveredObjects != objectCount)
        {
            std::wostringstream ss;
            ss << L"Static group coverage mismatch: expected=" << objectCount << L" actual=" << coveredObjects;
            failure.Fail(ss.str());
        }
    }

    void VerifySingleView(
        uint32_t viewIdx,
        const BaseCamera& camera,
        DrawingMode effectiveMode,
        bool meshlet,
        const std::vector<AffineTransform>& allNodeWorlds,
        const GpuObject* objects,
        const InstanceGroup* groups,
        uint32_t objectCount,
        uint32_t groupCount,
        const uint32_t* gpuVisibleIDs,
        const uint32_t* gpuInstanceCounts,
        std::vector<std::vector<uint32_t>>& expectedVisibleOut,
        uint32_t& visibleInstancesOut,
        uint32_t& nonEmptyGroupsOut,
        FailureRecorder& failure)
    {
        expectedVisibleOut.assign(groupCount, {});
        visibleInstancesOut = 0;
        nonEmptyGroupsOut = 0;

        const AffineTransform viewMat(camera.GetViewMatrix());
        const Frustum& viewFrustum = camera.GetViewSpaceFrustum();

        for (uint32_t objID = 0; objID < objectCount; ++objID)
        {
            const GpuObject& obj = objects[objID];
            if (obj.groupID >= groupCount)
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" object=" << objID
                   << L" invalid groupID=" << obj.groupID << L" (groupCount=" << groupCount << L")";
                failure.Fail(ss.str());
                continue;
            }
            if (obj.transformIndex >= allNodeWorlds.size())
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" object=" << objID
                   << L" invalid transformIndex=" << obj.transformIndex;
                failure.Fail(ss.str());
                continue;
            }

            const InstanceGroup& grp = groups[obj.groupID];
            if (objID < grp.firstObject || objID >= grp.firstObject + grp.objectCount)
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" object=" << objID
                   << L" outside group=" << obj.groupID << L" range [" << grp.firstObject
                   << L", " << (grp.firstObject + grp.objectCount) << L")";
                failure.Fail(ss.str());
                continue;
            }

            const bool keep = (effectiveMode == DrawingMode::IndirectAll) ||
                (meshlet ? IntersectMeshletSphere : IntersectMeshSphere)(BoundingSphere(XMFLOAT4(obj.localSphere)),
                    allNodeWorlds[obj.transformIndex], viewMat, viewFrustum, nullptr);
            if (keep)
                expectedVisibleOut[obj.groupID].push_back(objID);
        }

        for (uint32_t g = 0; g < groupCount; ++g)
        {
            const InstanceGroup& grp = groups[g];
            const auto& expIDs = expectedVisibleOut[g];
            const uint32_t gpuCount = gpuInstanceCounts[g];

            visibleInstancesOut += gpuCount;
            if (gpuCount > 0)
                ++nonEmptyGroupsOut;

            if (gpuCount > grp.objectCount || gpuCount != static_cast<uint32_t>(expIDs.size()))
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" group=" << g
                   << L" InstanceCount mismatch: expected=" << expIDs.size()
                   << L" actual=" << gpuCount << L" (capacity=" << grp.objectCount << L")";
                failure.Fail(ss.str());
                continue;
            }

            if (gpuCount == 0)
                continue;

            if (static_cast<uint64_t>(grp.firstObject) + gpuCount > objectCount)
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" group=" << g
                   << L" VisibleID slice exceeds objectCount: first=" << grp.firstObject
                   << L" count=" << gpuCount << L" objectCount=" << objectCount;
                failure.Fail(ss.str());
                continue;
            }

            std::vector<uint32_t> actualIDs(gpuVisibleIDs + grp.firstObject, gpuVisibleIDs + grp.firstObject + gpuCount);
            for (uint32_t idx = 0; idx < gpuCount; ++idx)
            {
                const uint32_t id = actualIDs[idx];
                if (id < grp.firstObject || id >= grp.firstObject + grp.objectCount)
                {
                    std::wostringstream ss;
                    ss << L"View=" << ViewName(viewIdx) << L" group=" << g
                       << L" VisibleID out of group range at slot=" << idx
                       << L": actual=" << id << L" expectedRange=[" << grp.firstObject
                       << L", " << (grp.firstObject + grp.objectCount) << L")";
                    failure.Fail(ss.str());
                    break;
                }
            }

            std::sort(actualIDs.begin(), actualIDs.end());
            auto dupIt = std::adjacent_find(actualIDs.begin(), actualIDs.end());
            if (dupIt != actualIDs.end())
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" group=" << g
                   << L" duplicate VisibleID=" << *dupIt;
                failure.Fail(ss.str());
                continue;
            }

            if (actualIDs != expIDs)
            {
                uint32_t firstExp = 0, firstAct = 0;
                for (size_t k = 0; k < expIDs.size(); ++k)
                {
                    if (actualIDs[k] != expIDs[k])
                    {
                        firstExp = expIDs[k];
                        firstAct = actualIDs[k];
                        break;
                    }
                }
                std::wostringstream ss;
                ss << L"View=" << ViewName(viewIdx) << L" group=" << g
                   << L" VisibleID set mismatch: expectedObject=" << firstExp
                   << L" actualObject=" << firstAct;
                failure.Fail(ss.str());
            }
        }
    }

    void VerifyCommandVsIndirection(
        RenderPass passId,
        uint32_t batchIdx,
        uint32_t cmdIdx,
        const IndirectDrawCommand& cmd,
        const GpuObject* objects,
        const InstanceGroup* groups,
        const uint32_t* gpuVisibleIDs,
        uint32_t objectCount,
        uint32_t groupCount,
        FailureRecorder& failure)
    {
        const uint32_t visibleBase = cmd.words[INDIRECT_DRAW_VISIBLE_BASE_WORD];
        const uint32_t instCount = cmd.words[INDIRECT_DRAW_INSTANCE_COUNT_WORD];
        if (instCount == 0 || static_cast<uint64_t>(visibleBase) + instCount > objectCount)
        {
            std::wostringstream ss;
            ss << L"Pass=" << PassName(passId) << L" batch=" << batchIdx
               << L" cmd=" << cmdIdx << L" invalid instance range: visibleBase=" << visibleBase
               << L" instanceCount=" << instCount << L" objectCount=" << objectCount;
            failure.Fail(ss.str());
            return;
        }

        const uint32_t groupID = objects[visibleBase].groupID;
        if (groupID >= groupCount || visibleBase != groups[groupID].firstObject)
        {
            std::wostringstream ss;
            ss << L"Pass=" << PassName(passId) << L" batch=" << batchIdx
               << L" cmd=" << cmdIdx << L" visibleBase=" << visibleBase
               << L" does not match group=" << groupID << L" firstObject";
            failure.Fail(ss.str());
            return;
        }

        const uint32_t lastSlot = visibleBase + instCount - 1u;
        const uint32_t lastObjectID = gpuVisibleIDs[lastSlot];
        if (lastObjectID >= objectCount || objects[lastObjectID].groupID != groupID)
        {
            std::wostringstream ss;
            ss << L"Pass=" << PassName(passId) << L" batch=" << batchIdx
               << L" cmd=" << cmdIdx << L" last VS instance VisibleIDs[" << lastSlot
               << L"]=" << lastObjectID << L" does not map to group=" << groupID;
            failure.Fail(ss.str());
        }
    }

    struct PassVerificationStats
    {
        uint32_t templates = 0;
        uint32_t candidateBatches = 0;
        uint32_t nonEmptyBatches = 0;
        uint32_t actualCommands = 0;
        uint32_t indirectCalls = 0;
        uint32_t psoSwitches = 0;
    };

    void VerifySinglePass(
        RenderPass passId,
        uint32_t templateCount,
        const std::vector<PipelineBatch>& batches,
        const DrawItem* drawItems,
        const BinRange* binRanges,
        const IndirectDrawCommand* templates,
        const IndirectDrawCommand* args,
        const uint32_t* gpuCmdCounts,
        const GpuObject* objects,
        const InstanceGroup* groups,
        const uint32_t* gpuVisibleIDs,
        uint32_t objectCount,
        uint32_t groupCount,
        const std::vector<std::vector<uint32_t>>& expectedVisible,
        PassVerificationStats& statsOut,
        FailureRecorder& failure)
    {
        statsOut.templates = templateCount;
        statsOut.candidateBatches = static_cast<uint32_t>(batches.size());
        statsOut.indirectCalls = static_cast<uint32_t>(batches.size());
        for (size_t b = 0; b < batches.size(); ++b)
        {
            if (b == 0 || batches[b].psoID != batches[b - 1].psoID)
                ++statsOut.psoSwitches;
        }

        if (templateCount == 0 || batches.empty())
            return;

        const uint32_t batchCount = static_cast<uint32_t>(batches.size());
        for (uint32_t b = 0; b < batchCount; ++b)
        {
            if (binRanges[b].firstCommand != batches[b].firstCommand ||
                binRanges[b].capacity != batches[b].capacity)
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" batch=" << b
                   << L" BinRange mismatch: expected=(" << batches[b].firstCommand << L"," << batches[b].capacity
                   << L") actual=(" << binRanges[b].firstCommand << L"," << binRanges[b].capacity << L")";
                failure.Fail(ss.str());
            }
        }

        std::vector<std::vector<IndirectDrawCommand>> expectedBatchCmds(batchCount);
        for (uint32_t t = 0; t < templateCount; ++t)
        {
            const DrawItem& item = drawItems[t];
            if (item.groupID >= groupCount || item.batchID >= batchCount)
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" template=" << t
                   << L" invalid DrawItem(group=" << item.groupID << L", batch=" << item.batchID << L")";
                failure.Fail(ss.str());
                continue;
            }

            const uint32_t expInstances = static_cast<uint32_t>(expectedVisible[item.groupID].size());
            if (expInstances > 0)
            {
                IndirectDrawCommand expectedCmd = templates[t];
                expectedCmd.words[INDIRECT_DRAW_INSTANCE_COUNT_WORD] = expInstances;
                expectedBatchCmds[item.batchID].push_back(expectedCmd);
            }
        }

        for (uint32_t b = 0; b < batchCount; ++b)
        {
            const BinRange& bin = binRanges[b];
            const uint32_t gpuCount = gpuCmdCounts[b];
            auto& expCmds = expectedBatchCmds[b];

            statsOut.actualCommands += gpuCount;
            if (gpuCount > 0)
                ++statsOut.nonEmptyBatches;

            if (gpuCount > bin.capacity || gpuCount != static_cast<uint32_t>(expCmds.size()))
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" batch=" << b
                   << L" CommandCount mismatch: expected=" << expCmds.size()
                   << L" actual=" << gpuCount << L" (capacity=" << bin.capacity << L")";
                failure.Fail(ss.str());
                continue;
            }

            if (gpuCount == 0)
                continue;

            if (static_cast<uint64_t>(bin.firstCommand) + gpuCount > templateCount)
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" batch=" << b
                   << L" command range exceeds Args buffer: first=" << bin.firstCommand
                   << L" count=" << gpuCount << L" templates=" << templateCount;
                failure.Fail(ss.str());
                continue;
            }

            std::vector<IndirectDrawCommand> actualCmds(args + bin.firstCommand, args + bin.firstCommand + gpuCount);
            for (uint32_t c = 0; c < gpuCount; ++c)
            {
                VerifyCommandVsIndirection(
                    passId, b, c, actualCmds[c], objects, groups,
                    gpuVisibleIDs, objectCount, groupCount, failure);
            }

            std::sort(actualCmds.begin(), actualCmds.end(), CompareIndirectCommandsLess);
            std::sort(expCmds.begin(), expCmds.end(), CompareIndirectCommandsLess);

            for (uint32_t c = 0; c < gpuCount; ++c)
            {
                if (!IndirectCommandsEqual(actualCmds[c], expCmds[c]))
                {
                    std::wostringstream ss;
                    ss << L"Pass=" << PassName(passId) << L" batch=" << b
                       << L" sortedCmd=" << c << L" field mismatch: expected=" << FormatCommandWords(expCmds[c])
                       << L" actual=" << FormatCommandWords(actualCmds[c]);
                    failure.Fail(ss.str());
                    break;
                }
            }
        }
    }
}

void GpuDrivenFrameVerifier::LogSkippedCpuMode(DrawingMode requestedMode, const std::wstring& fallbackReason)
{
    std::wostringstream ss;
    ss << L"[GPU Verify] SKIPPED: effective mode is CPU (requested=" << DrawingModeName(requestedMode);
    if (!fallbackReason.empty())
        ss << L", fallback=" << fallbackReason;
    ss << L"). No readback or fence wait performed.";
    EmitDiagnosticLine(ss.str());
}

void GpuDrivenFrameVerifier::LogCapacityFailure()
{
    EmitDiagnosticLine(L"[GPU Verify] FAIL: Cannot allocate Meshlet records within buffer capacity or available memory.");
}

void GpuDrivenFrameVerifier::RecordCopies(
    GraphicsContext& gfxContext,
    const GpuDrivenRenderer::DiagnosticResources& resources,
    bool includeShadowAndColor, DrawingMode mode)
{
    m_Mesh = resources.mesh;
    m_Recorded = false;
    m_IncludeShadowAndColor = includeShadowAndColor;
    if (resources.objectCount == 0 || resources.groupCount == 0)
        return;

    const bool all = resources.mesh && mode == DrawingMode::IndirectAll;
    const bool viewActive[GpuDrivenRenderer::kViewCount] = { true, includeShadowAndColor };
    bool passActive[kPassCount] = {};
    for (uint32_t p = 0; p < kPassCount; ++p)
        passActive[p] = (kIndirectPasses[p] == RenderPass::Depth || includeShadowAndColor) &&
            resources.passes[p].templateCount != 0;

    // Pre-validate every required buffer before creating any DiagnosticBuffer or recording
    // any CopyBufferRegion so a missing resource never leaves partial GPU copies in flight.
    if (!HasValidDiagnosticBuffer(resources.objects) || !HasValidDiagnosticBuffer(resources.groups))
        return;

    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        if (!viewActive[v])
            continue;
        if (!HasValidDiagnosticBuffer(resources.views[v].visibleIDs) ||
            !HasValidDiagnosticBuffer(resources.views[v].instanceCounts))
        {
            return;
        }
    }

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const auto& srcPass = resources.passes[p];
        if (!passActive[p])
            continue;
        if (srcPass.batchCount == 0 || srcPass.batches == nullptr ||
            !HasValidDiagnosticBuffer(srcPass.drawItems) ||
            !HasValidDiagnosticBuffer(srcPass.binRanges) ||
            !HasValidDiagnosticBuffer(srcPass.templates) ||
            !HasValidDiagnosticBuffer(srcPass.args) ||
            !HasValidDiagnosticBuffer(srcPass.commandCounts))
        {
            return;
        }
    }

    m_Recorded = true;
    m_ObjectCount = resources.objectCount;
    m_GroupCount = resources.groupCount;

    CopyDiagnosticBuffer(m_Recorded, gfxContext, m_ObjectsReadback, L"Diag Objects RB",
        resources.objects, m_ObjectCount, sizeof(GpuObject));
    CopyDiagnosticBuffer(m_Recorded, gfxContext, m_GroupsReadback, L"Diag Groups RB",
        resources.groups, m_GroupCount, sizeof(InstanceGroup));

    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        m_ViewReadbacks[v].active = viewActive[v];
        if (!viewActive[v])
            continue;

        if (resources.mesh)
        {
            if (all)
                continue;
            CopyDiagnosticBuffer(m_Recorded, gfxContext, m_ViewReadbacks[v].instances, L"Diag instances",
                resources.views[v].visibleIDs, m_ObjectCount, sizeof(MeshletSubmission::Instance));
            CopyDiagnosticBuffer(m_Recorded, gfxContext, m_ViewReadbacks[v].visibleIDs, L"Diag object IDs",
                {&resources.mesh->objectIDs[v], D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true}, m_ObjectCount, 4);
        }
        else
            CopyDiagnosticBuffer(m_Recorded, gfxContext, m_ViewReadbacks[v].visibleIDs,
            v == GpuDrivenRenderer::kViewShadow ? L"Diag VisibleIDs Shadow RB" : L"Diag VisibleIDs Main RB",
            resources.views[v].visibleIDs, m_ObjectCount, sizeof(uint32_t));
        CopyDiagnosticBuffer(m_Recorded, gfxContext, m_ViewReadbacks[v].instanceCounts,
            v == GpuDrivenRenderer::kViewShadow ? L"Diag InstanceCounts Shadow RB" : L"Diag InstanceCounts Main RB",
            resources.views[v].instanceCounts, m_GroupCount, sizeof(uint32_t));
    }

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const auto& srcPass = resources.passes[p];
        PassReadback& dstPass = m_PassReadbacks[p];
        dstPass.active = passActive[p];
        dstPass.templateCount = srcPass.templateCount;
        dstPass.batches.clear();
        if (!passActive[p])
            continue;

        dstPass.batches.assign(srcPass.batches, srcPass.batches + srcPass.batchCount);

        CopyDiagnosticBuffer(m_Recorded, gfxContext, dstPass.drawItems, L"Diag DrawItems RB",
            srcPass.drawItems, srcPass.templateCount, sizeof(DrawItem));
        CopyDiagnosticBuffer(m_Recorded, gfxContext, dstPass.binRanges, L"Diag BinRanges RB",
            srcPass.binRanges, srcPass.batchCount, sizeof(BinRange));
        CopyDiagnosticBuffer(m_Recorded, gfxContext, dstPass.templates, L"Diag Templates RB",
            srcPass.templates, srcPass.templateCount, sizeof(IndirectDrawCommand));
        CopyDiagnosticBuffer(m_Recorded, gfxContext, dstPass.args, L"Diag Args RB",
            srcPass.args, srcPass.templateCount, sizeof(IndirectDrawCommand));
        CopyDiagnosticBuffer(m_Recorded, gfxContext, dstPass.commandCounts, L"Diag CommandCounts RB",
            srcPass.commandCounts, srcPass.batchCount, sizeof(uint32_t));
    }

    if (m_Mesh)
        RecordMeshlets(gfxContext, all);
}

bool GpuDrivenFrameVerifier::WaitAndVerify(
    uint64_t fenceValue,
    const Scene& scene,
    const RenderScene& data,
    const BaseCamera& mainCamera,
    const BaseCamera& shadowCamera,
    DrawingMode effectiveMode)
{
    g_CommandManager.WaitForFence(fenceValue);
    if (m_Mesh)
        m_Mesh->EndVerification();
    if (!m_Recorded)
    {
        EmitDiagnosticLine(L"[GPU Verify] FAIL: missing GPU diagnostics or readback allocation failed.");
        return false;
    }

    const std::vector<AffineTransform> allNodeWorlds = FlattenNodeWorldTransforms(scene, data.transforms);

    ScopedReadbackMap objectsMap(m_ObjectsReadback);
    ScopedReadbackMap groupsMap(m_GroupsReadback);
    const GpuObject* objects = objectsMap.As<GpuObject>();
    const InstanceGroup* groups = groupsMap.As<InstanceGroup>();

    const auto mapFailure = []()
    {
        EmitDiagnosticLine(L"[GPU Verify] FAIL: cannot map diagnostic readback.");
        return false;
    };
    if (!objects || !groups)
        return mapFailure();

    FailureRecorder failure;
    VerifyStaticGroups(groups, m_GroupCount, m_ObjectCount, failure);

    std::vector<std::vector<uint32_t>> expectedVisible[GpuDrivenRenderer::kViewCount];
    uint32_t viewVisibleInstances[GpuDrivenRenderer::kViewCount] = {};
    uint32_t viewNonEmptyGroups[GpuDrivenRenderer::kViewCount] = {};

    // Keep VisibleIDs mapped across view & pass verification so pass commands can verify
    // the real VS indirection VisibleIDs[visibleBase + instCount - 1].
    ScopedReadbackMap mainVisibleIDsMap(m_ViewReadbacks[GpuDrivenRenderer::kViewMain].visibleIDs);
    ScopedReadbackMap shadowVisibleIDsMap(m_ViewReadbacks[GpuDrivenRenderer::kViewShadow].visibleIDs);
    const uint32_t* viewVisibleIDPtrs[GpuDrivenRenderer::kViewCount] =
    {
        mainVisibleIDsMap.As<uint32_t>(),
        shadowVisibleIDsMap.As<uint32_t>()
    };

    const BaseCamera* cameras[GpuDrivenRenderer::kViewCount] = { &mainCamera, &shadowCamera };
    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        if (!m_ViewReadbacks[v].active)
            continue;

        ScopedReadbackMap instanceCountsMap(m_ViewReadbacks[v].instanceCounts);
        const auto* ids = viewVisibleIDPtrs[v];
        const auto* counts = instanceCountsMap.As<uint32_t>();
        std::vector<uint32_t> identity, sizes;
        if (m_Mesh && effectiveMode == DrawingMode::IndirectAll)
        {
            for (uint32_t i = 0; i < m_ObjectCount; ++i)
                identity.push_back(i);
            for (uint32_t i = 0; i < m_GroupCount; ++i)
                sizes.push_back(groups[i].objectCount);
            ids = identity.data();
            counts = sizes.data();
        }
        if (!ids || !counts)
            return mapFailure();
        VerifySingleView(
            v,
            *cameras[v],
            effectiveMode,
            m_Mesh != nullptr,
            allNodeWorlds,
            objects,
            groups,
            m_ObjectCount,
            m_GroupCount,
            ids, counts,
            expectedVisible[v],
            viewVisibleInstances[v],
            viewNonEmptyGroups[v],
            failure);
        if (m_Mesh && failure.passed)
        {
            const auto error = VerifyMeshlets(scene, data, objects, allNodeWorlds, *cameras[v], v, effectiveMode,
                groups, ids, counts);
            if (!error.empty())
                failure.Fail(std::wstring(ViewName(v)) + L" " + error);
        }
    }

    PassVerificationStats passStats[kPassCount] = {};
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const RenderPass passId = kIndirectPasses[p];
        PassReadback& passRB = m_PassReadbacks[p];
        if (!passRB.active)
            continue;

        const uint32_t viewIdx = static_cast<uint32_t>(GpuDrivenRenderer::GetViewForPass(passId));
        ScopedReadbackMap drawItemsMap(passRB.drawItems);
        ScopedReadbackMap binRangesMap(passRB.binRanges);
        ScopedReadbackMap templatesMap(passRB.templates);
        ScopedReadbackMap argsMap(passRB.args);
        ScopedReadbackMap cmdCountsMap(passRB.commandCounts);

        if (!drawItemsMap.data || !binRangesMap.data || !templatesMap.data || !argsMap.data || !cmdCountsMap.data)
            return mapFailure();
        VerifySinglePass(
            passId,
            passRB.templateCount,
            passRB.batches,
            drawItemsMap.As<DrawItem>(),
            binRangesMap.As<BinRange>(),
            templatesMap.As<IndirectDrawCommand>(),
            argsMap.As<IndirectDrawCommand>(),
            cmdCountsMap.As<uint32_t>(),
            objects,
            groups,
            viewVisibleIDPtrs[viewIdx],
            m_ObjectCount,
            m_GroupCount,
            expectedVisible[viewIdx],
            passStats[p],
            failure);
    }

    // Print structured diagnostic summary.
    {
        std::wostringstream header;
        header << L"[GPU Verify] " << (failure.passed ? L"PASS" : L"FAIL")
               << L" | geometry=" << (m_Mesh ? L"Meshlet" : L"Indexed")
               << L" | mode=" << DrawingModeName(effectiveMode)
               << L" | SSAO::DebugDraw=" << (m_IncludeShadowAndColor ? L"false" : L"true")
               << L" | objects=" << m_ObjectCount
               << L" | groups=" << m_GroupCount;
        EmitDiagnosticLine(header.str());

        for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
        {
            if (!m_ViewReadbacks[v].active)
                continue;
            std::wostringstream vs;
            vs << L"  View " << ViewName(v)
               << L": visibleInstances=" << viewVisibleInstances[v]
               << L", nonEmptyGroups=" << viewNonEmptyGroups[v] << L"/" << m_GroupCount;
            EmitDiagnosticLine(vs.str());
        }

        for (uint32_t p = 0; p < kPassCount; ++p)
        {
            if (!m_PassReadbacks[p].active)
                continue;
            const auto& st = passStats[p];
            std::wostringstream ps;
            ps << L"  Pass " << PassName(kIndirectPasses[p])
               << L": templates=" << st.templates
               << L", candidateBatches=" << st.candidateBatches
               << L", nonEmptyBatches=" << st.nonEmptyBatches
               << L", actualCommands=" << st.actualCommands
               << L", indirectCalls=" << st.indirectCalls
               << L", psoSwitches=" << st.psoSwitches;
            EmitDiagnosticLine(ps.str());
        }

        if (!failure.passed)
            EmitDiagnosticLine(L"  FirstError: " + failure.firstError);
    }

    return failure.passed;
}

void GpuDrivenFrameVerifier::RecordMeshlets(GraphicsContext& context, bool all)
{
    const auto copy = [&](DiagnosticBuffer& dst, GpuBuffer& src, D3D12_RESOURCE_STATES state)
    {
        CopyDiagnosticBuffer(m_Recorded, context, dst, L"Diag Meshlet RB",
            {&src, state, state != D3D12_RESOURCE_STATE_GENERIC_READ}, src.GetElementCount(), src.GetElementSize());
    };
    const auto indirect = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto fixed = D3D12_RESOURCE_STATE_GENERIC_READ;
    copy(m_GroupInfo, m_Mesh->groupTable, fixed);

    // Only copy descriptors and spheres, never the vertex or triangle streams.
    const auto& resources = m_Mesh->geometry;
    uint32_t total = 0;
    for (const auto& g : resources.geometries)
    {
        m_Offsets.push_back(total);
        total += g.data.meshletCount;
    }
    if (!m_Recorded || FAILED(m_Descriptors.TryCreate(L"Diag Meshlet descriptors", total, sizeof(MeshletDesc), D3D12_HEAP_TYPE_READBACK)) ||
        FAILED(m_Bounds.TryCreate(L"Diag Meshlet bounds", total, sizeof(MeshletBounds), D3D12_HEAP_TYPE_READBACK)))
    {
        m_Recorded = false;
        return;
    }
    for (size_t i = 0; i < resources.geometries.size(); ++i)
    {
        const auto& g = resources.geometries[i];
        auto& model = *resources.buffers[g.bufferIndex];
        context.CopyBufferRegion(m_Descriptors, size_t(m_Offsets[i]) * sizeof(MeshletDesc), model,
            g.data.meshletOffset, size_t(g.data.meshletCount) * sizeof(MeshletDesc));
        context.CopyBufferRegion(m_Bounds, size_t(m_Offsets[i]) * sizeof(MeshletBounds), model,
            g.data.meshletBoundsOffset, size_t(g.data.meshletCount) * sizeof(MeshletBounds));
    }

    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        auto& dst = m_ViewReadbacks[v];
        if (!dst.active)
            continue;
        if (all)
            copy(dst.instances, m_Mesh->allInstances, fixed);
    }
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        auto& src = m_Mesh->passes[p];
        if (src.batches.empty() || (kIndirectPasses[p] != RenderPass::Depth && !m_IncludeShadowAndColor))
            continue;
        auto& dst = m_PassReadbacks[p];
        if (all)
            copy(dst.args, src.all, fixed);
        else
            CopyDiagnosticBuffer(m_Recorded, context, dst.args, L"Diag Meshlet dispatch headers",
                {&src.args, indirect, true}, src.zero.GetElementCount(), sizeof(MeshletSubmission::Dispatch));
        copy(dst.records, src.records, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
}

std::wstring GpuDrivenFrameVerifier::VerifyMeshlets(const Scene& scene, const RenderScene& data,
    const GpuObject* objects, const std::vector<AffineTransform>& worlds, const BaseCamera& camera,
    uint32_t view, DrawingMode mode, const InstanceGroup* ranges, const uint32_t* ids, const uint32_t* counts)
{
    using Command = MeshletSubmission::Command;
    using std::to_wstring;
    auto& rb = m_ViewReadbacks[view];
    ScopedReadbackMap infos(m_GroupInfo), descs(m_Descriptors), bounds(m_Bounds);
    ScopedReadbackMap instances(rb.instances);
    const auto* groups = infos.As<MeshletSubmission::GroupInfo>();
    if (!groups || !descs.data || !bounds.data || !instances.data)
        return L"cannot map Meshlet group, geometry or instance readback";
    const auto& geometries = m_Mesh->geometry.geometries;
    const bool all = mode == DrawingMode::IndirectAll;
    const AffineTransform viewMatrix(camera.GetViewMatrix());
    const auto& frustum = camera.GetViewSpaceFrustum();

    // Index by original scene item, independent of GPU grouping and append order.
    std::vector<uint32_t> offsets(data.items.size(), UINT32_MAX);
    std::vector<uint8_t> expected;
    uint64_t coarseTriangles = 0, fineTriangles = 0;
    uint32_t objectCount = 0;
    for (uint32_t i = 0; i < data.items.size(); ++i)
    {
        const auto& item = data.items[i];
        if (scene.GetInstance(item.instanceIndex).GetModel()->hasSkin ||
            data.materials[item.materialIndex].alpha == AlphaMode::Blend)
            continue;
        ++objectCount;
        offsets[i] = uint32_t(expected.size());
        const auto& geometry = data.geometries[item.geometryIndex];
        const auto& world = worlds[item.transformIndex];
        const bool keep = all || IntersectMeshletSphere(BoundingSphere(geometry.localSphere), world, viewMatrix, frustum);
        const auto n = geometries[item.geometryIndex].data.meshletCount;
        expected.resize(expected.size() + n);
        if (!keep)
            continue;
        for (uint32_t m = 0; m < n; ++m)
        {
            const auto index = m_Offsets[item.geometryIndex] + m;
            const uint32_t triangles = descs.As<MeshletDesc>()[index].triangleCount;
            const bool accept = all || IntersectMeshletSphere(BoundingSphere(bounds.As<XMFLOAT4>()[index]),
                world, viewMatrix, frustum);
            expected[offsets[i] + m] = accept ? 3 : 1;
            coarseTriangles += triangles;
            if (accept)
            {
                fineTriangles += triangles;
            }
        }
    }
    if (objectCount != m_ObjectCount || m_Mesh->itemIndices.size() != objectCount)
        return L"object count expected=" + to_wstring(objectCount) + L" actual=" + to_wstring(m_ObjectCount);

    std::vector<bool> seen(data.items.size());
    for (uint32_t id = 0; id < objectCount; ++id)
    {
        const auto i = m_Mesh->itemIndices[id];
        if (i >= data.items.size() || offsets[i] == UINT32_MAX || seen[i])
            return L"unexpected or repeated item=" + to_wstring(i);
        seen[i] = true;
        const auto& item = data.items[i];
        const auto& obj = objects[id];
        if (groups[obj.groupID].geometryIndex != item.geometryIndex || obj.transformIndex != item.transformIndex ||
            obj.materialIndex != item.materialIndex ||
            std::memcmp(obj.localSphere, &data.geometries[item.geometryIndex].localSphere, sizeof(obj.localSphere)))
            return L"item=" + to_wstring(i) + L" expected geometry/transform/material=" +
                to_wstring(item.geometryIndex) + L"/" + to_wstring(item.transformIndex) + L"/" + to_wstring(item.materialIndex) +
                L" actual=" + to_wstring(groups[obj.groupID].geometryIndex) + L"/" +
                to_wstring(obj.transformIndex) + L"/" + to_wstring(obj.materialIndex);
    }

    std::wostringstream summary;
    summary << L"  Meshlet " << ViewName(view) << L": instanceTriangles=" << coarseTriangles
        << L", visibleTriangles=" << fineTriangles;
    EmitDiagnosticLine(summary.str());

    std::vector<uint32_t> slotItems(m_ObjectCount, UINT32_MAX);
    for (uint32_t g = 0; g < m_GroupCount; ++g)
    {
        for (uint32_t r = 0; r < counts[g]; ++r)
        {
            const uint32_t slot = ranges[g].firstObject + r;
            const uint32_t i = m_Mesh->itemIndices[ids[slot]];
            const auto& item = data.items[i];
            const auto& instance = instances.As<MeshletSubmission::Instance>()[slot];
            if (item.transformIndex != instance.transformIndex || item.materialIndex != instance.materialIndex)
                return L"slot=" + to_wstring(slot) + L" item=" + to_wstring(i) + L" transform/material expected=" +
                    to_wstring(item.transformIndex) + L"/" + to_wstring(item.materialIndex) + L" actual=" +
                    to_wstring(instance.transformIndex) + L"/" + to_wstring(instance.materialIndex);
            slotItems[slot] = i;
        }
    }

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const RenderPass id = kIndirectPasses[p];
        if (GpuDrivenRenderer::GetViewForPass(id) != view || (!m_IncludeShadowAndColor && id != RenderPass::Depth))
            continue;
        const std::wstring label = std::wstring(PassName(id)) + L" ";
        const auto& pass = m_Mesh->passes[p];
        auto& buffers = m_PassReadbacks[p];
        ScopedReadbackMap args(buffers.args), records(buffers.records);
        if (!args.data || !records.data)
            return label + L"cannot map Meshlet command or work readback";
        const auto checkCommand = [&](uint32_t slot, const auto& ref) -> std::wstring
        {
            uint32_t words[8];
            std::memcpy(words, &ref, sizeof(ref));
            for (uint32_t w = 0; w < 8; ++w)
            {
                const auto actual = args.As<uint32_t>()[size_t(slot) * 8 + w];
                if (words[w] != actual)
                    return label + L"slot=" + to_wstring(slot) + L" word=" + to_wstring(w) +
                        L" expected=" + to_wstring(words[w]) + L" actual=" + to_wstring(actual);
            }
            return {};
        };
        if (all && buffers.args.GetElementCount() != pass.all.GetElementCount())
            return label + L"slots expected=" + to_wstring(pass.all.GetElementCount()) +
                L" actual=" + to_wstring(buffers.args.GetElementCount());
        if (!all && pass.dispatches.size() != pass.batches.size())
            return label + L"invalid dispatch batch count";
        const uint32_t slots = pass.all.GetElementCount();
        std::vector<uint32_t> tasks(pass.batches.size()), capacity(pass.batches.size());
        std::vector<uint32_t> batches(slots, UINT32_MAX);
        uint32_t end = 0;
        for (uint32_t b = 0; b < pass.batches.size(); ++b)
        {
            const auto& batch = pass.batches[b];
            if (batch.firstCommand != end || !batch.capacity || batch.capacity > slots - end ||
                (b && batch.psoID <= pass.batches[b - 1].psoID))
                return label + L"invalid batch=" + to_wstring(b) + L" expected start=" + to_wstring(end) +
                    L" actual=" + to_wstring(batch.firstCommand);
            std::fill_n(batches.begin() + end, batch.capacity, b);
            end += batch.capacity;
        }
        if (end != slots)
            return label + L"slots expected=" + to_wstring(slots) + L" actual=" + to_wstring(end);

        std::vector<uint32_t> itemBatch(data.items.size(), UINT32_MAX);
        uint32_t nonEmpty = 0;
        uint64_t asGroups = 0;
        for (uint32_t g = 0; g < m_GroupCount; ++g)
        {
            const auto& range = ranges[g];
            const auto& info = groups[g];
            const uint32_t m = geometries[info.geometryIndex].data.meshletCount;
            if (!m)
                continue;
            const uint32_t h = std::min(65535u, 65535u * 32 / std::min(m, 65535u));
            uint32_t slot = info.first[p];
            if (slot >= slots || info.meshletCount != m || info.instancesPerSegment != h)
                return label + L"group=" + to_wstring(g) + L" invalid segment start=" + to_wstring(slot);
            const uint32_t batch = batches[slot];
            if (!all)
            {
                if (batch >= pass.dispatches.size() || info.dispatch[p] != pass.dispatches[batch].firstCommand)
                    return label + L"invalid task range for group=" + to_wstring(g);
                const uint32_t n = (m - 1) / MESH_AS_THREADS + 1;
                tasks[batch] += counts[g] * n;
                capacity[batch] += range.objectCount * n;
            }
            for (uint32_t j = 0; j < range.objectCount; ++j)
            {
                const auto i = m_Mesh->itemIndices[range.firstObject + j];
                const auto& item = data.items[i];
                MeshPipelineKey key;
                if (!SelectPipeline(id, true, data.geometries[item.geometryIndex].attributeFlags,
                    data.materials[item.materialIndex], key))
                    return label + L"unexpected item=" + to_wstring(i);
                const auto pso = m_Mesh->pipeline.Find(key, data.geometries[item.geometryIndex].attributeFlags);
                if (batch >= pass.batches.size() || pass.batches[batch].psoID != pso)
                    return label + L"item=" + to_wstring(i) + L" expected PSO=" + to_wstring(pso) +
                        L" actual batch=" + to_wstring(batch);
                itemBatch[i] = batch;
            }
            if (!all)
                continue;
            for (uint32_t a = 0; a < range.objectCount; a += h)
            {
                const uint32_t v = counts[g] > a ? std::min(h, counts[g] - a) : 0;
                for (uint32_t b = 0; b < m; )
                {
                    const uint32_t k = std::min(65535u, m - b);
                    const Command ref{info.geometryIndex, range.firstObject + a, b, k, 0,
                        k, v, 1};
                    if (slot >= slots || batches[slot] != batch)
                        return label + L"missing or duplicate slot=" + to_wstring(slot) + L" group=" + to_wstring(g);
                    batches[slot] = UINT32_MAX;
                    const auto error = checkCommand(slot, ref);
                    if (!error.empty())
                        return error;
                    nonEmpty += v != 0;
                    ++slot;
                    b += k;
                }
            }
        }
        if (all && std::find_if(batches.begin(), batches.end(), [](uint32_t b) { return b != UINT32_MAX; }) != batches.end())
            return label + L"unclaimed command";
        if (!all)
        {
            using Dispatch = MeshletSubmission::Dispatch;
            uint32_t offset = uint32_t(buffers.args.GetBufferSize());
            for (uint32_t b = 0; b < pass.dispatches.size(); ++b)
            {
                const auto& batch = pass.dispatches[b];
                if (batch.psoID != pass.batches[b].psoID || !capacity[b] ||
                    batch.capacity != (capacity[b] - 1) / MESH_SEGMENT_LIMIT + 1 ||
                    uint64_t(batch.firstCommand) + batch.capacity > buffers.args.GetElementCount())
                    return label + L"invalid dispatch range for batch=" + to_wstring(b);
                for (uint32_t j = 0; j < batch.capacity; ++j)
                {
                    const uint32_t x = std::min(tasks[b], MESH_SEGMENT_LIMIT);
                    const uint32_t reserved = j == 0 && batch.capacity > 1 ? tasks[b] : 0;
                    const Dispatch ref{offset, capacity[b], {}, reserved, x, 1, 1};
                    const auto error = checkCommand(batch.firstCommand + j, ref);
                    if (!error.empty())
                        return error;
                    nonEmpty += x != 0;
                    asGroups += x;
                    tasks[b] -= x;
                    offset += std::min(capacity[b] - j * MESH_SEGMENT_LIMIT, MESH_SEGMENT_LIMIT) * MESH_TASK_BYTES;
                }
            }
            if (offset != pass.args.GetBufferSize())
                return label + L"invalid task list size";
        }

        const auto* header = records.As<uint32_t>();
        if (!header)
            return label + L"missing recording header";
        if (header[2] || header[0] > pass.capacity || header[1] > pass.capacity || (all && header[0]))
            return label + L"invalid records: capacity=" + std::to_wstring(pass.capacity) +
                L", AS=" + std::to_wstring(header[0]) + L", MS=" + std::to_wstring(header[1]) +
                L", overflow=" + std::to_wstring(header[2]);
        auto remaining = expected;
        uint64_t triangles = 0;
        for (uint32_t stage = all ? 1 : 0; stage < 2; ++stage)
        {
            const auto* entries = header + 4 + (stage && !all ? 4 * pass.capacity : 0);
            const uint8_t bit = uint8_t(1u << stage);
            const std::wstring prefix = label + (stage ? L"MS " : L"AS ");
            for (uint32_t j = 0; j < header[stage]; ++j)
            {
                const auto* entry = entries + 4 * j;
                const uint32_t slot = entry[2], m = entry[3];
                if (slot >= slotItems.size() || slotItems[slot] == UINT32_MAX)
                    return prefix + L"expected a visible slot, actual=" + to_wstring(slot);
                const auto i = slotItems[slot];
                const auto geometry = data.items[i].geometryIndex;
                if (entry[0] != itemBatch[i] || entry[1] != geometry || m >= geometries[geometry].data.meshletCount ||
                    !(remaining[offsets[i] + m] & bit))
                    return prefix + L"item=" + to_wstring(i) + L" meshlet=" + to_wstring(m) +
                        L" expected once in batch/geometry=" + to_wstring(itemBatch[i]) + L"/" + to_wstring(geometry) +
                        L" actual duplicate or unexpected=" + to_wstring(entry[0]) + L"/" + to_wstring(entry[1]);
                remaining[offsets[i] + m] &= ~bit;
                if (stage)
                    triangles += descs.As<MeshletDesc>()[m_Offsets[geometry] + m].triangleCount;
            }
            for (uint32_t i : m_Mesh->itemIndices)
                for (uint32_t m = 0; m < geometries[data.items[i].geometryIndex].data.meshletCount; ++m)
                    if (remaining[offsets[i] + m] & bit)
                        return prefix + L"item=" + to_wstring(i) + L" meshlet=" + to_wstring(m) + L" expected=1 actual=0";
        }

        std::wostringstream line;
        line << L"  Pass " << PassName(id) << L": indirectCalls=" << pass.batches.size()
             << L", slots=" << buffers.args.GetElementCount() << L", nonEmpty=" << nonEmpty << L", asGroups=" << asGroups
             << L", candidates=" << header[0] << L", msGroups=" << header[1] << L", triangles=" << triangles;
        EmitDiagnosticLine(line.str());
    }
    return {};
}
