#include "MeshletSubmission.h"
#include "../Core/CommandContext.h"

#include <algorithm>

GpuInitResult MeshletSubmission::Initialize(std::vector<GroupInfo>& infos, const std::vector<InstanceGroup>& groups,
    const std::vector<GpuObject>& objects, std::wstring& reason)
{
    constexpr uint32_t limit = MESH_SEGMENT_LIMIT;
    for (auto& info : infos)
    {
        info.meshletCount = geometry.geometries[info.geometryIndex].data.meshletCount;
        if (info.meshletCount)
            info.instancesPerSegment = std::min(limit, limit * MESH_AS_THREADS / std::min(limit, info.meshletCount));
    }

    signature[0].Constant(MeshletPipeline::Constants, 0, 5);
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
        // Replace the initial pipeline IDs with command offsets only after grouping this pass.
        std::map<uint32_t, std::vector<uint32_t>> byPipeline;
        for (uint32_t i = 0; i < infos.size(); ++i)
        {
            auto& info = infos[i];
            if (info.first[p] != kInvalidPipeline && info.meshletCount)
                byPipeline[info.first[p]].push_back(i);
            info.first[p] = UINT32_MAX;
        }

        std::vector<Command> commands;
        std::vector<Dispatch> dispatches;
        uint64_t tasks = 0;
        for (const auto& batch : byPipeline)
        {
            const uint32_t first = uint32_t(commands.size());
            const uint32_t start = uint32_t(dispatches.size());
            const uint64_t taskBase = tasks;
            for (uint32_t i : batch.second)
            {
                auto& info = infos[i];
                const auto& group = groups[i];
                const uint64_t h = info.instancesPerSegment;
                const uint64_t rows = (group.objectCount + h - 1) / h;
                const uint64_t columns = (uint64_t(info.meshletCount) + limit - 1) / limit;
                if (commands.size() + rows * columns > UINT32_MAX / sizeof(Command))
                {
                    reason = L"Meshlet commands exceed 32-bit byte addressing.";
                    return GpuInitResult::Unavailable;
                }
                pass.capacity += uint64_t(group.objectCount) * info.meshletCount;
                info.first[p] = uint32_t(commands.size());
                info.dispatch[p] = start;
                tasks += uint64_t(group.objectCount) * ((info.meshletCount - 1) / MESH_AS_THREADS + 1);
                if (tasks > UINT32_MAX / MESH_TASK_BYTES)
                {
                    reason = L"Meshlet task list exceeds 32-bit byte addressing.";
                    return GpuInitResult::Unavailable;
                }
                for (uint32_t a = 0; a < group.objectCount; a += info.instancesPerSegment)
                {
                    const uint32_t count = std::min(info.instancesPerSegment, group.objectCount - a);
                    for (uint32_t b = 0; b < info.meshletCount; )
                    {
                        const uint32_t width = std::min(limit, info.meshletCount - b);
                        commands.push_back({info.geometryIndex, group.firstObject + a, b, width, 0, width, count, 1});
                        b += width;
                    }
                }
            }
            pass.batches.push_back({batch.first, first, uint32_t(commands.size()) - first});
            // GPU Cull merges all geometry for this PSO. Indirect All keeps the original 2D commands.
            const uint32_t taskCount = uint32_t(tasks - taskBase);
            for (uint32_t j = 0; j < taskCount; j += limit)
                dispatches.push_back({uint32_t(taskBase) + j, taskCount, {}, 0, 0, 1, 1});
            pass.dispatches.push_back({batch.first, start, uint32_t(dispatches.size()) - start});
        }
        if (commands.empty())
            continue;
        const uint32_t count = uint32_t(commands.size());
        GpuDrivenRenderer::CreateStaticBuffer(pass.all, L"Meshlet all", count, sizeof(Command), commands.data());
        const uint32_t heads = uint32_t(dispatches.size());
        if (tasks * MESH_TASK_BYTES + uint64_t(heads) * sizeof(Dispatch) > UINT32_MAX)
        {
            reason = L"Meshlet dispatch buffer exceeds 32-bit byte addressing.";
            return GpuInitResult::Unavailable;
        }
        // Dispatch headers and their compact AS task lists share one UAV.
        for (auto& cmd : dispatches)
            cmd.taskOffset = heads * MESH_COMMAND_BYTES + MESH_TASK_BYTES * cmd.taskOffset;
        GpuDrivenRenderer::CreateStaticBuffer(pass.zero, L"Meshlet dispatch headers", heads, sizeof(Dispatch), dispatches.data());
        pass.args.Create(L"Meshlet dispatches and tasks", heads * (MESH_COMMAND_BYTES / MESH_TASK_BYTES) + uint32_t(tasks), MESH_TASK_BYTES);
    }

    std::vector<Instance> instances;
    instances.reserve(objects.size());
    for (const auto& obj : objects)
        instances.push_back({obj.transformIndex, obj.materialIndex});
    GpuDrivenRenderer::CreateStaticBuffer(allInstances, L"All instances", uint32_t(instances.size()), sizeof(Instance), instances.data());
    GpuDrivenRenderer::CreateStaticBuffer(groupTable, L"Meshlet groups", uint32_t(infos.size()), sizeof(GroupInfo), infos.data());
    return GpuInitResult::Ready;
}

bool MeshletSubmission::BeginVerification(bool needColor, bool cull)
{
    uint64_t descriptors = 0;
    for (const auto& g : geometry.geometries)
        descriptors += g.data.meshletCount;
    if (descriptors > UINT32_MAX / sizeof(MeshletDesc))
        return false;

    const size_t count = needColor ? kIndirectPasses.size() : 1;
    const uint32_t regions = cull ? 2 : 1;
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
    if (cull && (FAILED(objectIDs[0].TryCreate(L"Main object IDs", uint32_t(itemIndices.size()), 4, D3D12_HEAP_TYPE_DEFAULT)) ||
        (needColor && FAILED(objectIDs[1].TryCreate(L"Shadow object IDs", uint32_t(itemIndices.size()), 4, D3D12_HEAP_TYPE_DEFAULT)))))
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
    const RenderView& view, RenderPass passId, DrawingMode mode, bool verify)
{
    auto& pass = passes[size_t(passId)];
    if (pass.batches.empty())
        return;
    const bool cull = mode == DrawingMode::GpuCull;
    pipeline.Bind(context, data, geometry, view);
    context.SetBufferSRV(MeshletPipeline::Instances, cull ? visible : allInstances);
    if (cull)
        context.SetDynamicConstantBufferView(MeshletPipeline::Frustum, sizeof(CullConstants),
            &constants[GpuDrivenRenderer::GetViewForPass(passId)]);
    if (verify)
    {
        context.FillBuffer(pass.records, 0, 0u, 16);
        context.TransitionResource(pass.records, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, true);
        context.SetBufferUAV(MeshletPipeline::Records, pass.records);
    }
    auto& args = cull ? static_cast<ByteAddressBuffer&>(pass.args) : pass.all;
    if (cull)
        context.SetBufferSRV(MeshletPipeline::Tasks, args);
    const auto& batches = cull ? pass.dispatches : pass.batches;
    for (uint32_t i = 0; i < batches.size(); ++i)
    {
        const auto& batch = batches[i];
        context.SetPipelineState(pipeline.Get(batch.psoID, cull, verify));
        if (verify)
            context.SetConstants(MeshletPipeline::VerifyConstants, i, uint32_t(pass.capacity));
        context.ExecuteIndirect(signature, args, uint64_t(batch.firstCommand) * sizeof(Command), batch.capacity);
    }
}
