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
    void EmitDiagnosticLine(const std::wstring& line)
    {
        Utility::Printf(L"%ls\n", line.c_str());
        fwprintf(stderr, L"%ls\n", line.c_str());
        fflush(stderr);
    }

    const wchar_t* ModeName(DrawingMode mode)
    {
        switch (mode)
        {
        case DrawingMode::CPU: return L"CPU";
        case DrawingMode::IndirectAll: return L"Indirect All";
        case DrawingMode::GpuCull: return L"GPU Cull";
        default: return L"Unknown";
        }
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

    // Copies a static buffer already in GENERIC_READ without redundant state transitions.
    void CopyGenericReadBuffer(
        GraphicsContext& gfxContext,
        ReadbackBuffer& dst,
        const wchar_t* name,
        const ByteAddressBuffer& src,
        uint32_t elementCount,
        uint32_t elementSize)
    {
        if (elementCount == 0 || src.GetResource() == nullptr)
            return;

        dst.Create(name, elementCount, elementSize);
        const size_t byteSize = static_cast<size_t>(elementCount) * elementSize;
        gfxContext.CopyBufferRegion(dst, 0, const_cast<ByteAddressBuffer&>(src), 0, byteSize);
    }

    // Transitions a dynamic output buffer to COPY_SOURCE, copies, and immediately restores its consumer state.
    void CopyDynamicBufferAndRestore(
        GraphicsContext& gfxContext,
        ReadbackBuffer& dst,
        const wchar_t* name,
        GpuBuffer& src,
        uint32_t elementCount,
        uint32_t elementSize,
        D3D12_RESOURCE_STATES restoreState)
    {
        if (elementCount == 0 || src.GetResource() == nullptr)
            return;

        dst.Create(name, elementCount, elementSize);
        const size_t byteSize = static_cast<size_t>(elementCount) * elementSize;
        gfxContext.TransitionResource(src, D3D12_RESOURCE_STATE_COPY_SOURCE, true);
        gfxContext.CopyBufferRegion(dst, 0, src, 0, byteSize);
        gfxContext.TransitionResource(src, restoreState, true);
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
        ss << L"[vb=" << cmd.words[0]
           << L", idxCount=" << cmd.words[9]
           << L", instCount=" << cmd.words[10]
           << L", startIdx=" << cmd.words[11]
           << L", baseVtx=" << static_cast<int32_t>(cmd.words[12])
           << L", startInst=" << cmd.words[13] << L"]";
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
}

void GpuDrivenFrameVerifier::LogSkippedCpuMode(DrawingMode requestedMode, const std::wstring& fallbackReason)
{
    std::wostringstream ss;
    ss << L"[GPU Verify] SKIPPED: effective mode is CPU (requested=" << ModeName(requestedMode);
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
    if (resources.objectCount == 0 || resources.groupCount == 0 ||
        resources.objectsBuffer == nullptr || resources.groupsBuffer == nullptr)
    {
        return;
    }

    m_ObjectCount = resources.objectCount;
    m_GroupCount = resources.groupCount;

    CopyGenericReadBuffer(gfxContext, m_ObjectsReadback, L"Diag Objects RB",
        *resources.objectsBuffer, m_ObjectCount, sizeof(GpuObject));
    CopyGenericReadBuffer(gfxContext, m_GroupsReadback, L"Diag Groups RB",
        *resources.groupsBuffer, m_GroupCount, sizeof(InstanceGroup));

    const bool viewActive[GpuDrivenRenderer::kViewCount] = { true, includeShadowAndColor };
    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        m_ViewReadbacks[v].active = viewActive[v];
        if (!viewActive[v])
            continue;

        CopyDynamicBufferAndRestore(
            gfxContext,
            m_ViewReadbacks[v].visibleIDs,
            v == GpuDrivenRenderer::kViewShadow ? L"Diag VisibleIDs Shadow RB" : L"Diag VisibleIDs Main RB",
            *resources.views[v].visibleIDs,
            m_ObjectCount,
            sizeof(uint32_t),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        CopyDynamicBufferAndRestore(
            gfxContext,
            m_ViewReadbacks[v].instanceCounts,
            v == GpuDrivenRenderer::kViewShadow ? L"Diag InstanceCounts Shadow RB" : L"Diag InstanceCounts Main RB",
            *resources.views[v].instanceCounts,
            m_GroupCount,
            sizeof(uint32_t),
            D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    constexpr uint32_t kPassCount = static_cast<uint32_t>(Renderer::Pass::Count);
    const bool passActive[kPassCount] = { true, includeShadowAndColor, includeShadowAndColor };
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

        CopyGenericReadBuffer(gfxContext, dstPass.drawItems, L"Diag DrawItems RB",
            *srcPass.drawItemsBuffer, srcPass.templateCount, sizeof(DrawItem));
        CopyGenericReadBuffer(gfxContext, dstPass.binRanges, L"Diag BinRanges RB",
            *srcPass.binRangesBuffer, srcPass.batchCount, sizeof(BinRange));
        CopyGenericReadBuffer(gfxContext, dstPass.templates, L"Diag Templates RB",
            *srcPass.templatesBuffer, srcPass.templateCount, sizeof(IndirectDrawCommand));

        CopyDynamicBufferAndRestore(
            gfxContext,
            dstPass.args,
            L"Diag Args RB",
            *srcPass.argsBuffer,
            srcPass.templateCount,
            sizeof(IndirectDrawCommand),
            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);

        CopyDynamicBufferAndRestore(
            gfxContext,
            dstPass.commandCounts,
            L"Diag CommandCounts RB",
            *srcPass.commandCountsBuffer,
            srcPass.batchCount,
            sizeof(uint32_t),
            D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    }

    m_Recorded = true;
}

bool GpuDrivenFrameVerifier::WaitAndVerify(
    uint64_t fenceValue,
    const Scene& scene,
    const SceneTransforms& transforms,
    const BaseCamera& mainCamera,
    const BaseCamera& shadowCamera,
    DrawingMode effectiveMode,
    bool includeShadowAndColor)
{
    if (!m_Recorded)
    {
        EmitDiagnosticLine(L"[GPU Verify] FAIL: no GPU diagnostic buffers were recorded.");
        return false;
    }

    g_CommandManager.WaitForFence(fenceValue);

    // Assemble flat current-frame node world transforms matching SceneTransforms layout.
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

    ScopedReadbackMap objectsMap(m_ObjectsReadback);
    ScopedReadbackMap groupsMap(m_GroupsReadback);
    const GpuObject* objects = objectsMap.As<GpuObject>();
    const InstanceGroup* groups = groupsMap.As<InstanceGroup>();

    bool passed = true;
    std::wstring firstError;
    auto recordFailure = [&](const std::wstring& msg)
    {
        if (passed)
        {
            passed = false;
            firstError = msg;
        }
    };

    // Verify static object/group invariants first.
    uint64_t coveredObjects = 0;
    for (uint32_t g = 0; g < m_GroupCount; ++g)
    {
        if (groups[g].firstObject != coveredObjects)
        {
            std::wostringstream ss;
            ss << L"Static group=" << g << L" firstObject mismatch: expected=" << coveredObjects
               << L" actual=" << groups[g].firstObject;
            recordFailure(ss.str());
            break;
        }
        coveredObjects += groups[g].objectCount;
    }
    if (coveredObjects != m_ObjectCount)
    {
        std::wostringstream ss;
        ss << L"Static group coverage mismatch: expected=" << m_ObjectCount << L" actual=" << coveredObjects;
        recordFailure(ss.str());
    }

    // Build CPU reference sets S(v, g) and verify per-view InstanceCounts and VisibleIDs.
    std::vector<std::vector<uint32_t>> expectedVisible[GpuDrivenRenderer::kViewCount];
    uint32_t viewVisibleInstances[GpuDrivenRenderer::kViewCount] = {};
    uint32_t viewNonEmptyGroups[GpuDrivenRenderer::kViewCount] = {};

    const BaseCamera* cameras[GpuDrivenRenderer::kViewCount] = { &mainCamera, &shadowCamera };
    for (uint32_t v = 0; v < GpuDrivenRenderer::kViewCount; ++v)
    {
        if (!m_ViewReadbacks[v].active)
            continue;

        expectedVisible[v].resize(m_GroupCount);
        const AffineTransform& viewMat = reinterpret_cast<const AffineTransform&>(cameras[v]->GetViewMatrix());
        const Frustum& viewFrustum = cameras[v]->GetViewSpaceFrustum();

        for (uint32_t objID = 0; objID < m_ObjectCount; ++objID)
        {
            const GpuObject& obj = objects[objID];
            if (obj.groupID >= m_GroupCount)
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(v) << L" object=" << objID
                   << L" invalid groupID=" << obj.groupID << L" (groupCount=" << m_GroupCount << L")";
                recordFailure(ss.str());
                continue;
            }
            if (obj.transformIndex >= transforms.totalNodeCount)
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(v) << L" object=" << objID
                   << L" invalid transformIndex=" << obj.transformIndex;
                recordFailure(ss.str());
                continue;
            }

            const InstanceGroup& grp = groups[obj.groupID];
            if (objID < grp.firstObject || objID >= grp.firstObject + grp.objectCount)
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(v) << L" object=" << objID
                   << L" outside group=" << obj.groupID << L" range [" << grp.firstObject
                   << L", " << (grp.firstObject + grp.objectCount) << L")";
                recordFailure(ss.str());
                continue;
            }

            const bool keep = (effectiveMode == DrawingMode::IndirectAll) ||
                Renderer::IntersectMeshSphere(obj.localSphere, allNodeWorlds[obj.transformIndex], viewMat, viewFrustum);
            if (keep)
                expectedVisible[v][obj.groupID].push_back(objID);
        }

        ScopedReadbackMap visibleIDsMap(m_ViewReadbacks[v].visibleIDs);
        ScopedReadbackMap instanceCountsMap(m_ViewReadbacks[v].instanceCounts);
        const uint32_t* gpuVisibleIDs = visibleIDsMap.As<uint32_t>();
        const uint32_t* gpuInstanceCounts = instanceCountsMap.As<uint32_t>();

        for (uint32_t g = 0; g < m_GroupCount; ++g)
        {
            const InstanceGroup& grp = groups[g];
            const auto& expIDs = expectedVisible[v][g];
            const uint32_t gpuCount = gpuInstanceCounts[g];

            viewVisibleInstances[v] += gpuCount;
            if (gpuCount > 0)
                ++viewNonEmptyGroups[v];

            if (gpuCount > grp.objectCount || gpuCount != static_cast<uint32_t>(expIDs.size()))
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(v) << L" group=" << g
                   << L" InstanceCount mismatch: expected=" << expIDs.size()
                   << L" actual=" << gpuCount << L" (capacity=" << grp.objectCount << L")";
                recordFailure(ss.str());
                continue;
            }

            if (gpuCount == 0)
                continue;

            std::vector<uint32_t> actualIDs(gpuVisibleIDs + grp.firstObject, gpuVisibleIDs + grp.firstObject + gpuCount);
            for (uint32_t idx = 0; idx < gpuCount; ++idx)
            {
                const uint32_t id = actualIDs[idx];
                if (id < grp.firstObject || id >= grp.firstObject + grp.objectCount)
                {
                    std::wostringstream ss;
                    ss << L"View=" << ViewName(v) << L" group=" << g
                       << L" VisibleID out of group range at slot=" << idx
                       << L": actual=" << id << L" expectedRange=[" << grp.firstObject
                       << L", " << (grp.firstObject + grp.objectCount) << L")";
                    recordFailure(ss.str());
                    break;
                }
            }

            std::sort(actualIDs.begin(), actualIDs.end());
            auto dupIt = std::adjacent_find(actualIDs.begin(), actualIDs.end());
            if (dupIt != actualIDs.end())
            {
                std::wostringstream ss;
                ss << L"View=" << ViewName(v) << L" group=" << g
                   << L" duplicate VisibleID=" << *dupIt;
                recordFailure(ss.str());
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
                ss << L"View=" << ViewName(v) << L" group=" << g
                   << L" VisibleID set mismatch: expectedObject=" << firstExp
                   << L" actualObject=" << firstAct;
                recordFailure(ss.str());
            }
        }
    }

    // Verify per-pass CommandCounts and Args multisets against templates + CPU reference instance counts.
    constexpr uint32_t kPassCount = static_cast<uint32_t>(Renderer::Pass::Count);
    struct PassStats
    {
        uint32_t templates = 0;
        uint32_t candidateBatches = 0;
        uint32_t nonEmptyBatches = 0;
        uint32_t actualCommands = 0;
        uint32_t indirectCalls = 0;
        uint32_t psoSwitches = 0;
    } passStats[kPassCount] = {};

    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const Renderer::Pass passId = static_cast<Renderer::Pass>(p);
        PassReadback& passRB = m_PassReadbacks[p];
        if (!passRB.active)
            continue;

        const uint32_t viewIdx = (passId == Renderer::Pass::Shadow)
            ? GpuDrivenRenderer::kViewShadow
            : GpuDrivenRenderer::kViewMain;

        passStats[p].templates = passRB.templateCount;
        passStats[p].candidateBatches = static_cast<uint32_t>(passRB.batches.size());
        passStats[p].indirectCalls = static_cast<uint32_t>(passRB.batches.size());
        for (size_t b = 0; b < passRB.batches.size(); ++b)
        {
            if (b == 0 || passRB.batches[b].psoID != passRB.batches[b - 1].psoID)
                ++passStats[p].psoSwitches;
        }

        if (passRB.templateCount == 0 || passRB.batches.empty())
            continue;

        ScopedReadbackMap drawItemsMap(passRB.drawItems);
        ScopedReadbackMap binRangesMap(passRB.binRanges);
        ScopedReadbackMap templatesMap(passRB.templates);
        ScopedReadbackMap argsMap(passRB.args);
        ScopedReadbackMap cmdCountsMap(passRB.commandCounts);

        const DrawItem* drawItems = drawItemsMap.As<DrawItem>();
        const BinRange* binRanges = binRangesMap.As<BinRange>();
        const IndirectDrawCommand* templates = templatesMap.As<IndirectDrawCommand>();
        const IndirectDrawCommand* args = argsMap.As<IndirectDrawCommand>();
        const uint32_t* gpuCmdCounts = cmdCountsMap.As<uint32_t>();

        const uint32_t batchCount = static_cast<uint32_t>(passRB.batches.size());
        for (uint32_t b = 0; b < batchCount; ++b)
        {
            if (binRanges[b].firstCommand != passRB.batches[b].firstCommand ||
                binRanges[b].capacity != passRB.batches[b].capacity)
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" batch=" << b
                   << L" BinRange mismatch: expected=(" << passRB.batches[b].firstCommand << L"," << passRB.batches[b].capacity
                   << L") actual=(" << binRanges[b].firstCommand << L"," << binRanges[b].capacity << L")";
                recordFailure(ss.str());
            }
        }

        std::vector<std::vector<IndirectDrawCommand>> expectedBatchCmds(batchCount);
        for (uint32_t t = 0; t < passRB.templateCount; ++t)
        {
            const DrawItem& item = drawItems[t];
            if (item.groupID >= m_GroupCount || item.batchID >= batchCount)
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" template=" << t
                   << L" invalid DrawItem(group=" << item.groupID << L", batch=" << item.batchID << L")";
                recordFailure(ss.str());
                continue;
            }

            const uint32_t expInstances = static_cast<uint32_t>(expectedVisible[viewIdx][item.groupID].size());
            if (expInstances > 0)
            {
                IndirectDrawCommand expectedCmd = templates[t];
                expectedCmd.words[10] = expInstances;
                expectedBatchCmds[item.batchID].push_back(expectedCmd);
            }
        }

        for (uint32_t b = 0; b < batchCount; ++b)
        {
            const BinRange& bin = binRanges[b];
            const uint32_t gpuCount = gpuCmdCounts[b];
            auto& expCmds = expectedBatchCmds[b];

            passStats[p].actualCommands += gpuCount;
            if (gpuCount > 0)
                ++passStats[p].nonEmptyBatches;

            if (gpuCount > bin.capacity || gpuCount != static_cast<uint32_t>(expCmds.size()))
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" batch=" << b
                   << L" CommandCount mismatch: expected=" << expCmds.size()
                   << L" actual=" << gpuCount << L" (capacity=" << bin.capacity << L")";
                recordFailure(ss.str());
                continue;
            }

            if (gpuCount == 0)
                continue;

            if (static_cast<uint64_t>(bin.firstCommand) + gpuCount > passRB.templateCount)
            {
                std::wostringstream ss;
                ss << L"Pass=" << PassName(passId) << L" batch=" << b
                   << L" command range exceeds Args buffer: first=" << bin.firstCommand
                   << L" count=" << gpuCount << L" templates=" << passRB.templateCount;
                recordFailure(ss.str());
                continue;
            }

            std::vector<IndirectDrawCommand> actualCmds(args + bin.firstCommand, args + bin.firstCommand + gpuCount);
            for (uint32_t c = 0; c < gpuCount; ++c)
            {
                const uint32_t visibleBase = actualCmds[c].words[0];
                const uint32_t instCount = actualCmds[c].words[10];
                if (instCount == 0 || static_cast<uint64_t>(visibleBase) + instCount > m_ObjectCount)
                {
                    std::wostringstream ss;
                    ss << L"Pass=" << PassName(passId) << L" batch=" << b
                       << L" cmd=" << c << L" invalid instance range: visibleBase=" << visibleBase
                       << L" instanceCount=" << instCount << L" objectCount=" << m_ObjectCount;
                    recordFailure(ss.str());
                    break;
                }
                const uint32_t firstGroupID = objects[visibleBase].groupID;
                const uint32_t lastGroupID = objects[visibleBase + instCount - 1u].groupID;
                if (firstGroupID != lastGroupID)
                {
                    std::wostringstream ss;
                    ss << L"Pass=" << PassName(passId) << L" batch=" << b
                       << L" cmd=" << c << L" spans multiple groups: firstGroup=" << firstGroupID
                       << L" lastGroup=" << lastGroupID;
                    recordFailure(ss.str());
                    break;
                }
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
                    recordFailure(ss.str());
                    break;
                }
            }
        }
    }

    // Print structured diagnostic summary.
    {
        std::wostringstream header;
        header << L"[GPU Verify] " << (passed ? L"PASS" : L"FAIL")
               << L" | mode=" << ModeName(effectiveMode)
               << L" | SSAO::DebugDraw=" << (includeShadowAndColor ? L"false" : L"true")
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

        if (!passed)
            EmitDiagnosticLine(L"  FirstError: " + firstError);
    }

    return passed;
}
