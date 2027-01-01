#pragma once

#include "../Core/TextureManager.h"
#include "../Core/DescriptorHeap.h"
#include "../Model/Material.h"

#include <vector>

class ByteAddressBuffer;
class DepthBuffer;
class GraphicsContext;
class Model;
class RootSignature;
struct GlobalConstants;

namespace Math
{
    class BaseCamera;
    class Camera;
}

namespace Renderer
{
    constexpr uint32_t kCommonTextureCount = 8;
    constexpr uint32_t kTextureHeapCapacity = 4096;
    constexpr uint32_t kSamplerHeapCapacity = 2048;

    struct MaterialTables
    {
        uint32_t texture, sampler;
    };

    void Initialize();
    void Shutdown();

    bool PreflightMaterialTables(const std::vector<const Model*>& models, std::wstring& error);
    MaterialTables AllocateMaterialTables(const MaterialTextureData& material, const std::vector<TextureRef>& textures);
    bool AllocateGeometryTable(uint32_t count, uint32_t& first);
    void ReleaseMaterialTables();
    void InitCullBindings(RootSignature& root);
    void CreateStaticBuffer(ByteAddressBuffer& dest, const std::wstring& name,
        uint32_t elementCount, uint32_t elementSize, const void* initialData);
    void InitModelSamplers(RootSignature& root);
    void BindSceneHeaps(GraphicsContext& context);
    DescriptorHandle TextureHandle(uint32_t index);
    DescriptorHandle SamplerHandle(uint32_t index);

    void SetIBLTextures(TextureRef diffuseIBL, TextureRef specularIBL);
    void SetIBLBias(float lodBias);
    void UpdateGlobalDescriptors();
    void FillViewConstants(GlobalConstants& globals, const Math::BaseCamera& camera);
    void DrawSkybox(GraphicsContext& context, const Math::Camera& camera);
    void BeginShadow(GraphicsContext& context, DepthBuffer& buffer, D3D12_VIEWPORT& viewport, D3D12_RECT& scissor);
    void EndShadow(GraphicsContext& context, DepthBuffer& buffer);
}
