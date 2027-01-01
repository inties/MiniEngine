#include "MeshletSubmission.h"
#include "../Core/CommandContext.h"

#include <map>

GpuInitResult MeshletSubmission::Initialize(const std::vector<InstanceGroupKey>& keys,
    const std::vector<InstanceGroup>& groups, std::wstring& reason)
{
    constexpr uint32_t limit = MESH_SEGMENT_LIMIT;
    std::vector<GroupInfo> infos(keys.size());
    for (size_t i = 0; i < keys.size(); ++i)
    {
        infos[i].geometryIndex = keys[i].geometryIndex;
        infos[i].meshletCount = geometry.geometries[keys[i].geometryIndex].data.meshletCount;
    }

    signature[0].Constant(MeshletPipeline::Constants, 0, MESH_X_OFFSET / sizeof(uint32_t));
    signature[1].DispatchMesh();
    signature.Finalize(&pipeline.Root());
    if (!signature.GetSignature())
    {
        reason = L"Could not create Meshlet command signature.";
        return GpuInitResult::Error;
    }

    for (size_t p = 0; p < kIndirectPasses.size(); ++p)
    {
        auto& pass = passes[p];
        std::map<uint32_t, std::vector<uint32_t>> byPipeline;
        for (uint32_t i = 0; i < keys.size(); ++i)
            if (keys[i].passPSO[p] != kInvalidPipeline && infos[i].meshletCount)
                byPipeline[keys[i].passPSO[p]].push_back(i);

        std::vector<Dispatch> dispatches;
        uint64_t tasks = 0;
        for (const auto& batch : byPipeline)
        {
            const uint32_t start = uint32_t(dispatches.size());
            const uint64_t taskBase = tasks;
            for (uint32_t i : batch.second)
            {
                auto& info = infos[i];
                const auto& group = groups[i];
                pass.capacity += uint64_t(group.objectCount) * info.meshletCount;
                info.dispatch[p] = start;
                tasks += uint64_t(group.objectCount) * ((info.meshletCount - 1) / MESH_AS_THREADS + 1);
                if (tasks > UINT32_MAX / MESH_TASK_BYTES)
                {
                    reason = L"Meshlet task list exceeds 32-bit byte addressing.";
                    return GpuInitResult::Unavailable;
                }
            }
            const uint32_t taskCount = uint32_t(tasks - taskBase);
            for (uint32_t j = 0; j < taskCount; j += limit)
                dispatches.push_back({uint32_t(taskBase) + j, taskCount, 0, 0, 1, 1});
            pass.batches.push_back({batch.first, start, uint32_t(dispatches.size()) - start});
        }
        if (dispatches.empty())
            continue;
        const uint32_t heads = uint32_t(dispatches.size());
        const uint64_t bytes = tasks * MESH_TASK_BYTES + uint64_t(heads) * sizeof(Dispatch);
        if (bytes > UINT32_MAX)
        {
            reason = L"Meshlet dispatch buffer exceeds 32-bit byte addressing.";
            return GpuInitResult::Unavailable;
        }
        // Dispatch headers and their compact AS task lists share one UAV.
        for (auto& cmd : dispatches)
            cmd.taskOffset = heads * MESH_COMMAND_BYTES + MESH_TASK_BYTES * cmd.taskOffset;
        GpuDrivenRenderer::CreateStaticBuffer(pass.zero, L"Meshlet dispatch headers", heads, sizeof(Dispatch), dispatches.data());
        pass.args.Create(L"Meshlet dispatches and tasks", uint32_t(bytes / sizeof(uint32_t)), sizeof(uint32_t));
    }

    GpuDrivenRenderer::CreateStaticBuffer(groupTable, L"Meshlet groups", uint32_t(infos.size()), sizeof(GroupInfo), infos.data());
    return GpuInitResult::Ready;
}

bool MeshletSubmission::BeginVerification(bool needColor)
{
    uint64_t descriptors = 0;
    for (const auto& g : geometry.geometries)
        descriptors += g.data.meshletCount;
    if (descriptors > UINT32_MAX / sizeof(MeshletDesc))
        return false;

    const size_t count = needColor ? kIndirectPasses.size() : 1;
    constexpr uint32_t regions = 2;
    for (size_t p = 0; p < count; ++p)
        if (passes[p].capacity > (UINT32_MAX - 16) / (16 * regions))
            return false;
    for (size_t p = 0; p < count; ++p)
    {
        auto& pass = passes[p];
        if (FAILED(pass.records.TryCreate(L"Meshlet verification", 1 + regions * uint32_t(pass.capacity), 16, D3D12_HEAP_TYPE_DEFAULT)))
        {
            EndVerification();
            return false;
        }
    }
    if (FAILED(objectIDs[0].TryCreate(L"Main object IDs", uint32_t(itemIndices.size()), 4, D3D12_HEAP_TYPE_DEFAULT)) ||
        (needColor && FAILED(objectIDs[1].TryCreate(L"Shadow object IDs", uint32_t(itemIndices.size()), 4, D3D12_HEAP_TYPE_DEFAULT))))
    {
        EndVerification();
        return false;
    }
    return true;
}

void MeshletSubmission::EndVerification()
{
    for (auto& pass : passes)
        pass.records.Destroy();
    for (auto& ids : objectIDs)
        ids.Destroy();
}

void MeshletSubmission::Draw(GraphicsContext& context, const GpuBuffer& visible, const RenderScene& data,
    const RenderView& view, RenderPass passId, bool verify)
{
    auto& pass = passes[size_t(passId)];
    if (pass.batches.empty())
        return;
    pipeline.Bind(context, data, geometry, view);
    context.SetBufferSRV(MeshletPipeline::Instances, visible);
    context.SetBufferSRV(MeshletPipeline::Tasks, pass.args);
    context.SetDynamicConstantBufferView(MeshletPipeline::Frustum, sizeof(CullConstants),
        &constants[GpuDrivenRenderer::GetViewForPass(passId)]);
    if (verify)
    {
        context.FillBuffer(pass.records, 0, 0u, 16);
        context.TransitionResource(pass.records, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true);
        context.SetBufferUAV(MeshletPipeline::Records, pass.records);
    }
    for (uint32_t i = 0; i < pass.batches.size(); ++i)
    {
        const auto& batch = pass.batches[i];
        context.SetPipelineState(pipeline.Get(batch.psoID, verify));
        if (verify)
            context.SetConstants(MeshletPipeline::VerifyConstants, i, uint32_t(pass.capacity));
        context.ExecuteIndirect(signature, pass.args, uint64_t(batch.firstCommand) * sizeof(Dispatch), batch.capacity);
    }
}
