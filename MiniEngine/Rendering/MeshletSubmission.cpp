#include "MeshletSubmission.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"
#include "../Core/EngineProfiling.h"
#include "../Core/GraphicsCommon.h"

#include "CompiledShaders/ExpandMeshletsCS.h"
#include "CompiledShaders/BuildComputeArgsCS.h"
#include "CompiledShaders/CullMeshletsCS.h"
#include "CompiledShaders/BinMeshletsCS.h"
#include "CompiledShaders/BuildMeshDispatchArgsCS.h"

#include <algorithm>

namespace
{
    constexpr uint32_t kGroups = 65535, kThreads = 64, kItems = kGroups * kThreads;
    constexpr auto kRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto kIndirect = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    static_assert(sizeof(D3D12_DISPATCH_MESH_ARGUMENTS) == 12 && sizeof(D3D12_DISPATCH_ARGUMENTS) == 12);
}

bool MeshletSubmission::Kernel::Initialize(const wchar_t* name, uint32_t inputCount,
    D3D12_SHADER_BYTECODE shader, bool models)
{
    const uint32_t table = inputCount + 3;
    root.Reset(table + uint32_t(models));
    root[0].InitAsConstantBuffer(0);
    for (uint32_t i = 0; i < inputCount; ++i)
        root[i + 1].InitAsBufferSRV(i);
    root[inputCount + 1].InitAsBufferUAV(0);
    root[inputCount + 2].InitAsBufferUAV(1);
    if (models)
        root[table].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_ALL, 4);
    root.Finalize(name, D3D12_ROOT_SIGNATURE_FLAG_NONE, models ? 1u << table : 0);
    pso.SetRootSignature(root);
    pso.SetComputeShader(shader);
    pso.Finalize();
    return pso.GetPipelineStateObject() != nullptr;
}

