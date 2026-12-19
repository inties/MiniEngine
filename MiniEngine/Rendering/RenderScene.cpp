#include "RenderScene.h"

#include "Renderer.h"
#include "../Core/CommandContext.h"
#include "../Core/Math/Frustum.h"
#include "../Scene/Scene.h"

#include <cstring>
#include <map>
#include <unordered_map>

using namespace Math;

namespace
{
    struct ModelMapping
    {
        uint32_t resourceIndex;
        std::vector<uint32_t> meshToGeometry;
    };

    using GeometryKey = std::array<uint32_t, 10>;

    bool RegisterGeometry(RenderScene& scene, const ByteAddressBuffer& buffer, const Mesh& mesh,
        std::map<GeometryKey, std::vector<uint32_t>>& geometryMap, uint32_t& geometryIndex)
    {
        const GeometryKey key = { mesh.vbOffset, mesh.vbSize, mesh.vbDepthOffset, mesh.vbDepthSize,
            mesh.ibOffset, mesh.ibSize, mesh.vbStride, mesh.depthStride, mesh.ibFormat, mesh.vertexFlags };
        auto& indices = geometryMap[key];
        const XMFLOAT4 bounds(mesh.bounds);
        for (uint32_t index : indices)
        {
            const Geometry& geometry = scene.geometries[index];
            if (geometry.drawCount != mesh.numDraws ||
                std::memcmp(geometry.draws, mesh.draw, mesh.numDraws * sizeof(Mesh::Draw)) != 0)
                continue;

            XMFLOAT4 previous;
            DirectX::XMStoreFloat4(&previous, static_cast<Vector4>(geometry.localBounds));
            if (std::memcmp(&previous, &bounds, sizeof(bounds)) != 0)
                return false;

            geometryIndex = index;
            return true;
        }

        if (scene.geometries.size() >= UINT32_MAX)
            return false;
        geometryIndex = static_cast<uint32_t>(scene.geometries.size());
        indices.push_back(geometryIndex);
        scene.geometries.push_back({
            buffer.VertexBufferView(mesh.vbOffset, mesh.vbSize, mesh.vbStride),
            buffer.VertexBufferView(mesh.vbDepthOffset, mesh.vbDepthSize, mesh.depthStride),
            buffer.IndexBufferView(mesh.ibOffset, mesh.ibSize, mesh.ibFormat == DXGI_FORMAT_R32_UINT),
            mesh.vertexFlags, BoundingSphere(bounds), mesh.draw, mesh.numDraws,
        });
        return true;
    }
}

bool RenderScene::Initialize(const Scene& scene, GeometryUploads& uploads, std::wstring& error)
{
    const uint32_t instanceCount = scene.GetInstanceCount();
    transforms.base.resize(instanceCount);
    std::unordered_map<const Model*, ModelMapping> mappings;
    std::vector<const Model*> uniqueModels;
    uint64_t nodeCount = 0;
    uint64_t itemCount = 0;
    for (uint32_t i = 0; i < instanceCount; ++i)
    {
        const Model* model = scene.GetInstance(i).GetModel();
        transforms.base[i] = static_cast<uint32_t>(nodeCount);
        nodeCount += model->m_NumNodes;
        itemCount += model->m_NumMeshes;
        if (nodeCount > UINT32_MAX / sizeof(TransformData) || itemCount > UINT32_MAX)
        {
            error = L"Scene nodes or render items exceed the supported range.";
            return false;
        }
        const uint32_t resourceIndex = static_cast<uint32_t>(uniqueModels.size());
        if (mappings.emplace(model, ModelMapping{resourceIndex, {}}).second)
            uniqueModels.push_back(model);
    }

    if (!Renderer::PreflightMaterialTables(uniqueModels, error))
        return false;

    uint32_t materialCount = 0;
    items.reserve(static_cast<size_t>(itemCount));
    models.reserve(uniqueModels.size());
    for (uint32_t i = 0; i < instanceCount; ++i)
    {
        const Model& model = *scene.GetInstance(i).GetModel();
        auto& mapping = mappings.at(&model);
        if (mapping.resourceIndex == models.size())
        {
            auto resources = std::make_unique<ModelRenderResources>();
            resources->materialBase = materialCount;
            materialCount += static_cast<uint32_t>(model.materialConstants.size());
            if (model.geometryBytes != 0)
            {
                const auto upload = uploads.find(&model);
                if (upload == uploads.end() || !upload->second ||
                    upload->second->GetResource() == nullptr || upload->second->GetBufferSize() != model.geometryBytes)
                {
                    error = L"Missing or mismatched geometry upload for scene instance " + std::to_wstring(i) + L".";
                    return false;
                }
                resources->geometryBuffer.Create(L"Model geometry", model.geometryBytes, 1, *upload->second);
                uploads.erase(upload);
            }

            std::map<GeometryKey, std::vector<uint32_t>> geometryMap;
            mapping.meshToGeometry.reserve(model.m_NumMeshes);
            bool valid = true;
            model.ForEachMesh([&](const Mesh& mesh)
            {
                if (!valid)
                    return;
                uint32_t geometryIndex;
                valid = RegisterGeometry(*this, resources->geometryBuffer, mesh, geometryMap, geometryIndex);
                if (valid)
                    mapping.meshToGeometry.push_back(geometryIndex);
            });
            if (!valid)
            {
                error = L"Conflicting or unrepresentable geometry at mesh " + std::to_wstring(mapping.meshToGeometry.size()) +
                    L" of scene instance " + std::to_wstring(i) + L".";
                return false;
            }
            models.push_back(std::move(resources));
        }

        const uint32_t materialBase = models[mapping.resourceIndex]->materialBase;
        size_t meshIndex = 0;
        model.ForEachMesh([&](const Mesh& mesh)
        {
            items.push_back({mapping.meshToGeometry[meshIndex++], materialBase + mesh.materialIndex,
                transforms.base[i] + mesh.transformIndex, i, mesh.startJoint, mesh.numJoints});
        });
    }

    if (!uploads.empty())
    {
        error = L"Geometry upload table contains models outside the loaded scene.";
        return false;
    }

    std::vector<GpuMaterial> packedMaterials;
    packedMaterials.reserve(materialCount);
    materials.reserve(materialCount);
    for (const Model* model : uniqueModels)
    {
        for (size_t i = 0; i < model->materialConstants.size(); ++i)
        {
            const MaterialConstantData& values = model->materialConstants[i];
            const auto tables = Renderer::AllocateMaterialTables(model->materialTextures[i], model->textures);
            const AlphaMode alpha = (values.flags & kMaterialAlphaBlend) ? AlphaMode::Blend :
                (values.flags & kMaterialAlphaTest) ? AlphaMode::Mask : AlphaMode::Opaque;
            materials.push_back({alpha, (values.flags & kMaterialTwoSided) != 0, tables.texture, tables.sampler});
            packedMaterials.push_back({values, tables.texture - Renderer::kCommonTextureCount, tables.sampler, {}});
        }
    }

    if (!packedMaterials.empty())
        materialBuffer.Create(L"Scene materials", static_cast<uint32_t>(packedMaterials.size()),
            sizeof(GpuMaterial), packedMaterials.data());

    transforms.nodeCount = static_cast<uint32_t>(nodeCount);
    if (transforms.nodeCount > 0)
        transforms.buffer.Create(L"Scene transforms", transforms.nodeCount, sizeof(TransformData));
    return true;
}

