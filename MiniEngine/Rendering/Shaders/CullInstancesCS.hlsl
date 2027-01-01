#include "SceneData.hlsli"
#include "GpuScene.hlsli"

#include "CullConstants.hlsli"

StructuredBuffer<GpuObject> Objects         : register(t0);
StructuredBuffer<InstanceGroup> Groups      : register(t1);
StructuredBuffer<TransformData> Transforms                : register(t2);
RWByteAddressBuffer VisibleIDs              : register(u0);
RWByteAddressBuffer InstanceCounts          : register(u1);

#ifdef MESHLET_CULL
#include "MeshletFrustum.hlsli"
#include "MeshletData.hlsli"

StructuredBuffer<GroupInfo> MeshGroups : register(t3);
RWByteAddressBuffer DepthCommands : register(u2);
RWByteAddressBuffer ColorCommands : register(u3);
#ifdef VERIFY_MESHLETS
RWByteAddressBuffer ObjectIDs : register(u4);
#endif

uint ReserveTasks(RWByteAddressBuffer commands, uint dispatch, uint count)
{
    // The common case uses DispatchMesh.X itself as the append counter.
    uint offset = dispatch * MESH_COMMAND_BYTES;
    uint2 header = commands.Load2(offset);
    uint base;
    if (header.y <= MESH_SEGMENT_LIMIT)
        commands.InterlockedAdd(offset + MESH_X_OFFSET, count, base);
    else
    {
        // A PSO with more than 65535 tasks spans consecutive dispatches.
        commands.InterlockedAdd(offset + MESH_VALID_OFFSET, count, base);
        for (uint i = base / MESH_SEGMENT_LIMIT; i * MESH_SEGMENT_LIMIT < base + count; ++i)
            commands.InterlockedMax(offset + i * MESH_COMMAND_BYTES + MESH_X_OFFSET,
                min(MESH_SEGMENT_LIMIT, base + count - i * MESH_SEGMENT_LIMIT));
    }
    return header.x + MESH_TASK_BYTES * base;
}

bool IntersectsViewFrustum(GpuObject obj)
{
    return IntersectsMeshletSphere(obj.localSphere, Transforms[obj.transformIndex]);
}
#else
float3 TransformAffinePoint(float4 c0, float4 c1, float4 c2, float4 c3, float3 p)
{
    return c0.xyz * p.x + c1.xyz * p.y + c2.xyz * p.z + c3.xyz;
}

bool IntersectsViewFrustum(GpuObject obj)
{
    const TransformData transform = Transforms[obj.transformIndex];
    const float4 w0 = transform.world[0];
    const float4 w1 = transform.world[1];
    const float4 w2 = transform.world[2];
    const float4 w3 = transform.world[3];

    float3 centerWS = TransformAffinePoint(w0, w1, w2, w3, obj.localSphere.xyz);
    float scale2 = max(dot(w0.xyz, w0.xyz), max(dot(w1.xyz, w1.xyz), dot(w2.xyz, w2.xyz)));
    float radiusWS = obj.localSphere.w * sqrt(scale2);
    float3 centerVS = TransformAffinePoint(viewCol0, viewCol1, viewCol2, viewCol3, centerWS);

    [unroll]
    for (uint p = 0u; p < 6u; ++p)
    {
        if (dot(frustumPlanes[p].xyz, centerVS) + frustumPlanes[p].w + radiusWS < 0.0f)
            return false;
    }
    return true;
}
#endif

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint objectID = dispatchBase + dispatchThreadID.x;
    if (objectID >= objectCount)
        return;

    GpuObject obj = Objects[objectID];
    uint groupID = obj.groupID;
    InstanceGroup group = Groups[groupID];

#ifdef MESHLET_CULL
    if (!IntersectsViewFrustum(obj))
        return;

    uint rank = 0;
    if (group.objectCount == 1)
        InstanceCounts.Store(4 * groupID, 1);
    else
        rank = WaveReserveOne(InstanceCounts, groupID);
    uint slot = group.firstObject + rank;
    VisibleIDs.Store2(8 * slot, uint2(obj.transformIndex, obj.materialIndex));
#ifdef VERIFY_MESHLETS
    ObjectIDs.Store(4 * slot, objectID);
#endif
    GroupInfo info = MeshGroups[groupID];
    if (!info.meshletCount)
        return;
    uint tasks = (info.meshletCount - 1) / MESH_AS_THREADS + 1;
    uint depth = ReserveTasks(DepthCommands, passIndex == 2 ? info.shadowDispatch : info.depthDispatch, tasks);
    uint color = 0;
    if (passIndex == 1)
        color = ReserveTasks(ColorCommands, info.opaqueDispatch, tasks);
    for (uint j = 0; j < tasks; ++j)
    {
        uint4 task = uint4(info.geometryIndex, slot, j * MESH_AS_THREADS, info.meshletCount);
        DepthCommands.Store4(depth + MESH_TASK_BYTES * j, task);
        if (passIndex == 1)
            ColorCommands.Store4(color + MESH_TASK_BYTES * j, task);
    }
#else
    bool keep = (forceAll != 0u) || IntersectsViewFrustum(obj);
    if (group.objectCount == 1u)
    {
        InstanceCounts.Store(4u * groupID, keep ? 1u : 0u);
        if (keep)
            VisibleIDs.Store(4u * group.firstObject, objectID);
        return;
    }

    if (!keep)
        return;

    uint rank = WaveReserveOne(InstanceCounts, groupID);
    VisibleIDs.Store(4u * (group.firstObject + rank), objectID);
#endif
}
