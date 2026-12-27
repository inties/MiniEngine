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
        GraphicsContext& gfxContext,
        ReadbackBuffer& dst,
        const wchar_t* name,
        const GpuDrivenRenderer::DiagnosticResources::BufferEntry& src,
        uint32_t elementCount,
        uint32_t elementSize)
    {
        ASSERT(elementCount > 0 && HasValidDiagnosticBuffer(src));
        dst.Create(name, elementCount, elementSize);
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
        ReadbackBuffer* buffer = nullptr;
        const void* data = nullptr;

        explicit ScopedReadbackMap(ReadbackBuffer& buf)
        {
            if (buf.GetResource() != nullptr)
            {
                buffer = &buf;
                data = buf.Map();
            }
        }

        ~ScopedReadbackMap()
        {
            if (buffer != nullptr)
                buffer->Unmap();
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

void GpuDrivenFrameVerifier::RecordCopies(
    GraphicsContext& gfxContext,
    const GpuDrivenRenderer::DiagnosticResources& resources,
    bool includeShadowAndColor)
{
    m_Recorded = false;
    m_IncludeShadowAndColor = includeShadowAndColor;
    if (resources.objectCount == 0 || resources.groupCount == 0)
        return;

    const bool viewActive[GpuDrivenRenderer::kViewCount] = { true, includeShadowAndColor };
    bool passActive[kPassCount] = {};
    for (uint32_t p = 0; p < kPassCount; ++p)
        passActive[p] = (kIndirectPasses[p] == RenderPass::Depth || includeShadowAndColor) &&
            resources.passes[p].templateCount != 0;

    // Pre-validate every required buffer before creating any ReadbackBuffer or recording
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

    m_ObjectCount = resources.objectCount;
    m_GroupCount = resources.groupCount;

    CopyDiagnosticBuffer(gfxContext, m_ObjectsReadback, L"Diag Objects RB",
        resources.objects, m_ObjectCount, sizeof(GpuObject));
    CopyDiagnosticBuffer(gfxContext, m_GroupsReadback, L"Diag Groups RB",
        resources.groups, m_GroupCount, sizeof(InstanceGroup));

    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        m_ViewReadbacks[v].active = viewActive[v];
        if (!viewActive[v])
            continue;

        CopyDiagnosticBuffer(gfxContext, m_ViewReadbacks[v].visibleIDs,
            v == GpuDrivenRenderer::kViewShadow ? L"Diag VisibleIDs Shadow RB" : L"Diag VisibleIDs Main RB",
            resources.views[v].visibleIDs, m_ObjectCount, sizeof(uint32_t));
        CopyDiagnosticBuffer(gfxContext, m_ViewReadbacks[v].instanceCounts,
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

        CopyDiagnosticBuffer(gfxContext, dstPass.drawItems, L"Diag DrawItems RB",
            srcPass.drawItems, srcPass.templateCount, sizeof(DrawItem));
        CopyDiagnosticBuffer(gfxContext, dstPass.binRanges, L"Diag BinRanges RB",
            srcPass.binRanges, srcPass.batchCount, sizeof(BinRange));
        CopyDiagnosticBuffer(gfxContext, dstPass.templates, L"Diag Templates RB",
            srcPass.templates, srcPass.templateCount, sizeof(IndirectDrawCommand));
        CopyDiagnosticBuffer(gfxContext, dstPass.args, L"Diag Args RB",
            srcPass.args, srcPass.templateCount, sizeof(IndirectDrawCommand));
        CopyDiagnosticBuffer(gfxContext, dstPass.commandCounts, L"Diag CommandCounts RB",
            srcPass.commandCounts, srcPass.batchCount, sizeof(uint32_t));
    }

    m_Mesh = resources.mesh;
    if (m_Mesh)
        RecordMeshlets(gfxContext);
    m_Recorded = true;
}

bool GpuDrivenFrameVerifier::WaitAndVerify(
    uint64_t fenceValue,
    const Scene& scene,
    const RenderScene& data,
    const BaseCamera& mainCamera,
    const BaseCamera& shadowCamera,
    DrawingMode effectiveMode)
{
    if (!m_Recorded)
    {
        EmitDiagnosticLine(L"[GPU Verify] FAIL: no GPU diagnostic buffers were recorded.");
        return false;
    }

    g_CommandManager.WaitForFence(fenceValue);

    const std::vector<AffineTransform> allNodeWorlds = FlattenNodeWorldTransforms(scene, data.transforms);

    ScopedReadbackMap objectsMap(m_ObjectsReadback);
    ScopedReadbackMap groupsMap(m_GroupsReadback);
    const GpuObject* objects = objectsMap.As<GpuObject>();
    const InstanceGroup* groups = groupsMap.As<InstanceGroup>();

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
            viewVisibleIDPtrs[v],
            instanceCountsMap.As<uint32_t>(),
            expectedVisible[v],
            viewVisibleInstances[v],
            viewNonEmptyGroups[v],
            failure);
        if (m_Mesh && failure.passed)
        {
            const auto error = VerifyMeshlets(scene, data, objects, allNodeWorlds, *cameras[v], v, effectiveMode);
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

void GpuDrivenFrameVerifier::RecordMeshlets(GraphicsContext& context)
{
    const auto copy = [&](ReadbackBuffer& dst, GpuBuffer& src, D3D12_RESOURCE_STATES state)
    {
        CopyDiagnosticBuffer(context, dst, L"Diag Meshlet RB",
            {&src, state, state != D3D12_RESOURCE_STATE_GENERIC_READ}, src.GetElementCount(), src.GetElementSize());
    };
    constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto indirect = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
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
    m_Descriptors.Create(L"Diag Meshlet descriptors", total, sizeof(MeshletDesc));
    m_Bounds.Create(L"Diag Meshlet bounds", total, sizeof(MeshletBounds));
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
        auto& src = m_Mesh->views[v];
        copy(dst.candidates, src.candidates, read);
        copy(dst.candidateCount, src.candidateCount, read);
        copy(dst.visible, src.visible, read);
        copy(dst.visibleCount, src.visibleCount, read);
    }
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        auto& src = m_Mesh->passes[p];
        if (src.batches.empty() || (kIndirectPasses[p] != RenderPass::Depth && !m_IncludeShadowAndColor))
            continue;
        auto& dst = m_PassReadbacks[p];
        copy(dst.binRanges, src.ranges, fixed);
        copy(dst.segments, src.segmentTable, fixed);
        copy(dst.indices, src.indices, read);
        copy(dst.binCounts, src.binCounts, read);
        copy(dst.args, src.args, indirect);
        copy(dst.commandCounts, src.commandCounts, indirect);
    }
}

std::wstring GpuDrivenFrameVerifier::VerifyMeshlets(const Scene& scene, const RenderScene& data,
    const GpuObject* objects, const std::vector<AffineTransform>& worlds, const BaseCamera& camera,
    uint32_t view, DrawingMode mode)
{
    using Pair = MeshletSubmission::Pair;
    using std::to_wstring;
    auto& rb = m_ViewReadbacks[view];
    ScopedReadbackMap infos(m_GroupInfo), descs(m_Descriptors), bounds(m_Bounds);
    ScopedReadbackMap candidates(rb.candidates), candidateCount(rb.candidateCount);
    ScopedReadbackMap visible(rb.visible), visibleCount(rb.visibleCount);
    const auto* groups = infos.As<MeshletSubmission::GroupInfo>();
    const auto& geometries = m_Mesh->geometry.geometries;
    const bool all = mode == DrawingMode::IndirectAll;
    const AffineTransform viewMatrix(camera.GetViewMatrix());
    const auto& frustum = camera.GetViewSpaceFrustum();

    // Index by original scene item, independent of GPU grouping and append order.
    std::vector<uint32_t> offsets(data.items.size(), UINT32_MAX);
    std::vector<uint8_t> expected;
    uint64_t coarseTriangles = 0, fineTriangles = 0;
    uint32_t coarseCount = 0, fineCount = 0, objectCount = 0;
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
            ++coarseCount;
            coarseTriangles += triangles;
            if (accept)
            {
                ++fineCount;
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

    const auto checkPairs = [&](const Pair* pairs, uint32_t count, uint32_t required, uint8_t bit) -> std::wstring
    {
        if (count != required || count > expected.size())
            return L"count expected=" + to_wstring(required) + L" actual=" + to_wstring(count);
        for (uint32_t j = 0; j < count; ++j)
        {
            const auto pair = pairs[j];
            if (pair.instanceID >= objectCount)
                return L"object expected below " + to_wstring(objectCount) + L" actual=" + to_wstring(pair.instanceID);
            const auto i = m_Mesh->itemIndices[pair.instanceID];
            if (pair.meshletID >= geometries[data.items[i].geometryIndex].data.meshletCount ||
                !(expected[offsets[i] + pair.meshletID] & bit))
                return L"unexpected or repeated item=" + to_wstring(i) + L" meshlet=" + to_wstring(pair.meshletID);
            expected[offsets[i] + pair.meshletID] &= ~bit;
        }
        return {};
    };
    const auto coarse = checkPairs(candidates.As<Pair>(), *candidateCount.As<uint32_t>(), coarseCount, 1);
    if (!coarse.empty())
        return L"expanded " + coarse;
    const auto fine = checkPairs(visible.As<Pair>(), *visibleCount.As<uint32_t>(), fineCount, 2);
    if (!fine.empty())
        return L"visible " + fine;

    std::wostringstream summary;
    summary << L"  Meshlet " << ViewName(view) << L": candidateInstances=" << objectCount
        << L", expanded=" << coarseCount << L", triangles=" << coarseTriangles
        << L", visible=" << fineCount << L", triangles=" << fineTriangles;
    EmitDiagnosticLine(summary.str());

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const auto id = kIndirectPasses[p];
        auto& pass = m_Mesh->passes[p];
        auto& dst = m_PassReadbacks[p];
        if (GpuDrivenRenderer::GetViewForPass(id) != view || (!m_IncludeShadowAndColor && id != RenderPass::Depth))
            continue;

        const std::wstring label = std::wstring(PassName(id)) + L" ";
        ScopedReadbackMap ranges(dst.binRanges), bins(dst.binCounts), indices(dst.indices);
        ScopedReadbackMap segments(dst.segments), args(dst.args), commands(dst.commandCounts);
        std::vector<uint32_t> counts(pass.batches.size()), capacity(pass.batches.size());
        std::vector<uint32_t> objectBin(objectCount, UINT32_MAX);
        for (uint32_t j = 0; j < objectCount; ++j)
        {
            const auto& item = data.items[m_Mesh->itemIndices[j]];
            MeshPipelineKey key;
            if (!SelectPipeline(id, true, data.geometries[item.geometryIndex].attributeFlags,
                data.materials[item.materialIndex], key))
                continue;
            const uint32_t pso = m_Mesh->pipeline.Find(key);
            uint32_t b = 0;
            while (b < pass.batches.size() && pass.batches[b].psoID != pso)
                ++b;
            const auto actual = groups[objects[j].groupID].bins[p];
            if (b == pass.batches.size() || actual != b)
                return label + L"object=" + to_wstring(j) + L" expected bin=" + to_wstring(b) + L" actual=" + to_wstring(actual);
            objectBin[j] = b;
            capacity[b] += geometries[item.geometryIndex].data.meshletCount;
        }

        std::vector<bool> consumed(fineCount);
        for (uint32_t i = 0; i < fineCount; ++i)
        {
            const auto b = objectBin[visible.As<Pair>()[i].instanceID];
            if (b != UINT32_MAX)
                ++counts[b];
        }

        uint32_t first = 0, active = 0, calls = 0, dispatched = 0, segmentIndex = 0;
        uint64_t triangles = 0;
        for (uint32_t b = 0; b < counts.size(); ++b)
        {
            const auto range = ranges.As<BinRange>()[b];
            const uint32_t count = bins.As<uint32_t>()[b];
            const auto& batch = pass.batches[b];
            if (count != counts[b] || first != range.firstCommand || capacity[b] != range.capacity ||
                batch.firstCommand != first || batch.capacity != capacity[b] || first + count > dst.indices.GetElementCount())
                return label + L"bin=" + to_wstring(b) + L" expected first/capacity/count=" + to_wstring(first) +
                    L"/" + to_wstring(capacity[b]) + L"/" + to_wstring(counts[b]) + L" actual=" +
                    to_wstring(range.firstCommand) + L"/" + to_wstring(range.capacity) + L"/" + to_wstring(count);
            active += count > 0;
            for (uint32_t offset = 0; offset < capacity[b]; offset += 65535, ++segmentIndex)
            {
                const uint32_t s = segmentIndex;
                if (s >= pass.segments.size())
                    return label + L"missing segment " + to_wstring(s);
                const auto seg = segments.As<MeshletSubmission::Segment>()[s];
                const auto arg = args.As<D3D12_DISPATCH_MESH_ARGUMENTS>()[s];
                const auto command = commands.As<uint32_t>()[s];
                const uint32_t n = count > offset ? std::min(65535u, count - offset) : 0;
                if (seg.bin != b || seg.offset != offset || pass.segments[s].bin != b || pass.segments[s].offset != offset ||
                    arg.ThreadGroupCountX != n || arg.ThreadGroupCountY != 1 || arg.ThreadGroupCountZ != 1 || command != uint32_t(n > 0))
                    return label + L"segment=" + to_wstring(s) + L" expected groups/count=" + to_wstring(n) +
                        L"/" + to_wstring(n > 0) + L" actual=" + to_wstring(arg.ThreadGroupCountX) + L"/" + to_wstring(command);
                calls += command;
                dispatched += n;
                for (uint32_t x = 0; x < n; ++x)
                {
                    const uint32_t index = indices.As<uint32_t>()[first + offset + x];
                    if (index >= fineCount || consumed[index])
                        return label + L"invalid or repeated visible index=" + to_wstring(index);
                    consumed[index] = true;
                    const auto pair = visible.As<Pair>()[index];
                    if (objectBin[pair.instanceID] != b)
                        return label + L"index=" + to_wstring(index) + L" expected bin=" +
                            to_wstring(objectBin[pair.instanceID]) + L" actual=" + to_wstring(b);
                    const auto geometry = groups[objects[pair.instanceID].groupID].geometryIndex;
                    triangles += descs.As<MeshletDesc>()[m_Offsets[geometry] + pair.meshletID].triangleCount;
                }
            }
            first += capacity[b];
        }
        if (segmentIndex != pass.segments.size())
            return label + L"unexpected segment count=" + to_wstring(pass.segments.size());

        std::wostringstream line;
        line << L"  Pass " << PassName(id) << L": nonEmptyBatches=" << active << L", actualCommands=" << calls
            << L"/" << segmentIndex << L", dispatchGroups=" << dispatched << L", triangles=" << triangles;
        EmitDiagnosticLine(line.str());
    }
    return {};
}
