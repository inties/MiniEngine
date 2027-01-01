// MESH_LAYOUT stores tangent, UV0, UV1 and skin in bits 0 through 3.
#if !(MESH_LAYOUT & 1)
#define NO_TANGENT_FRAME
#endif
#if !(MESH_LAYOUT & 4)
#define NO_SECOND_UV
#endif
#if MESH_LAYOUT & 8
#define ENABLE_SKINNING
#endif
#ifdef CUTOUT
#define DEPTH_PASS
#define ENABLE_ALPHATEST
#endif
#include "VertexTransform.hlsli"
#include "MeshletAccess.hlsli"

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

[outputtopology("triangle")]
[numthreads(64, 1, 1)]
void main(uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
#ifdef GPU_DRIVEN
    in payload MeshletPayload inputPayload,
#endif
    out vertices Vertex verticesOut[64], out indices uint3 trianglesOut[126])
{
#ifdef GPU_DRIVEN
    uint2 pair = uint2(inputPayload.visibleSlot, inputPayload.meshlets[group.x]);
#ifdef VERIFY_MESHLETS
    if (lane == 0)
        RecordWork(inputPayload.geometry, pair, false);
#endif
    MeshletWork work = LoadWork(inputPayload.geometry, pair);
#else
    MeshletWork work = LoadWork(geometryIndex, uint2(transformIndex, firstMeshlet + group.x));
#endif
    uint4 d = LoadMeshlet(work);
    SetMeshOutputCounts(d.y, d.w);
    [unroll(2)]
    for (uint t = lane; t < d.w; t += 64)
        trianglesOut[t] = LoadTriangle(work.geometry, d.z + t);
    if (lane >= d.y)
        return;

    MeshletVertex v = LoadVertex(work.geometry, d.x + lane, work.obj.materialIndex);
    TransformData transform = LoadTransform(work.obj.transformIndex);
#ifdef ENABLE_SKINNING
    {
        float4 weights = NormalizeWeights(v.weights);
        v.pos = mul(SkinPositionMatrix(v.indices, weights), v.pos);
#ifndef DEPTH_PASS
        float4x3 skinNormal = SkinNormalMatrix(v.indices, weights);
        v.normal = mul(skinNormal, v.normal).xyz;
#ifndef NO_TANGENT_FRAME
        v.tangent.xyz = mul(skinNormal, v.tangent.xyz).xyz;
#endif
#endif
    }
#endif

    Vertex result;
    float3 worldPos;
    result.position = TransformPosition(transform, v.pos, worldPos);
#ifndef DEPTH_PASS
    result.worldPos = worldPos;
    result.sunShadowCoord = mul(SunShadowMatrix, float4(worldPos, 1)).xyz;
    result.normal = mul(NormalMatrix(transform), v.normal);
#ifndef NO_TANGENT_FRAME
    result.tangent = float4(mul(NormalMatrix(transform), v.tangent.xyz), v.tangent.w);
#endif
#ifndef NO_SECOND_UV
    result.uv1 = v.uv1;
#endif
#endif
#if defined(ENABLE_ALPHATEST) || !defined(DEPTH_PASS)
    result.uv0 = v.uv0;
    result.materialID = work.obj.materialIndex;
#endif
    verticesOut[lane] = result;
}
