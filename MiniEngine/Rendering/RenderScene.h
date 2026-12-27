#pragma once

#include "RenderTypes.h"
#include "../Core/GpuBuffer.h"
#include "../Model/ModelLoader.h"

class GraphicsContext;
class Scene;

namespace Math { class Frustum; }

enum class AlphaMode { Opaque, Mask, Blend };

struct IndexedGeometry
{
    D3D12_VERTEX_BUFFER_VIEW colorVB, depthVB;
    D3D12_INDEX_BUFFER_VIEW ib;
    std::vector<IndexedDraw> draws;
};

struct IndexedGeometryResources
{
    std::vector<std::unique_ptr<ByteAddressBuffer>> buffers;
    std::vector<IndexedGeometry> geometries;

    bool Initialize(const std::vector<const Model*>& models, GeometryUploads& uploads, std::wstring& error);
};

struct GpuMeshletGeometry
{
    uint32_t bufferIndex;
    MeshletDescriptor data;
};

static_assert(sizeof(GpuMeshletGeometry) == 40 && offsetof(GpuMeshletGeometry, data) == 4);
static_assert(offsetof(MeshletDescriptor, positionOffset) == 0 && offsetof(MeshletDescriptor, attributeOffset) == 4 &&
    offsetof(MeshletDescriptor, vertexCount) == 8 && offsetof(MeshletDescriptor, meshletOffset) == 12 &&
    offsetof(MeshletDescriptor, meshletCount) == 16 && offsetof(MeshletDescriptor, meshletTriangleOffset) == 20 &&
    offsetof(MeshletDescriptor, triangleCount) == 24 && offsetof(MeshletDescriptor, meshletBoundsOffset) == 28 &&
    offsetof(MeshletDescriptor, attributeFlags) == 32);

struct MeshletGeometryResources
{
    std::vector<std::unique_ptr<ByteAddressBuffer>> buffers;
    std::vector<GpuMeshletGeometry> geometries;
    ByteAddressBuffer table;
    uint32_t firstSRV = UINT32_MAX;

    bool Initialize(const std::vector<const Model*>& models, GeometryUploads& uploads, std::wstring& error);
    void Shutdown();
};

struct RenderMaterial
{
    AlphaMode alpha;
    bool twoSided;
    uint32_t baseColorUV;
    uint32_t textureTable, samplerTable;
};

struct RenderItem
{
    uint32_t geometryIndex, materialIndex, transformIndex, instanceIndex;
    uint32_t startJoint, numJoints;
};

struct SceneTransforms
{
    std::vector<uint32_t> base;
    uint32_t nodeCount = 0;
    ByteAddressBuffer buffer;
};

struct RenderScene
{
    std::vector<const Model*> models;
    std::vector<GeometryMetadata> geometries;
    std::vector<RenderMaterial> materials;
    std::vector<RenderItem> items;
    ByteAddressBuffer materialBuffer;
    SceneTransforms transforms;

    bool Initialize(const Scene& scene, std::wstring& error);
    void UploadTransforms(GraphicsContext& context, const Scene& scene);
    void Shutdown();
};

bool IntersectMeshletSphere(const Math::BoundingSphere& localBounds, const Math::AffineTransform& nodeWorld,
    const Math::AffineTransform& view, const Math::Frustum& viewFrustum, float* distance = nullptr);

bool IntersectMeshSphere(const Math::BoundingSphere& localBounds, const Math::AffineTransform& nodeWorld,
    const Math::AffineTransform& view, const Math::Frustum& viewFrustum, float* distance = nullptr);
