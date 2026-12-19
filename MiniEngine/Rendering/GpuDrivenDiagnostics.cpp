#include "GpuDrivenDiagnostics.h"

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
    constexpr uint32_t kPassCount = static_cast<uint32_t>(Renderer::Pass::Count);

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

    const wchar_t* PassName(Renderer::Pass pass)
    {
        switch (pass)
        {
        case Renderer::Pass::Depth: return L"Depth";
        case Renderer::Pass::Opaque: return L"Opaque";
        case Renderer::Pass::Shadow: return L"Shadow";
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
        ss << L"[vb=" << cmd.words[IndirectDrawCommand::kWordVisibleBase]
           << L", idxCount=" << cmd.words[IndirectDrawCommand::kWordIndexCount]
           << L", instCount=" << cmd.words[IndirectDrawCommand::kWordInstanceCount]
           << L", startIdx=" << cmd.words[IndirectDrawCommand::kWordStartIndex]
           << L", baseVtx=" << static_cast<int32_t>(cmd.words[IndirectDrawCommand::kWordBaseVertex])
           << L", startInst=" << cmd.words[IndirectDrawCommand::kWordStartInstance] << L"]";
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
        std::vector<AffineTransform> allNodeWorlds(transforms.totalNodeCount, AffineTransform(kIdentity));
        const uint32_t instanceCount = scene.GetInstanceCount();
        for (uint32_t i = 0; i < instanceCount; ++i)
        {
            const ModelInstance& instance = scene.GetInstance(i);
            const Model* model = instance.GetModel();
            if (model == nullptr || model->m_NumNodes == 0)
                continue;
            const AffineTransform* nodeWorlds = instance.GetNodeWorldTransforms();
            const uint32_t base = transforms.transformBase[i];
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

        const AffineTransform& viewMat = reinterpret_cast<const AffineTransform&>(camera.GetViewMatrix());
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
                Renderer::IntersectMeshSphere(obj.localSphere, allNodeWorlds[obj.transformIndex], viewMat, viewFrustum);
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
        Renderer::Pass passId,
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
        const uint32_t visibleBase = cmd.words[IndirectDrawCommand::kWordVisibleBase];
        const uint32_t instCount = cmd.words[IndirectDrawCommand::kWordInstanceCount];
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
        Renderer::Pass passId,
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
                expectedCmd.words[IndirectDrawCommand::kWordInstanceCount] = expInstances;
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
    const bool passActive[kPassCount] = { true, includeShadowAndColor, includeShadowAndColor };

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
        if (!passActive[p] || srcPass.templateCount == 0 || srcPass.batchCount == 0)
            continue;
        if (srcPass.batches == nullptr ||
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
        if (!passActive[p] || srcPass.templateCount == 0 || srcPass.batchCount == 0)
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

    m_Recorded = true;
}

bool GpuDrivenFrameVerifier::WaitAndVerify(
    uint64_t fenceValue,
    const Scene& scene,
    const SceneTransforms& transforms,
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

    const std::vector<AffineTransform> allNodeWorlds = FlattenNodeWorldTransforms(scene, transforms);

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
    }

    PassVerificationStats passStats[kPassCount] = {};
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const Renderer::Pass passId = static_cast<Renderer::Pass>(p);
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
            ps << L"  Pass " << PassName(static_cast<Renderer::Pass>(p))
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
