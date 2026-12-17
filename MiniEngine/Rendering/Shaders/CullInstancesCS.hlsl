#include "GpuScene.hlsli"

#define CullInstances_RootSig \
    "CBV(b0), " \
    "SRV(t0), " \
    "SRV(t1), " \
    "SRV(t2), " \
    "UAV(u0), " \
    "UAV(u1)"

cbuffer CullConstants : register(b0)
{
    uint objectCount;
    uint dispatchBase;
    uint forceAll;
    uint _pad0;
    float4 viewCol0;
    float4 viewCol1;
    float4 viewCol2;
    float4 viewCol3;
    float4 frustumPlanes[6];
};

StructuredBuffer<GpuObject> Objects         : register(t0);
StructuredBuffer<InstanceGroup> Groups      : register(t1);
ByteAddressBuffer Transforms                : register(t2);
RWByteAddressBuffer VisibleIDs              : register(u0);
RWByteAddressBuffer InstanceCounts          : register(u1);

float3 TransformAffinePoint(float4 c0, float4 c1, float4 c2, float4 c3, float3 p)
{
    return c0.xyz * p.x + c1.xyz * p.y + c2.xyz * p.z + c3.xyz;
}

bool IntersectsViewFrustum(GpuObject obj)
{
    uint baseOffset = obj.transformIndex * 256u;
    float4 w0 = asfloat(Transforms.Load4(baseOffset));
    float4 w1 = asfloat(Transforms.Load4(baseOffset + 16u));
    float4 w2 = asfloat(Transforms.Load4(baseOffset + 32u));
    float4 w3 = asfloat(Transforms.Load4(baseOffset + 48u));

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

[RootSignature(CullInstances_RootSig)]
[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    uint objectID = dispatchBase + dispatchThreadID.x;
    if (objectID >= objectCount)
        return;

    GpuObject obj = Objects[objectID];
    uint groupID = obj.groupID;
    InstanceGroup group = Groups[groupID];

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
}
