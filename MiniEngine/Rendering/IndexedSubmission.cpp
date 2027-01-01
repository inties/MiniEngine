#include "IndexedSubmission.h"

#include "GpuDiagnosticResources.h"
#include "IndexedPipeline.h"
#include "IndirectDrawLayout.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"
#include "../Core/CommandSignature.h"
#include "../Core/EngineProfiling.h"

#include <algorithm>
#include <cstring>

#include "CompiledShaders/CullInstancesCS.h"
#include "CompiledShaders/BuildDrawCommandsCS.h"

using namespace Graphics;

namespace
{
    struct alignas(16) BuildConstants
    {
        uint32_t templateCount;
        uint32_t dispatchBase;
        uint32_t reserved0;
        uint32_t reserved1;
    };

    static_assert(sizeof(BuildConstants) == 16, "BuildConstants must be 16 bytes");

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

    std::unique_ptr<RootSignature> s_CullRootSig;
    std::unique_ptr<RootSignature> s_BuildRootSig;
    std::unique_ptr<ComputePSO> s_CullPSO;
    std::unique_ptr<ComputePSO> s_BuildPSO;
    std::unique_ptr<CommandSignature> s_CommandSignature;

    void CreateDeviceResources()
    {
        if (s_CommandSignature)
            return;

        s_CullRootSig = std::make_unique<RootSignature>(kNumGpuCullRootBindings, 0);
        Renderer::InitCullBindings(*s_CullRootSig);
        s_CullRootSig->Finalize(L"GpuCullRootSig");
        s_CullPSO = std::make_unique<ComputePSO>(L"Renderer: Cull Instances CS");
        s_CullPSO->SetRootSignature(*s_CullRootSig);
        s_CullPSO->SetComputeShader(g_pCullInstancesCS, sizeof(g_pCullInstancesCS));
        s_CullPSO->Finalize();

        IndexedPipeline::Indirect.Initialize();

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
        (*s_CommandSignature)[0].Constant(IndexedPipeline::kGpuVisibleBase, 0, 1);
        (*s_CommandSignature)[1].VertexBufferView(0);
        (*s_CommandSignature)[2].IndexBufferView();
        (*s_CommandSignature)[3].DrawIndexed();
        s_CommandSignature->Finalize(&IndexedPipeline::Indirect.Root());
    }

    uint32_t PassIndex(RenderPass pass)
    {
        return static_cast<uint32_t>(std::find(kIndirectPasses.begin(), kIndirectPasses.end(), pass) - kIndirectPasses.begin());
    }

    struct PassBuildData
    {
        std::vector<DrawItem> drawItems;
        std::vector<BinRange> binRanges;
        std::vector<IndirectDrawCommand> templates;
        std::vector<PipelineBatch> batches;
    };

    struct TemplateRow
    {
        uint32_t psoID = 0;
        uint32_t groupID = 0;
        uint32_t drawIndex = 0;
        IndirectDrawCommand command = {};
    };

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

