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

struct RenderMaterial
{
    AlphaMode alpha;
    bool twoSided;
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

bool IntersectMeshSphere(const Math::BoundingSphere& localBounds, const Math::AffineTransform& nodeWorld,
    const Math::AffineTransform& view, const Math::Frustum& viewFrustum, float* distance = nullptr);
