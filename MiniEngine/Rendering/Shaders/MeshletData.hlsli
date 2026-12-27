#ifndef MINIENGINE_MESHLET_DATA_HLSLI
#define MINIENGINE_MESHLET_DATA_HLSLI

struct GpuMeshletGeometry
{
    uint bufferIndex, vertexOffset, vertexCount, vertexStride;
    uint meshletOffset, meshletCount, meshletVertexOffset, vertexIndexCount;
    uint meshletTriangleOffset, triangleCount, meshletBoundsOffset, attributeFlags;
};

struct GroupInfo
{
    uint geometryIndex, depthBin, opaqueBin, shadowBin;
};

struct MeshletCandidate
{
    uint instanceID, meshletID;
};

#endif
