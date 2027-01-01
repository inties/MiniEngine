//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author:   James Stanard
//

#include "Renderer.h"
#include "GpuSubmissionTypes.h"
#include "../Core/GpuBuffer.h"
#include "../Core/UploadBuffer.h"
#include <cstring>
#include "LightManager.h"
#include "RenderTypes.h"
#include "../Model/Model.h"
#include "../Core/BufferManager.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"

#include "CompiledShaders/SkyboxVS.h"
#include "CompiledShaders/SkyboxPS.h"

#include <unordered_map>
#include <unordered_set>

using namespace Math;
using namespace Graphics;
using namespace Renderer;

namespace
{
    bool s_Initialized = false;
    DescriptorHeap s_TextureHeap;
    DescriptorHeap s_SamplerHeap;
    DescriptorHandle m_CommonTextures;
    uint32_t s_NextTexture = kCommonTextureCount;
    uint32_t s_NextSampler = 0;
    std::unordered_map<uint32_t, uint32_t> s_SamplerPermutations;
    TextureRef s_RadianceCubeMap;
    TextureRef s_IrradianceCubeMap;
    float s_SpecularIBLRange = 0.0f;
    float s_SpecularIBLBias = 0.0f;
    uint32_t g_SSAOFullScreenID = 0;
    uint32_t g_ShadowBufferID = 0;

    enum SkyboxSlot { kSkyboxVS, kSkyboxPS, kSkyboxTextures, kSkyboxSlotCount };
    std::unique_ptr<RootSignature> s_SkyboxRoot;
    GraphicsPSO s_SkyboxPSO(L"Renderer: Skybox PSO");

    SamplerDesc MakeDefaultMaterialSamplerDesc()
    {
        SamplerDesc desc;
        desc.MaxAnisotropy = 8;
        return desc;
    }

    D3D12_CPU_DESCRIPTOR_HANDLE GetMaterialSampler(uint32_t addressModes)
    {
        SamplerDesc samplerDesc;
        samplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE(addressModes & 0x3);
        samplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE(addressModes >> 2);
        return samplerDesc.CreateDescriptor();
    }
}


void Renderer::InitModelSamplers(RootSignature& root)
{
    const SamplerDesc sampler = MakeDefaultMaterialSamplerDesc();
    root.InitStaticSampler(10, sampler, D3D12_SHADER_VISIBILITY_PIXEL);
    root.InitStaticSampler(11, SamplerShadowDesc, D3D12_SHADER_VISIBILITY_PIXEL);
    root.InitStaticSampler(12, sampler, D3D12_SHADER_VISIBILITY_PIXEL);
}

