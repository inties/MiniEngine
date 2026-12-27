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
#include "../MeshDispatchLayout.h"

StructuredBuffer<GroupInfo> MeshGroups : register(t3);
RWByteAddressBuffer DepthCommands : register(u2);
RWByteAddressBuffer ColorCommands : register(u3);
#ifdef VERIFY_MESHLETS
RWByteAddressBuffer ObjectIDs : register(u4);
#endif

void UpdateCommand(RWByteAddressBuffer commands, uint first, uint segment, uint count, uint width)
{
    if (first == 0xffffffff)
        return;
    uint offset = (first + segment) * MESH_COMMAND_BYTES;
    commands.InterlockedMax(offset + MESH_Y_OFFSET, count);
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
    uint row = rank / info.instancesPerSegment;
    uint count = rank % info.instancesPerSegment + 1;
    uint columns = 1 + (info.meshletCount - 1) / MESH_SEGMENT_LIMIT;
    for (uint col = 0; col < columns; ++col)
    {
        uint segment = row * columns + col;
        uint width = min(MESH_SEGMENT_LIMIT, info.meshletCount - col * MESH_SEGMENT_LIMIT);
        UpdateCommand(DepthCommands, passIndex == 2 ? info.shadowFirst : info.depthFirst, segment, count, width);
        if (passIndex == 1)
            UpdateCommand(ColorCommands, info.opaqueFirst, segment, count, width);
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
