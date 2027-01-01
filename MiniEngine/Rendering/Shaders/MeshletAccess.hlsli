#define MESHLET
#include "MeshletData.hlsli"
#include "ObjectAccess.hlsli"
#include "MaterialAccess.hlsli"

StructuredBuffer<GpuMeshletGeometry> GeometryTable : register(t0, space3);
#ifdef GPU_DRIVEN
cbuffer DispatchConstants : register(b0, space3)
{
#ifdef AMPLIFIED
    uint taskOffset;
#else
    uint geometryIndex, visibleBase, firstMeshlet, meshletCount, validInstances;
#endif
}
ByteAddressBuffer Models[] : register(t0, space4);
#else
cbuffer DispatchConstants : register(b0, space3)
{
    uint geometryIndex, firstMeshlet, transformIndex, baseColorUV;
}
ByteAddressBuffer ModelData : register(t1, space3);
#endif

struct MeshletWork
{
    GpuMeshletGeometry geometry;
    uint meshlet;
    ObjectIndices obj;
};

#ifdef VERIFY_MESHLETS
cbuffer VerifyConstants : register(b3, space3) { uint batchID, capacity; }
RWByteAddressBuffer Records : register(u0, space3);

void RecordWork(uint geometry, uint2 pair, bool candidate)
{
    uint index;
    Records.InterlockedAdd(candidate ? 0 : 4, 1, index);
    if (index >= capacity)
    {
        Records.Store(8, 1);
        return;
    }
#ifdef AMPLIFIED
    if (!candidate)
        index += capacity;
#endif
    Records.Store4(16 + index * 16, uint4(batchID, geometry, pair));
}
#endif

MeshletWork LoadWork(uint3 group, uint lane
#ifdef AMPLIFIED
    , uint geometry, uint2 pair
#endif
)
{
#if !defined(AMPLIFIED) && defined(GPU_DRIVEN)
    uint geometry = geometryIndex;
    uint2 pair = uint2(visibleBase + group.y, firstMeshlet + group.x);
#elif !defined(AMPLIFIED)
    uint geometry = geometryIndex;
    uint2 pair = uint2(transformIndex, firstMeshlet + group.x);
#endif
#ifdef VERIFY_MESHLETS
    if (lane == 0)
        RecordWork(geometry, pair, false);
#endif
    MeshletWork work;
    work.geometry = GeometryTable[geometry];
    work.meshlet = pair.y;
    work.obj = LoadObject(pair.x);
    return work;
}

ByteAddressBuffer LoadModel(GpuMeshletGeometry g)
{
#ifdef GPU_DRIVEN
    return Models[g.bufferIndex];
#else
    return ModelData;
#endif
}

float4 LoadBounds(uint geometry, uint meshlet)
{
    GpuMeshletGeometry g = GeometryTable[geometry];
    return asfloat(LoadModel(g).Load4(g.meshletBoundsOffset + 16 * meshlet));
}

uint4 LoadMeshlet(MeshletWork work)
{
    return LoadModel(work.geometry).Load4(work.geometry.meshletOffset + 16 * work.meshlet);
}

uint3 LoadTriangle(GpuMeshletGeometry g, uint index)
{
    uint tri = LoadModel(g).Load(g.meshletTriangleOffset + 4 * index);
    return (tri >> uint3(0, 10, 20)) & 1023;
}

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

#ifndef MESHLET_AS
struct MeshletVertex
{
    float4 pos;
    float3 normal;
    float4 tangent;
    float2 uv0, uv1;
    uint4 indices;
    float4 weights;
};

MeshletVertex LoadVertex(GpuMeshletGeometry g, uint index, uint material)
{
    MeshletVertex vertex = (MeshletVertex)0;
    ByteAddressBuffer data = LoadModel(g);
    vertex.pos = float4(asfloat(data.Load3(g.positionOffset + 12 * index)), 1);
#if !defined(DEPTH_PASS) || defined(ENABLE_ALPHATEST) || defined(ENABLE_SKINNING)
    const uint tangent = MESH_LAYOUT & 1;
    const uint uv0 = (MESH_LAYOUT >> 1) & 1;
    const uint uv1 = (MESH_LAYOUT >> 2) & 1;
    const uint skin = (MESH_LAYOUT >> 3) & 1;
    const uint stride = 4 * (1 + tangent + uv0 + uv1) + 16 * skin;
    uint address = g.attributeOffset + stride * index;
    uint uvAddress = address + 4 + 4 * tangent;
#ifdef ENABLE_ALPHATEST
#ifdef GPU_DRIVEN
    uint baseColorUV = LoadMaterial(material).flags & 1;
#endif
    if (baseColorUV ? uv1 : uv0)
        vertex.uv0 = DecodeUV(data.Load(uvAddress + (baseColorUV ? 4 * uv0 : 0)));
#elif !defined(DEPTH_PASS)
    vertex.normal = DecodeDirection(data.Load(address)).xyz;
    if (tangent)
        vertex.tangent = DecodeDirection(data.Load(address + 4));
    if (uv0)
        vertex.uv0 = DecodeUV(data.Load(uvAddress));
    if (uv1)
        vertex.uv1 = DecodeUV(data.Load(uvAddress + 4 * uv0));
#endif
#ifdef ENABLE_SKINNING
    uint4 joint = data.Load4(address + stride - 16);
    vertex.indices = DecodeShorts(joint.xy);
    vertex.weights = float4(DecodeShorts(joint.zw)) * (1.0 / 65535);
#endif
#endif
    return vertex;
}
#endif