void Renderer::Initialize()
{
    if (s_Initialized)
        return;

    s_SkyboxRoot = std::make_unique<RootSignature>(kSkyboxSlotCount, 1);
    s_SkyboxRoot->InitStaticSampler(10, MakeDefaultMaterialSamplerDesc(), D3D12_SHADER_VISIBILITY_PIXEL);
    (*s_SkyboxRoot)[kSkyboxVS].InitAsConstantBuffer(0, D3D12_SHADER_VISIBILITY_VERTEX);
    (*s_SkyboxRoot)[kSkyboxPS].InitAsConstantBuffer(0, D3D12_SHADER_VISIBILITY_PIXEL);
    (*s_SkyboxRoot)[kSkyboxTextures].InitAsDescriptorRange(
        D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, kCommonTextureCount, D3D12_SHADER_VISIBILITY_PIXEL);
    s_SkyboxRoot->Finalize(L"Skybox root", D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
        1u << kSkyboxTextures);

    s_SkyboxPSO.SetRootSignature(*s_SkyboxRoot);
    s_SkyboxPSO.SetRasterizerState(RasterizerDefault);
    s_SkyboxPSO.SetBlendState(BlendDisable);
    s_SkyboxPSO.SetDepthStencilState(DepthStateReadOnly);
    s_SkyboxPSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    s_SkyboxPSO.SetRenderTargetFormat(g_SceneColorBuffer.GetFormat(), g_SceneDepthBuffer.GetFormat());
    s_SkyboxPSO.SetVertexShader(g_pSkyboxVS, sizeof(g_pSkyboxVS));
    s_SkyboxPSO.SetPixelShader(g_pSkyboxPS, sizeof(g_pSkyboxPS));
    s_SkyboxPSO.Finalize();

    TextureManager::Initialize(L"");

    s_TextureHeap.Create(L"Scene Texture Descriptors", D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTextureHeapCapacity);

    // Maybe only need 2 for wrap vs. clamp?  Currently we allocate 1 for 1 with textures
    s_SamplerHeap.Create(L"Scene Sampler Descriptors", D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerHeapCapacity);

    Lighting::InitializeResources();

    // Allocate a descriptor table for the common textures at heap offset 0 (width 8).
    m_CommonTextures = s_TextureHeap.Alloc(kCommonTextureCount);
    ASSERT(s_TextureHeap.GetOffsetOfHandle(m_CommonTextures) == 0,
        "Common textures must occupy the first 8 descriptors of s_TextureHeap.");

    uint32_t DestCount = 8;
    uint32_t SourceCounts[] = { 1, 1, 1, 1, 1, 1, 1, 1 };

    D3D12_CPU_DESCRIPTOR_HANDLE SourceTextures[] =
    {
        GetDefaultTexture(kBlackCubeMap),
        GetDefaultTexture(kBlackCubeMap),
        g_SSAOFullScreen.GetSRV(),
        g_ShadowBuffer.GetSRV(),
        Lighting::m_LightBuffer.GetSRV(),
        GetDefaultTexture(kBlackTransparent2D),
        Lighting::m_LightGrid.GetSRV(),
        Lighting::m_LightIndices.GetSRV(),
    };

    g_Device->CopyDescriptors(1, &m_CommonTextures, &DestCount, DestCount, SourceTextures, SourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    g_SSAOFullScreenID = g_SSAOFullScreen.GetVersionID();
    g_ShadowBufferID = g_ShadowBuffer.GetVersionID();

    s_Initialized = true;
}

void Renderer::UpdateGlobalDescriptors(void)
{
    static uint32_t lightID = 0, headerID = 0, indexID = 0;
    if (lightID != Lighting::m_LightBuffer.GetVersionID() ||
        headerID != Lighting::m_LightGrid.GetVersionID() || indexID != Lighting::m_LightIndices.GetVersionID())
    {
        const uint32_t stride = s_TextureHeap.GetDescriptorSize();
        g_Device->CopyDescriptorsSimple(1, m_CommonTextures + 4 * stride, Lighting::m_LightBuffer.GetSRV(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_Device->CopyDescriptorsSimple(1, m_CommonTextures + 6 * stride, Lighting::m_LightGrid.GetSRV(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        g_Device->CopyDescriptorsSimple(1, m_CommonTextures + 7 * stride, Lighting::m_LightIndices.GetSRV(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        lightID = Lighting::m_LightBuffer.GetVersionID();
        headerID = Lighting::m_LightGrid.GetVersionID();
        indexID = Lighting::m_LightIndices.GetVersionID();
    }

    if (g_SSAOFullScreenID == g_SSAOFullScreen.GetVersionID() &&
        g_ShadowBufferID == g_ShadowBuffer.GetVersionID())
    {
        return;
    }

    uint32_t DestCount = 2;
    uint32_t SourceCounts[] = { 1, 1 };

    D3D12_CPU_DESCRIPTOR_HANDLE SourceTextures[] =
    {
        g_SSAOFullScreen.GetSRV(),
        g_ShadowBuffer.GetSRV(),
    };

    DescriptorHandle dest = m_CommonTextures + 2 * s_TextureHeap.GetDescriptorSize();

    g_Device->CopyDescriptors(1, &dest, &DestCount, DestCount, SourceTextures, SourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    g_SSAOFullScreenID = g_SSAOFullScreen.GetVersionID();
    g_ShadowBufferID = g_ShadowBuffer.GetVersionID();
}

void Renderer::SetIBLTextures(TextureRef diffuseIBL, TextureRef specularIBL)
{
    s_RadianceCubeMap = specularIBL;
    s_IrradianceCubeMap = diffuseIBL;

    s_SpecularIBLRange = 0.0f;
    if (!s_Initialized)
        return;

    if (s_RadianceCubeMap.IsValid())
    {
        ID3D12Resource* texRes = const_cast<ID3D12Resource*>(s_RadianceCubeMap.Get()->GetResource());
        const D3D12_RESOURCE_DESC& texDesc = texRes->GetDesc();
        s_SpecularIBLRange = Max(0.0f, (float)texDesc.MipLevels - 1);
        s_SpecularIBLBias = Min(s_SpecularIBLBias, s_SpecularIBLRange);
    }

    uint32_t DestCount = 2;
    uint32_t SourceCounts[] = { 1, 1 };

    D3D12_CPU_DESCRIPTOR_HANDLE SourceTextures[] =
    {
        specularIBL.IsValid() ? specularIBL.GetSRV() : GetDefaultTexture(kBlackCubeMap),
        diffuseIBL.IsValid() ? diffuseIBL.GetSRV() : GetDefaultTexture(kBlackCubeMap)
    };

    g_Device->CopyDescriptors(1, &m_CommonTextures, &DestCount, DestCount, SourceTextures, SourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

void Renderer::SetIBLBias(float LODBias)
{
    s_SpecularIBLBias = Min(LODBias, s_SpecularIBLRange);
}


void Renderer::Shutdown()
{
    if (!s_Initialized)
        return;

    s_RadianceCubeMap = nullptr;
    s_IrradianceCubeMap = nullptr;
    ReleaseMaterialTables();
    s_SkyboxPSO = GraphicsPSO(L"Renderer: Skybox PSO");
    s_SkyboxRoot.reset();
    Lighting::Shutdown();
    TextureManager::Shutdown();
    s_TextureHeap.Destroy();
    s_SamplerHeap.Destroy();
    s_Initialized = false;
}

bool Renderer::PreflightMaterialTables(const std::vector<const Model*>& models, std::wstring& error)
{
    uint64_t numMaterials = 0;
    std::unordered_set<uint32_t> newSamplers;
    for (const Model* model : models)
    {
        numMaterials += model->materialTextures.size();
        for (const MaterialTextureData& material : model->materialTextures)
        {
            for (uint16_t index : material.stringIdx)
            {
                if (index != kMissingTexture && index >= model->textures.size())
                {
                    error = L"Material texture index is outside its model's texture table.";
                    return false;
                }
            }
            uint32_t modes = material.addressModes;
            for (uint32_t slot = 0; slot < kNumTextures; ++slot)
            {
                if ((modes & 3u) == 0 || ((modes >> 2) & 3u) == 0)
                {
                    error = L"Invalid sampler addressing mode in model material.";
                    return false;
                }
                modes >>= 4;
            }
            if (s_SamplerPermutations.count(material.addressModes) == 0)
                newSamplers.insert(material.addressModes);
        }
    }

    if (numMaterials * kNumTextures > kTextureHeapCapacity - s_NextTexture)
    {
        error = L"Scene texture descriptor heap capacity (4096) exceeded.";
        return false;
    }
    if (newSamplers.size() * kNumTextures > kSamplerHeapCapacity - s_NextSampler)
    {
        error = L"Scene sampler descriptor heap capacity (2048) exceeded.";
        return false;
    }
    return true;
}

Renderer::MaterialTables Renderer::AllocateMaterialTables(const MaterialTextureData& material,
    const std::vector<TextureRef>& textures)
{
    const uint32_t textureIndex = s_NextTexture;
    const DescriptorHandle texture = s_TextureHeap[textureIndex];
    s_NextTexture += kNumTextures;
    const D3D12_CPU_DESCRIPTOR_HANDLE defaults[kNumTextures] = {
        GetDefaultTexture(kWhiteOpaque2D), GetDefaultTexture(kWhiteOpaque2D), GetDefaultTexture(kWhiteOpaque2D),
        GetDefaultTexture(kBlackTransparent2D), GetDefaultTexture(kDefaultNormalMap),
    };
    D3D12_CPU_DESCRIPTOR_HANDLE source[kNumTextures];
    for (uint32_t slot = 0; slot < kNumTextures; ++slot)
    {
        const uint16_t index = material.stringIdx[slot];
        source[slot] = index == kMissingTexture ? defaults[slot] : textures[index].GetSRV();
    }
    const uint32_t count = kNumTextures;
    const uint32_t sourceCounts[] = {1, 1, 1, 1, 1};
    g_Device->CopyDescriptors(1, &texture, &count, count, source, sourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    auto sampler = s_SamplerPermutations.find(material.addressModes);
    if (sampler == s_SamplerPermutations.end())
    {
        const uint32_t samplerIndex = s_NextSampler;
        const DescriptorHandle table = s_SamplerHeap[samplerIndex];
        s_NextSampler += kNumTextures;
        uint32_t modes = material.addressModes;
        for (uint32_t slot = 0; slot < kNumTextures; ++slot)
        {
            source[slot] = GetMaterialSampler(modes & 0xFu);
            modes >>= 4;
        }
        g_Device->CopyDescriptors(1, &table, &count, count, source, sourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        sampler = s_SamplerPermutations.emplace(material.addressModes, samplerIndex).first;
    }
    return {textureIndex, sampler->second};
}

bool Renderer::AllocateGeometryTable(uint32_t count, uint32_t& first)
{
    if (count > kTextureHeapCapacity - s_NextTexture)
        return false;
    first = s_NextTexture;
    s_NextTexture += count;
    return true;
}

void Renderer::ReleaseMaterialTables()
{
    s_NextTexture = kCommonTextureCount;
    s_NextSampler = 0;
    s_SamplerPermutations.clear();
}

void Renderer::BindSceneHeaps(GraphicsContext& context)
{
    D3D12_DESCRIPTOR_HEAP_TYPE types[] = {D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER};
    ID3D12DescriptorHeap* heaps[] = {s_TextureHeap.GetHeapPointer(), s_SamplerHeap.GetHeapPointer()};
    context.SetDescriptorHeaps(2, types, heaps);
}

DescriptorHandle Renderer::TextureHandle(uint32_t index)
{
    return s_TextureHeap[index];
}

DescriptorHandle Renderer::SamplerHandle(uint32_t index)
{
    return s_SamplerHeap[index];
}

void Renderer::FillViewConstants(GlobalConstants& globals, const Math::BaseCamera& camera)
{
    globals.ViewProjMatrix = camera.GetViewProjMatrix();
    globals.CameraPos = camera.GetPosition();
    globals.IBLRange = s_SpecularIBLRange - s_SpecularIBLBias;
    globals.IBLBias = s_SpecularIBLBias;
}

void Renderer::BeginShadow(GraphicsContext& context, DepthBuffer& shadowBuffer, D3D12_VIEWPORT& viewport, D3D12_RECT& scissor)
{
    context.TransitionResource(shadowBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
    context.ClearDepth(shadowBuffer);
    context.SetDepthStencilTarget(shadowBuffer.GetDSV());

    if (viewport.Width == 0.0f)
    {
        viewport.TopLeftX = 0.0f;
        viewport.TopLeftY = 0.0f;
        viewport.Width = static_cast<float>(shadowBuffer.GetWidth());
        viewport.Height = static_cast<float>(shadowBuffer.GetHeight());
        viewport.MinDepth = 0.0f;
        viewport.MaxDepth = 1.0f;

        scissor.left = 1;
        scissor.right = static_cast<LONG>(shadowBuffer.GetWidth()) - 2;
        scissor.top = 1;
        scissor.bottom = static_cast<LONG>(shadowBuffer.GetHeight()) - 2;
    }

    context.SetViewportAndScissor(viewport, scissor);
}

void Renderer::EndShadow(GraphicsContext& context, DepthBuffer& shadowBuffer)
{
    context.TransitionResource(shadowBuffer, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::DrawSkybox( GraphicsContext& gfxContext, const Camera& camera )
{
    ScopedTimer _prof(L"Draw Skybox", gfxContext);

    __declspec(align(16)) struct SkyboxVSCB
    {
        Matrix4 ProjInverse;
        Matrix3 ViewInverse;
    } skyVSCB;
    skyVSCB.ProjInverse = Invert(camera.GetProjMatrix());
    skyVSCB.ViewInverse = Invert(camera.GetViewMatrix()).Get3x3();

    __declspec(align(16)) struct SkyboxPSCB
    {
        float TextureLevel;
    } skyPSCB;
    skyPSCB.TextureLevel = s_SpecularIBLBias;

    gfxContext.SetRootSignature(*s_SkyboxRoot);
    gfxContext.SetPipelineState(s_SkyboxPSO);

    gfxContext.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    BindSceneHeaps(gfxContext);
    gfxContext.SetDynamicConstantBufferView(kSkyboxVS, sizeof(SkyboxVSCB), &skyVSCB);
    gfxContext.SetDynamicConstantBufferView(kSkyboxPS, sizeof(SkyboxPSCB), &skyPSCB);
    gfxContext.SetDescriptorTable(kSkyboxTextures, m_CommonTextures);
    gfxContext.Draw(3);
}

void Renderer::InitCullBindings(RootSignature& root)
{
    root[kCullConstantsCBV].InitAsConstantBuffer(0);
    root[kCullObjectsSRV].InitAsBufferSRV(0);
    root[kCullGroupsSRV].InitAsBufferSRV(1);
    root[kCullTransformsSRV].InitAsBufferSRV(2);
    root[kCullVisibleIDsUAV].InitAsBufferUAV(0);
    root[kCullInstanceCountsUAV].InitAsBufferUAV(1);
}

void Renderer::CreateStaticBuffer(
    ByteAddressBuffer& dest,
    const std::wstring& name,
    uint32_t elementCount,
    uint32_t elementSize,
    const void* initialData)
{
    ASSERT(elementCount > 0 && initialData != nullptr);
    const size_t totalBytes = static_cast<size_t>(elementCount) * elementSize;
    UploadBuffer upload;
    upload.Create(name + L" Upload", totalBytes);
    std::memcpy(upload.Map(), initialData, totalBytes);
    upload.Unmap();
    dest.Create(name, elementCount, elementSize, upload);
}
