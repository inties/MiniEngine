#ifndef MINIENGINE_MESHLET_DATA_HLSLI
#define MINIENGINE_MESHLET_DATA_HLSLI

#include "../MeshDispatchLayout.h"

struct GpuMeshletGeometry
{
    uint bufferIndex, positionOffset, attributeOffset, vertexCount;
    uint meshletOffset, meshletCount;
    uint meshletTriangleOffset, triangleCount, meshletBoundsOffset, attributeFlags;
};

struct GroupInfo
{
    uint geometryIndex, meshletCount;
    uint depthDispatch, opaqueDispatch, shadowDispatch;
};

struct MeshletPayload
{
    uint visibleSlot, geometry;
    uint meshlets[MESH_AS_THREADS];
};

#endif