void RenderScene::UploadTransforms(GraphicsContext& context, const Scene& scene)
{
    if (transforms.nodeCount == 0)
        return;

    const size_t bytes = size_t(transforms.nodeCount) * sizeof(TransformData);
    DynAlloc upload = context.ReserveUploadMemory(bytes);
    auto* packed = reinterpret_cast<TransformData*>(upload.DataPtr);
    for (uint32_t i = 0; i < scene.GetInstanceCount(); ++i)
    {
        const ModelInstance& instance = scene.GetInstance(i);
        const AffineTransform* nodes = instance.GetNodeWorldTransforms();
        for (uint32_t n = 0; n < instance.GetModel()->m_NumNodes; ++n)
        {
            const Matrix4 world(nodes[n]);
            const Matrix3 normal = InverseTranspose(world.Get3x3());
            TransformData& data = packed[transforms.base[i] + n];
            std::memcpy(data.world, &world, sizeof(data.world));
            XMFLOAT4 normals[3];
            DirectX::XMStoreFloat4(&normals[0], SetWToZero(normal.GetX()));
            DirectX::XMStoreFloat4(&normals[1], SetWToZero(normal.GetY()));
            DirectX::XMStoreFloat4(&normals[2], SetWToZero(normal.GetZ()));
            std::memcpy(data.worldIT, normals, sizeof(data.worldIT));
            std::memset(data.padding, 0, sizeof(data.padding));
        }
    }

    context.CopyBufferRegion(transforms.buffer, 0, upload.Buffer, upload.Offset, bytes);
    context.TransitionResource(transforms.buffer, D3D12_RESOURCE_STATE_GENERIC_READ);
}

void RenderScene::Shutdown()
{
    items.clear();
    geometries.clear();
    if (!materials.empty())
        Renderer::ReleaseMaterialTables();
    materials.clear();
    models.clear();
    materialBuffer.Destroy();
    transforms.buffer.Destroy();
    transforms.base.clear();
    transforms.nodeCount = 0;
}

bool IntersectMeshSphere(const BoundingSphere& localBounds, const AffineTransform& nodeWorld,
    const AffineTransform& view, const Frustum& viewFrustum, float* distance)
{
    const Scalar scaleX = LengthSquare((Vector3)nodeWorld.GetX());
    const Scalar scaleY = LengthSquare((Vector3)nodeWorld.GetY());
    const Scalar scaleZ = LengthSquare((Vector3)nodeWorld.GetZ());
    const Scalar radius = Sqrt(Max(Max(scaleX, scaleY), scaleZ)) * localBounds.GetRadius();
    const Vector3 center = view * (nodeWorld * localBounds.GetCenter());
    if (!viewFrustum.IntersectSphere(BoundingSphere(center, radius)))
        return false;

    if (distance != nullptr)
        *distance = Max(0.0f, float(-center.GetZ() - radius));
    return true;
}