    bool BuildPassTemplatesAndBatches(
        const IndexedGeometryResources& indexed,
        const std::vector<InstanceGroupKey>& keys,
        const std::vector<InstanceGroup>& groups,
        PassBuildData& out,
        RenderPass pass,
        std::wstring& unavailableReasonOut)
    {
        const uint32_t passIdx = PassIndex(pass);
        std::vector<TemplateRow> rows;

        for (uint32_t g = 0; g < static_cast<uint32_t>(keys.size()); ++g)
        {
            const InstanceGroupKey& key = keys[g];
            const uint32_t psoID = key.passPSO[passIdx];
            if (psoID == kInvalidPipeline)
                continue;
            const auto& geometry = indexed.geometries[key.geometryIndex];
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
        out.drawItems.resize(static_cast<size_t>(templateCount));
        out.templates.resize(static_cast<size_t>(templateCount));

        uint32_t runStart = 0;
        while (runStart < templateCount)
        {
            const uint32_t psoID = rows[runStart].psoID;
            uint32_t runEnd = runStart + 1u;
            while (runEnd < templateCount && rows[runEnd].psoID == psoID)
                ++runEnd;

            const uint32_t batchID = static_cast<uint32_t>(out.batches.size());
            const uint32_t capacity = runEnd - runStart;
            out.batches.push_back({ psoID, runStart, capacity });
            out.binRanges.push_back({ runStart, capacity });

            for (uint32_t i = runStart; i < runEnd; ++i)
            {
                out.drawItems[i] = { rows[i].groupID, batchID };
                out.templates[i] = rows[i].command;
            }

            runStart = runEnd;
        }

        return true;
    }
}

bool IndexedSubmission::InitializeDeviceResources(std::wstring& reason)
{
    CreateDeviceResources();
    if (!s_CullPSO->GetPipelineStateObject())
    {
        reason = L"Could not create the instance culling pipeline.";
        return false;
    }
    if (!s_CommandSignature->GetSignature() || !s_BuildPSO->GetPipelineStateObject())
    {
        reason = L"Could not create GPU indirect command or compute pipelines.";
        return false;
    }
    return true;
}

uint32_t IndexedSubmission::ResolvePipeline(const MeshPipelineKey& key)
{
    return IndexedPipeline::Indirect.Resolve(key);
}

GpuInitResult IndexedSubmission::Initialize(const std::vector<InstanceGroupKey>& keys,
    const std::vector<InstanceGroup>& groups, std::wstring& reason)
{
    PassBuildData passData[kPassCount];
    for (uint32_t p = 0; p < kPassCount; ++p)
        if (!BuildPassTemplatesAndBatches(m_Geometry, keys, groups, passData[p], kIndirectPasses[p], reason))
            return GpuInitResult::Unavailable;

    const wchar_t* passNames[kPassCount] = { L"Depth", L"Opaque", L"Shadow" };
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        PassBuffers& dst = m_Passes[p];
        dst.templateCount = static_cast<uint32_t>(passData[p].templates.size());
        dst.batches = std::move(passData[p].batches);

        if (dst.templateCount > 0)
        {
            const std::wstring prefix = std::wstring(L"GPU ") + passNames[p];
            Renderer::CreateStaticBuffer(dst.drawItemsBuffer, prefix + L" DrawItems",
                dst.templateCount, sizeof(DrawItem), passData[p].drawItems.data());
            Renderer::CreateStaticBuffer(dst.binRangesBuffer, prefix + L" BinRanges",
                static_cast<uint32_t>(passData[p].binRanges.size()), sizeof(BinRange), passData[p].binRanges.data());
            Renderer::CreateStaticBuffer(dst.templatesBuffer, prefix + L" Templates",
                dst.templateCount, sizeof(IndirectDrawCommand), passData[p].templates.data());
            dst.argsBuffer.Create(prefix + L" Args", dst.templateCount, sizeof(IndirectDrawCommand));
            dst.commandCountsBuffer.Create(prefix + L" CommandCounts",
                static_cast<uint32_t>(dst.batches.size()), sizeof(uint32_t));
        }
    }
    return GpuInitResult::Ready;
}

void IndexedSubmission::ShutdownDeviceResources()
{
    s_CommandSignature.reset();
    s_BuildPSO.reset();
    s_CullPSO.reset();
    s_BuildRootSig.reset();
    s_CullRootSig.reset();
    IndexedPipeline::Indirect.Shutdown();
}

void IndexedSubmission::BeginCull(ComputeContext& compute)
{
    compute.SetRootSignature(*s_CullRootSig);
    compute.SetPipelineState(*s_CullPSO);
}

void IndexedSubmission::DispatchBuild(GraphicsContext& gfxContext, RenderPass passId, const GpuBuffer& instanceCounts)
{
    PassBuffers& pass = m_Passes[PassIndex(passId)];
    if (pass.templateCount == 0 || pass.batches.empty())
        return;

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
    compute.SetBufferSRV(kBuildInstanceCountsSRV, instanceCounts);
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

void IndexedSubmission::BuildCommands(GraphicsContext& context, uint32_t viewIndex, bool needColor,
    const GpuBuffer& instanceCounts)
{
    for (uint32_t p = 0; p < kPassCount; ++p)
    {
        const RenderPass pass = kIndirectPasses[p];
        if (GetViewForPass(pass) != viewIndex || (pass == RenderPass::Opaque && !needColor) ||
            m_Passes[p].templateCount == 0)
            continue;
        const wchar_t* timers[] = {L"GPU Build Depth", L"GPU Build Opaque", L"GPU Build Shadow"};
        ScopedTimer _prof(timers[p], context);
        DispatchBuild(context, pass, instanceCounts);
    }
}

void IndexedSubmission::Draw(GraphicsContext& context, const RenderScene& data, const RenderView& view,
    RenderPass passId, const GpuBuffer& objects, const GpuBuffer& visibleInstances)
{
    PassBuffers& pass = m_Passes[PassIndex(passId)];
    if (pass.batches.empty())
        return;

    IndexedPipeline::Indirect.BindIndirect(context, data, view, objects, visibleInstances);

    for (uint32_t i = 0; i < pass.batches.size(); ++i)
    {
        const PipelineBatch& batch = pass.batches[i];
        context.SetPipelineState(IndexedPipeline::Indirect.Get(batch.psoID));
        context.ExecuteIndirect(*s_CommandSignature, pass.argsBuffer,
            uint64_t(batch.firstCommand) * INDIRECT_DRAW_BYTE_STRIDE, batch.capacity,
            &pass.commandCountsBuffer, uint64_t(i) * sizeof(uint32_t));
    }
}

void IndexedSubmission::GetDiagnosticResources(DiagnosticResources& res)
{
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
}
