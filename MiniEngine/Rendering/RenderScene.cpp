#include "RenderScene.h"

#include "Renderer.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/GraphicsCore.h"
#include "../Core/Math/Frustum.h"
#include "../Core/UploadBuffer.h"
#include "../Scene/Scene.h"

#include <cstring>
#include <utility>
#include <unordered_map>

using namespace Math;

bool IndexedGeometryResources::Initialize(const std::vector<const Model*>& models, GeometryUploads& uploads,
    std::wstring& error)
{
    for (const Model* model : models)
    {
        if (model->geometries.empty())
            continue;
        auto it = uploads.find(model);
        if (it == uploads.end() || !it->second.indexed)
        {
            error = L"Missing Indexed geometry upload.";
            return false;
        }
        auto upload = std::move(it->second.indexed);
        if (!upload->buffer || !upload->buffer->GetResource() || upload->buffer->GetBufferSize() != upload->bytes ||
            upload->descriptors.size() != model->geometries.size())
        {
            error = L"Mismatched Indexed geometry upload.";
            return false;
        }
        auto buffer = std::make_unique<ByteAddressBuffer>();
        buffer->Create(L"Indexed geometry", upload->bytes, 1, *upload->buffer);
        for (auto& d : upload->descriptors)
        {
            geometries.push_back({
                buffer->VertexBufferView(d.vbOffset, d.vbSize, d.vbStride),
                buffer->VertexBufferView(d.vbDepthOffset, d.vbDepthSize, d.depthStride),
                buffer->IndexBufferView(d.ibOffset, d.ibSize, d.ibFormat == DXGI_FORMAT_R32_UINT),
                std::move(d.draws)});
        }
        buffers.push_back(std::move(buffer));
    }
    return true;
}