void MeshletSubmission::Kernel::Bind(GraphicsContext& context, std::initializer_list<const GpuBuffer*> inputs,
    GpuBuffer& data, GpuBuffer& counts, uint32_t firstModel)
{
    auto& cs = context.GetComputeContext();
    cs.TransitionResource(data, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cs.TransitionResource(counts, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    cs.SetRootSignature(root);
    cs.SetPipelineState(pso);
    uint32_t slot = 1;
    for (auto input : inputs)
        cs.SetBufferSRV(slot++, *input);
    cs.SetBufferUAV(slot++, data);
    cs.SetBufferUAV(slot++, counts);
    if (firstModel != UINT32_MAX)
    {
        Renderer::BindSceneHeaps(context);
        cs.SetDescriptorTable(slot, Renderer::TextureHandle(firstModel));
    }
}

GpuInitResult MeshletSubmission::Initialize(std::vector<GroupInfo>& infos,
    const std::vector<InstanceGroup>& groups, std::wstring& reason)
{
    uint64_t capacity = 0;
    for (size_t i = 0; i < infos.size(); ++i)
    {
        const uint64_t count = uint64_t(groups[i].objectCount) * geometry.geometries[infos[i].geometryIndex].data.meshletCount;
        capacity += count;
        if (capacity > UINT32_MAX / sizeof(Pair))
        {
            reason = L"Meshlet candidate capacity exceeds 32-bit byte addressing.";
            return GpuInitResult::Unavailable;
        }
        // Convert the group's pipeline IDs to pass-local bin indices.
        for (size_t p = 0; p < kIndirectPasses.size(); ++p)
        {
            auto& id = infos[i].bins[p];
            if (id == kInvalidPipeline)
                continue;
            auto& batches = passes[p].batches;
            uint32_t index = 0;
            while (index < batches.size() && batches[index].psoID != id)
                ++index;
            if (index == batches.size())
                batches.push_back({id, 0, 0});
            batches[index].capacity += uint32_t(count);
            id = index;
        }
    }
    if (!capacity)
    {
        reason = L"No Meshlet candidates.";
        return GpuInitResult::Unavailable;
    }

    signature[0].DispatchMesh();
    signature.Finalize();
    if (!signature.GetSignature() ||
        !expand.Initialize(L"Expand Meshlets", 6, {g_pExpandMeshletsCS, sizeof(g_pExpandMeshletsCS)}) ||
        !buildCompute.Initialize(L"Build Compute Args", 1, {g_pBuildComputeArgsCS, sizeof(g_pBuildComputeArgsCS)}) ||
        !cull.Initialize(L"Cull Meshlets", 6, {g_pCullMeshletsCS, sizeof(g_pCullMeshletsCS)}, true) ||
        !bin.Initialize(L"Bin Meshlets", 5, {g_pBinMeshletsCS, sizeof(g_pBinMeshletsCS)}) ||
        !buildMesh.Initialize(L"Build Mesh Args", 2, {g_pBuildMeshDispatchArgsCS, sizeof(g_pBuildMeshDispatchArgsCS)}))
    {
        reason = L"Could not create Meshlet indirect command or compute pipelines.";
        return GpuInitResult::Error;
    }

    // Object count already fits a 32-byte record. Group, bin and segment
    // tables are smaller (one partial segment per bin plus full segments).
    GpuDrivenRenderer::CreateStaticBuffer(groupTable, L"Meshlet groups", uint32_t(infos.size()), sizeof(GroupInfo), infos.data());
    const uint32_t chunks = uint32_t((capacity + kItems - 1) / kItems);
    for (auto& view : views)
    {
        view.candidates.Create(L"Meshlet candidates", uint32_t(capacity), sizeof(Pair));
        view.candidateCount.Create(L"Meshlet candidate count", 1, 4);
        view.visible.Create(L"Visible meshlets", uint32_t(capacity), sizeof(Pair));
        view.visibleCount.Create(L"Visible meshlet count", 1, 4);
        view.computeArgs.Create(L"Meshlet compute args", chunks, sizeof(D3D12_DISPATCH_ARGUMENTS));
        view.computeCounts.Create(L"Meshlet compute counts", chunks, 4);
    }
    for (auto& pass : passes)
    {
        if (pass.batches.empty())
            continue;
        uint32_t first = 0;
        std::vector<BinRange> ranges;
        for (auto& batch : pass.batches)
        {
            batch.firstCommand = first;
            for (uint32_t offset = 0; offset < batch.capacity; offset += kGroups)
                pass.segments.push_back({uint32_t(ranges.size()), offset});
            ranges.push_back({first, batch.capacity});
            first += batch.capacity;
        }
        const uint32_t bins = uint32_t(ranges.size());
        const uint32_t segments = uint32_t(pass.segments.size());
        GpuDrivenRenderer::CreateStaticBuffer(pass.ranges, L"Meshlet ranges", bins, sizeof(BinRange), ranges.data());
        GpuDrivenRenderer::CreateStaticBuffer(pass.segmentTable, L"Meshlet segments", segments, sizeof(Segment), pass.segments.data());
        pass.indices.Create(L"Binned meshlets", first, 4);
        pass.binCounts.Create(L"Meshlet bin counts", bins, 4);
        pass.args.Create(L"DispatchMesh args", segments, sizeof(D3D12_DISPATCH_MESH_ARGUMENTS));
        pass.commandCounts.Create(L"DispatchMesh counts", segments, 4);
    }
    return GpuInitResult::Ready;
}

void MeshletSubmission::Prepare(GraphicsContext& context, GpuDrivenRenderer& gpu, const RenderScene& scene,
    GpuDrivenRenderer::View viewID, bool needColor, CullConstants& constants)
{
    const auto& instances = gpu.m_Views[viewID];
    auto& view = views[viewID];
    auto& cs = context.GetComputeContext();
    const uint32_t chunks = view.computeArgs.GetElementCount();

    // All kernels write one data buffer and its counts. A chunk may append
    // to the previous chunk's counters, even when the dispatch is indirect.
    enum class Dispatch { ExpandSlots, BuildArgs, Indirect };
    const auto dispatch = [&](GpuBuffer& data, GpuBuffer& counts, uint32_t count, Dispatch type)
    {
        const bool perSlot = type == Dispatch::ExpandSlots;
        constants.objectCount = count;
        const uint32_t limit = perSlot ? kGroups : kItems;
        for (uint32_t base = 0; base < count; base += limit)
        {
            if (base != 0)
            {
                cs.InsertUAVBarrier(data);
                cs.InsertUAVBarrier(counts);
            }
            constants.dispatchBase = base;
            cs.SetDynamicConstantBufferView(0, sizeof(constants), &constants);
            if (type == Dispatch::Indirect)
            {
                const uint32_t i = base / kItems;
                cs.ExecuteIndirect(Graphics::DispatchIndirectCommandSignature, view.computeArgs, 12ull * i,
                    1, &view.computeCounts, 4ull * i);
            }
            else
            {
                const uint32_t n = std::min(limit, count - base);
                cs.Dispatch(perSlot ? n : (n + kThreads - 1) / kThreads, 1, 1);
            }
        }
        const auto state = type == Dispatch::BuildArgs ? kIndirect : kRead;
        cs.TransitionResource(data, state);
        cs.TransitionResource(counts, state);
    };
    const auto computeArgs = [&](const GpuBuffer& count)
    {
        ScopedTimer timer(&count == &view.candidateCount ? L"Meshlet Cull Args" : L"Meshlet Bin Args", context);
        buildCompute.Bind(context, {&count}, view.computeArgs, view.computeCounts);
        dispatch(view.computeArgs, view.computeCounts, chunks, Dispatch::BuildArgs);
    };

    {
        ScopedTimer timer(L"Expand Meshlets", context);
        cs.FillBuffer(view.candidateCount, 0, 0u, 4);
        expand.Bind(context, {&gpu.m_ObjectsBuffer, &gpu.m_GroupsBuffer, &instances.visibleIDs,
            &instances.instanceCounts, &groupTable, &geometry.table}, view.candidates, view.candidateCount);
        dispatch(view.candidates, view.candidateCount, gpu.m_ObjectCount, Dispatch::ExpandSlots);
    }
    computeArgs(view.candidateCount);
    {
        ScopedTimer timer(L"Cull Meshlets", context);
        cs.FillBuffer(view.visibleCount, 0, 0u, 4);
        cull.Bind(context, {&view.candidates, &view.candidateCount, &gpu.m_ObjectsBuffer, &groupTable,
            &scene.transforms.buffer, &geometry.table}, view.visible, view.visibleCount, geometry.firstSRV);
        dispatch(view.visible, view.visibleCount, view.candidates.GetElementCount(), Dispatch::Indirect);
    }
    computeArgs(view.visibleCount);
    for (uint32_t p = 0; p < kIndirectPasses.size(); ++p)
    {
        auto& pass = passes[p];
        const auto id = kIndirectPasses[p];
        if (pass.batches.empty() || GpuDrivenRenderer::GetViewForPass(id) != viewID ||
            (!needColor && id == RenderPass::Opaque))
            continue;
        {
            const wchar_t* names[] = {L"Bin Meshlets Depth", L"Bin Meshlets Opaque", L"Bin Meshlets Shadow"};
            ScopedTimer timer(names[p], context);
            cs.FillBuffer(pass.binCounts, 0, 0u, pass.binCounts.GetBufferSize());
            constants.passIndex = p;
            bin.Bind(context, {&view.visible, &view.visibleCount, &gpu.m_ObjectsBuffer, &groupTable, &pass.ranges},
                pass.indices, pass.binCounts);
            dispatch(pass.indices, pass.binCounts, view.visible.GetElementCount(), Dispatch::Indirect);
        }
        {
            const wchar_t* names[] = {L"Build DispatchMesh Depth", L"Build DispatchMesh Opaque", L"Build DispatchMesh Shadow"};
            ScopedTimer timer(names[p], context);
            buildMesh.Bind(context, {&pass.binCounts, &pass.segmentTable}, pass.args, pass.commandCounts);
            dispatch(pass.args, pass.commandCounts, uint32_t(pass.segments.size()), Dispatch::BuildArgs);
        }
    }
    cs.FlushResourceBarriers();
}

void MeshletSubmission::Draw(GraphicsContext& context, const GpuBuffer& objects, const RenderScene& data,
    const RenderView& view, RenderPass id)
{
    auto& pass = passes[size_t(id)];
    if (pass.batches.empty())
        return;

    pipeline.Bind(context, data, geometry, view);
    context.SetBufferSRV(MeshletPipeline::Objects, objects);
    context.SetBufferSRV(MeshletPipeline::Groups, groupTable);
    context.SetBufferSRV(MeshletPipeline::Visible, views[GpuDrivenRenderer::GetViewForPass(id)].visible);
    context.SetBufferSRV(MeshletPipeline::Indices, pass.indices);
    for (uint32_t i = 0; i < pass.segments.size(); ++i)
    {
        const auto& segment = pass.segments[i];
        const auto& batch = pass.batches[segment.bin];
        if (segment.offset == 0)
            context.SetPipelineState(pipeline.Get(batch.psoID));
        context.SetConstant(MeshletPipeline::Constants, 0, batch.firstCommand + segment.offset);
        context.ExecuteIndirect(signature, pass.args, 12ull * i, 1, &pass.commandCounts, 4ull * i);
    }
}
