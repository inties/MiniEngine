#define MESHLET
#include "MeshletData.hlsli"
#include "ObjectAccess.hlsli"
#include "MaterialAccess.hlsli"

StructuredBuffer<GpuMeshletGeometry> GeometryTable : register(t0, space3);
#ifdef GPU_DRIVEN
cbuffer DispatchConstants : register(b0, space3)
{
    uint geometryIndex, visibleBase, firstMeshlet, meshletCount, validInstances;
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

void RecordWork(uint2 pair, bool candidate)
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
    Records.Store4(16 + index * 16, uint4(batchID, geometryIndex, pair));
}
#endif

MeshletWork LoadWork(uint3 group, uint lane
#ifdef AMPLIFIED
    , uint2 pair
#endif
)
{
#if !defined(AMPLIFIED) && defined(GPU_DRIVEN)
    uint2 pair = uint2(visibleBase + group.y, firstMeshlet + group.x);
#elif !defined(AMPLIFIED)
    uint2 pair = uint2(transformIndex, firstMeshlet + group.x);
#endif
#ifdef VERIFY_MESHLETS
    if (lane == 0)
        RecordWork(pair, false);
#endif
    MeshletWork work;
    work.geometry = GeometryTable[geometryIndex];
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

float4 LoadBounds(uint meshlet)
{
    GpuMeshletGeometry g = GeometryTable[geometryIndex];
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
    uint v = data.Load(g.meshletVertexOffset + 4 * index);
    uint address = g.vertexOffset + g.vertexStride * v;
    vertex.pos = float4(asfloat(data.Load3(address)), 1);
    bool hasUV0 = (g.attributeFlags & 8) != 0;
    bool hasUV1 = (g.attributeFlags & 16) != 0;
    uint uvAddress = address + 16 + ((g.attributeFlags & 4) ? 4 : 0);
#ifdef ENABLE_ALPHATEST
#ifdef GPU_DRIVEN
    uint baseColorUV = LoadMaterial(material).flags & 1;
#endif
    bool present = baseColorUV ? hasUV1 : hasUV0;
    vertex.uv0 = present ? DecodeUV(data.Load(uvAddress + (baseColorUV && hasUV0 ? 4 : 0))) : 0;
#elif !defined(DEPTH_PASS)
    vertex.normal = DecodeDirection(data.Load(address + 12)).xyz;
#ifndef NO_TANGENT_FRAME
    vertex.tangent = DecodeDirection(data.Load(address + 16));
#endif
    vertex.uv0 = hasUV0 ? DecodeUV(data.Load(uvAddress)) : 0;
#ifndef NO_SECOND_UV
    vertex.uv1 = DecodeUV(data.Load(uvAddress + (hasUV0 ? 4 : 0)));
#endif
#endif
#ifdef ENABLE_SKINNING
    if (g.attributeFlags & 32)
    {
        uint4 joint = data.Load4(address + g.vertexStride - 16);
        vertex.indices = DecodeShorts(joint.xy);
        vertex.weights = float4(DecodeShorts(joint.zw)) * (1.0 / 65535);
    }
#endif
    return vertex;
}
