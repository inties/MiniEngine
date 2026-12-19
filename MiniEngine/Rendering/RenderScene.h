#pragma once

#include "RenderTypes.h"
#include "../Core/GpuBuffer.h"
#include "../Model/ModelLoader.h"

class GraphicsContext;
class Scene;

namespace Math { class Frustum; }

enum class AlphaMode { Opaque, Mask, Blend };

struct Geometry
{
    D3D12_VERTEX_BUFFER_VIEW colorVB, depthVB;
    D3D12_INDEX_BUFFER_VIEW ib;
    uint8_t vertexFlags;
    Math::BoundingSphere localBounds;
    const Mesh::Draw* draws;
    uint32_t drawCount;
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
    uint16_t startJoint, numJoints;
};

struct ModelRenderResources
{
    ByteAddressBuffer geometryBuffer;
    uint32_t materialBase;
};

struct SceneTransforms
{
    std::vector<uint32_t> base;
    uint32_t nodeCount = 0;
    ByteAddressBuffer buffer;
};

struct RenderScene
{
    std::vector<std::unique_ptr<ModelRenderResources>> models;
    std::vector<Geometry> geometries;
    std::vector<RenderMaterial> materials;
    std::vector<RenderItem> items;
    ByteAddressBuffer materialBuffer;
    SceneTransforms transforms;

    bool Initialize(const Scene& scene, GeometryUploads& uploads, std::wstring& error);
    void UploadTransforms(GraphicsContext& context, const Scene& scene);
    void Shutdown();
};

bool IntersectMeshSphere(const Math::BoundingSphere& localBounds, const Math::AffineTransform& nodeWorld,
    const Math::AffineTransform& view, const Math::Frustum& viewFrustum, float* distance = nullptr);