bool MeshletGeometryResources::Initialize(const std::vector<const Model*>& models, GeometryUploads& uploads,
    std::wstring& error)
{
    uint32_t count = 0;
    uint64_t total = 0;
    for (const Model* model : models)
    {
        if (model->geometries.empty())
            continue;
        const auto it = uploads.find(model);
        if (it == uploads.end() || !it->second.meshlet)
        {
            error = L"Missing Meshlet geometry upload.";
            return false;
        }
        const auto& upload = *it->second.meshlet;
        total += model->geometries.size();
        if (upload.bytes.empty() || upload.bytes.size() > UINT32_MAX ||
            upload.descriptors.size() != model->geometries.size() || total > UINT32_MAX / sizeof(GpuMeshletGeometry))
        {
            error = L"Mismatched or oversized Meshlet geometry upload.";
            return false;
        }
        ++count;
    }
    if (!count)
        return true;

    Renderer::AllocateGeometryTable(count, firstSRV);
    geometries.reserve(total);
    for (const Model* model : models)
    {
        if (model->geometries.empty())
            continue;
        auto upload = std::move(uploads.at(model).meshlet);
        const uint32_t size = uint32_t(upload->bytes.size());
        UploadBuffer staging;
        staging.Create(L"Meshlet geometry upload", size);
        void* dest = staging.GetResource() ? staging.Map() : nullptr;
        if (!dest)
        {
            error = L"Could not create Meshlet geometry upload.";
            return false;
        }
        std::memcpy(dest, upload->bytes.data(), size);
        staging.Unmap();
        auto buffer = std::make_unique<ByteAddressBuffer>();
        buffer->Create(L"Meshlet geometry", size, 1, staging);
        const auto index = uint32_t(buffers.size());
        if (firstSRV != UINT32_MAX)
            Graphics::g_Device->CopyDescriptorsSimple(1, Renderer::TextureHandle(firstSRV + index),
                buffer->GetSRV(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        for (const auto& d : upload->descriptors)
            geometries.push_back({index, d});
        buffers.push_back(std::move(buffer));
    }
    table.Create(L"Meshlet geometry table", uint32_t(geometries.size()), sizeof(GpuMeshletGeometry), geometries.data());
    return true;
}

void MeshletGeometryResources::Shutdown()
{
    table.Destroy();
    geometries.clear();
    buffers.clear();
    firstSRV = UINT32_MAX;
}

bool RenderScene::Initialize(const Scene& scene, std::wstring& error)
{
    struct ModelMapping { uint32_t geometryBase, materialBase; };
    const uint32_t instanceCount = scene.GetInstanceCount();
    transforms.base.resize(instanceCount);
    std::unordered_map<const Model*, ModelMapping> mappings;
    uint32_t materialCount = 0;
    uint64_t nodeCount = 0;
    uint64_t itemCount = 0;
    for (uint32_t i = 0; i < instanceCount; ++i)
    {
        const Model* model = scene.GetInstance(i).GetModel();
        transforms.base[i] = static_cast<uint32_t>(nodeCount);
        nodeCount += model->m_NumNodes;
        itemCount += model->meshes.size();
        if (nodeCount > UINT32_MAX / sizeof(TransformData) || itemCount > UINT32_MAX)
        {
            error = L"Scene nodes or render items exceed the supported range.";
            return false;
        }
        if (mappings.emplace(model, ModelMapping{static_cast<uint32_t>(geometries.size()), materialCount}).second)
        {
            if (geometries.size() + model->geometries.size() > UINT32_MAX ||
                materialCount + model->materialConstants.size() > UINT32_MAX / sizeof(GpuMaterial))
            {
                error = L"Scene geometry or material count exceeds the supported range.";
                return false;
            }
            models.push_back(model);
            geometries.insert(geometries.end(), model->geometries.begin(), model->geometries.end());
            materialCount += static_cast<uint32_t>(model->materialConstants.size());
        }
    }

    if (!Renderer::PreflightMaterialTables(models, error))
        return false;

    items.reserve(static_cast<size_t>(itemCount));
    for (uint32_t i = 0; i < instanceCount; ++i)
    {
        const Model* model = scene.GetInstance(i).GetModel();
        const auto& mapping = mappings.at(model);
        for (const MeshInstance& mesh : model->meshes)
        {
            items.push_back({mapping.geometryBase + mesh.geometryID, mapping.materialBase + mesh.materialIndex,
                transforms.base[i] + mesh.nodeIndex, i, mesh.startJoint, mesh.numJoints});
        }
    }

    std::vector<GpuMaterial> packedMaterials;
    packedMaterials.reserve(materialCount);
    materials.reserve(materialCount);
    for (const Model* model : models)
    {
        for (size_t i = 0; i < model->materialConstants.size(); ++i)
        {
            const MaterialConstantData& values = model->materialConstants[i];
            const auto tables = Renderer::AllocateMaterialTables(model->materialTextures[i], model->textures);
            const AlphaMode alpha = (values.flags & kMaterialAlphaBlend) ? AlphaMode::Blend :
                (values.flags & kMaterialAlphaTest) ? AlphaMode::Mask : AlphaMode::Opaque;
            materials.push_back({alpha, (values.flags & kMaterialTwoSided) != 0, values.flags & 1u, tables.texture, tables.sampler});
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
    if (!models.empty())
        Renderer::ReleaseMaterialTables();
    materials.clear();
    models.clear();
    materialBuffer.Destroy();
    transforms.buffer.Destroy();
    transforms.base.clear();
    transforms.nodeCount = 0;
}

void CullConstants::SetView(const BaseCamera& camera)
{
    const auto store = [](float dst[4], Vector4 v)
    {
        DirectX::XMStoreFloat4(reinterpret_cast<DirectX::XMFLOAT4*>(dst), v);
    };

    const Matrix4& viewMatrix = camera.GetViewMatrix();
    store(viewCols[0], viewMatrix.GetX());
    store(viewCols[1], viewMatrix.GetY());
    store(viewCols[2], viewMatrix.GetZ());
    store(viewCols[3], viewMatrix.GetW());

    const Frustum& frustum = camera.GetViewSpaceFrustum();
    constexpr Frustum::PlaneID kPlaneOrder[6] =
    {
        Frustum::kNearPlane,
        Frustum::kFarPlane,
        Frustum::kLeftPlane,
        Frustum::kRightPlane,
        Frustum::kTopPlane,
        Frustum::kBottomPlane
    };
    for (uint32_t p = 0; p < 6u; ++p)
        store(frustumPlanes[p], Vector4(frustum.GetFrustumPlane(kPlaneOrder[p])));
}

bool IntersectMeshletSphere(const BoundingSphere& localBounds, const AffineTransform& nodeWorld,
    const AffineTransform& view, const Frustum& viewFrustum, float* distance)
{
    const auto a = view.GetBasis() * nodeWorld.GetBasis();
    const Vector3 center = view * (nodeWorld * localBounds.GetCenter());
    const float scale = Sqrt(Max(LengthSquare(a.GetX()), Max(LengthSquare(a.GetY()), LengthSquare(a.GetZ()))));
    const float r = localBounds.GetRadius();
    for (uint32_t i = 0; i < 6; ++i)
    {
        const auto plane = viewFrustum.GetFrustumPlane(static_cast<Frustum::PlaneID>(i));
        const Vector3 n = plane.GetNormal();
        const float projected = Dot(n, center);
        const float d = Vector4(plane).GetW();
        const float radius = r * Max(scale, float(Length(Transpose(a) * n)));
        const float epsilon = 1e-5f * Max(1.0f, Max(fabsf(projected), Max(fabsf(d), radius)));
        if (projected + d + radius < -epsilon)
            return false;
    }
    if (distance)
    {
        const float sortScale = Sqrt(Max(LengthSquare(nodeWorld.GetX()),
            Max(LengthSquare(nodeWorld.GetY()), LengthSquare(nodeWorld.GetZ()))));
        *distance = Max(0.0f, -float(center.GetZ()) - r * sortScale);
    }
    return true;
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
