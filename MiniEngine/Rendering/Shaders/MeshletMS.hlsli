#include "MeshletData.hlsli"
#ifndef GPU_DRIVEN
#define ENABLE_SKINNING
#endif
#include "VertexTransform.hlsli"

StructuredBuffer<GpuMeshletGeometry> GeometryTable : register(t0, space3);
StructuredBuffer<TransformData> Transforms : register(t1, space2);

#ifdef GPU_DRIVEN
#include "GpuScene.hlsli"
cbuffer DispatchConstants : register(b0, space3) { uint firstIndex; }
StructuredBuffer<GpuObject> Objects : register(t0, space2);
StructuredBuffer<GpuMaterial> Materials : register(t3, space2);
StructuredBuffer<GroupInfo> GroupTable : register(t3, space3);
StructuredBuffer<uint2> VisibleMeshlets : register(t4, space3);
StructuredBuffer<uint> BinnedIndices : register(t5, space3);
ByteAddressBuffer Models[] : register(t0, space4);
#else
cbuffer DispatchConstants : register(b0, space3)
{
    uint geometryIndex, firstMeshlet, firstInstance, baseColorUV;
}
ByteAddressBuffer ModelData : register(t1, space3);
StructuredBuffer<uint> TransformIDs : register(t2, space3);
#endif

#ifdef DEPTH_PASS
struct Vertex
{
    float4 position : SV_POSITION;
#ifdef ENABLE_ALPHATEST
    float2 uv0 : TEXCOORD0;
    nointerpolation uint materialID : TEXCOORD4;
#endif
};
#else
#define Vertex ColorVaryings
#endif

float4 DecodeDirection(uint packed)
{
    uint4 values = (packed >> uint4(0, 10, 20, 30)) & uint4(1023, 1023, 1023, 3);
    return (float4(values) * float4(1.0 / 1023, 1.0 / 1023, 1.0 / 1023, 1.0 / 3)) * 2 - 1;
}

float2 DecodeUV(uint packed)
{
    return f16tof32(uint2(packed & 65535, packed >> 16));
}

uint4 DecodeShorts(uint2 packed)
{
    return uint4(packed.x & 65535, packed.x >> 16, packed.y & 65535, packed.y >> 16);
}

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
    out vertices Vertex verticesOut[64], out indices uint3 trianglesOut[126])
{
#ifdef GPU_DRIVEN
    // One group consumes a single {instanceID, meshletID} pair and therefore one model.
    uint2 pair = VisibleMeshlets[BinnedIndices[firstIndex + group.x]];
    GpuObject obj = Objects[pair.x];
    GpuMeshletGeometry g = GeometryTable[GroupTable[obj.groupID].geometryIndex];
    ByteAddressBuffer data = Models[g.bufferIndex];
    uint meshlet = pair.y;
    uint material = obj.materialIndex;
    uint transformID = obj.transformIndex;
#ifdef ENABLE_ALPHATEST
    uint baseColorUV = Materials[material].flags & 1;
#endif
#else
    GpuMeshletGeometry g = GeometryTable[geometryIndex];
    ByteAddressBuffer data = ModelData;
    uint meshlet = firstMeshlet + group.x;
    uint material = 0;
    uint transformID = TransformIDs[firstInstance + group.y];
#endif
    uint4 d = data.Load4(g.meshletOffset + 16 * meshlet);
    SetMeshOutputCounts(d.y, d.w);
#ifdef GPU_DRIVEN
    // At most 126 triangles per meshlet, with 64 lanes per group.
    [unroll(2)]
#endif
    for (uint t = lane; t < d.w; t += 64)
    {
        uint tri = data.Load(g.meshletTriangleOffset + 4 * (d.z + t));
        trianglesOut[t] = (tri >> uint3(0, 10, 20)) & 1023;
    }
    if (lane >= d.y)
        return;

    uint v = data.Load(g.meshletVertexOffset + 4 * (d.x + lane));
    uint address = g.vertexOffset + g.vertexStride * v;
    float4 pos = float4(asfloat(data.Load3(address)), 1);
    TransformData transform = Transforms[transformID];
    bool hasUV0 = (g.attributeFlags & 8) != 0;
    bool hasUV1 = (g.attributeFlags & 16) != 0;
    uint uvAddress = address + 16 + ((g.attributeFlags & 4) ? 4 : 0);
#ifndef DEPTH_PASS
    float3 normal = DecodeDirection(data.Load(address + 12)).xyz;
#ifndef NO_TANGENT_FRAME
    float4 tangent = DecodeDirection(data.Load(address + 16));
#endif
#endif
#ifdef ENABLE_SKINNING
    if (g.attributeFlags & 32)
    {
        uint4 joint = data.Load4(address + g.vertexStride - 16);
        uint4 indices = DecodeShorts(joint.xy);
        float4 weights = NormalizeWeights(float4(DecodeShorts(joint.zw)) * (1.0 / 65535));
        pos = mul(SkinPositionMatrix(indices, weights), pos);
#ifndef DEPTH_PASS
        float4x3 skinNormal = SkinNormalMatrix(indices, weights);
        normal = mul(skinNormal, normal).xyz;
#ifndef NO_TANGENT_FRAME
        tangent.xyz = mul(skinNormal, tangent.xyz).xyz;
#endif
#endif
    }
#endif

    Vertex result;
    float3 worldPos;
    result.position = TransformPosition(transform, pos, worldPos);
#ifdef ENABLE_ALPHATEST
    bool present = baseColorUV ? hasUV1 : hasUV0;
    result.uv0 = present ? DecodeUV(data.Load(uvAddress + (baseColorUV && hasUV0 ? 4 : 0))) : 0;
    result.materialID = material;
#elif !defined(DEPTH_PASS)
    result.worldPos = worldPos;
    result.sunShadowCoord = mul(SunShadowMatrix, float4(worldPos, 1)).xyz;
    result.normal = mul(NormalMatrix(transform), normal);
#ifndef NO_TANGENT_FRAME
    result.tangent = float4(mul(NormalMatrix(transform), tangent.xyz), tangent.w);
#endif
    result.uv0 = hasUV0 ? DecodeUV(data.Load(uvAddress)) : 0;
#ifndef NO_SECOND_UV
    result.uv1 = DecodeUV(data.Load(uvAddress + (hasUV0 ? 4 : 0)));
#endif
    result.materialID = material;
#endif
    verticesOut[lane] = result;
}
