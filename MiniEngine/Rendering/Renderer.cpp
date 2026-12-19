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
#include "../Model/Model.h"
#include "../Model/ModelLoader.h"
#include "../Model/ConstantBuffers.h"
#include "LightManager.h"
#include "../Model/TextureConvert.h"
#include "../Core/RootSignature.h"
#include "../Core/PipelineState.h"
#include "../Core/GraphicsCommon.h"
#include "../Core/BufferManager.h"

#include "CompiledShaders/DefaultVS.h"
#include "CompiledShaders/DefaultSkinVS.h"
#include "CompiledShaders/DefaultPS.h"
#include "CompiledShaders/DefaultNoUV1VS.h"
#include "CompiledShaders/DefaultNoUV1SkinVS.h"
#include "CompiledShaders/DefaultNoUV1PS.h"
#include "CompiledShaders/DefaultNoTangentVS.h"
#include "CompiledShaders/DefaultNoTangentSkinVS.h"
#include "CompiledShaders/DefaultNoTangentPS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1VS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1SkinVS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/DepthOnlyVS.h"
#include "CompiledShaders/DepthOnlySkinVS.h"
#include "CompiledShaders/CutoutDepthVS.h"
#include "CompiledShaders/CutoutDepthSkinVS.h"
#include "CompiledShaders/CutoutDepthPS.h"
#include "CompiledShaders/SkyboxVS.h"
#include "CompiledShaders/SkyboxPS.h"
#include "CompiledShaders/GpuDepthOnlyVS.h"
#include "CompiledShaders/GpuCutoutDepthVS.h"
#include "CompiledShaders/GpuCutoutDepthPS.h"
#include "CompiledShaders/GpuDefaultVS.h"
#include "CompiledShaders/GpuDefaultPS.h"
#include "CompiledShaders/GpuDefaultNoUV1VS.h"
#include "CompiledShaders/GpuDefaultNoUV1PS.h"
#include "CompiledShaders/GpuDefaultNoTangentVS.h"
#include "CompiledShaders/GpuDefaultNoTangentPS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1VS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/CullInstancesCS.h"
#include "CompiledShaders/BuildDrawCommandsCS.h"

#include <climits>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>

#pragma warning(disable:4319) // '~': zero extending 'uint32_t' to 'uint64_t' of greater size

using namespace Math;
using namespace Graphics;
using namespace Renderer;
using ModelConversion::MaterialConstantData;
using ModelConversion::MaterialTextureData;

namespace Renderer
{
    BoolVar SeparateZPass("Renderer/Separate Z Pass", true);

    bool s_Initialized = false;

    DescriptorHeap s_TextureHeap;
    DescriptorHeap s_SamplerHeap;
    std::vector<GraphicsPSO> sm_PSOs;
    std::unordered_map<uint32_t, uint32_t> s_SamplerPermutations;

    TextureRef s_RadianceCubeMap;
    TextureRef s_IrradianceCubeMap;
    float s_SpecularIBLRange = 0.0f;
    float s_SpecularIBLBias = 0.0f;
    uint32_t g_SSAOFullScreenID = 0;
    uint32_t g_ShadowBufferID = 0;

    RootSignature m_RootSig;
    GraphicsPSO m_SkyboxPSO(L"Renderer: Skybox PSO");
    GraphicsPSO m_DefaultPSO(L"Renderer: Default PSO"); // Not finalized.  Used as a template.

    DescriptorHandle m_CommonTextures;

    bool s_GpuPipelinesInitialized = false;
    bool s_SupportsGpuDrawing = false;
    std::wstring s_GpuDrawingDisabledReason;
    std::unique_ptr<RootSignature> s_GpuGraphicsRootSig;
    std::unique_ptr<RootSignature> s_CullRootSig;
    std::unique_ptr<RootSignature> s_BuildRootSig;
    std::unique_ptr<ComputePSO> s_CullPSO;
    std::unique_ptr<ComputePSO> s_BuildPSO;
    std::vector<GraphicsPSO> s_GpuPSOs;
    std::unordered_map<uint64_t, uint32_t> s_GpuPsoCache;
}

namespace
{
    constexpr uint32_t kTextureHeapCapacity = 4096;
    constexpr uint32_t kSamplerHeapCapacity = 2048;
    constexpr uint32_t kCommonTextureDescriptorCount = 8;

    SamplerDesc MakeDefaultMaterialSamplerDesc()
    {
        SamplerDesc desc;
        desc.MaxAnisotropy = 8;
        return desc;
    }

    uint32_t SelectDepthSourcePSO(uint16_t psoFlags, bool shadow)
    {
        const bool alphaTest = (psoFlags & PSOFlags::kAlphaTest) == PSOFlags::kAlphaTest;
        const bool skinned = (psoFlags & PSOFlags::kHasSkin) == PSOFlags::kHasSkin;
        const uint32_t depthPSO = (skinned ? 2u : 0u) + (alphaTest ? 1u : 0u);
        return shadow ? (depthPSO + 4u) : depthPSO;
    }

    uint32_t SelectColorSourcePSO(const Mesh& mesh, bool separateZPass)
    {
        const bool alphaBlend = (mesh.psoFlags & PSOFlags::kAlphaBlend) == PSOFlags::kAlphaBlend;
        const bool alphaTest = (mesh.psoFlags & PSOFlags::kAlphaTest) == PSOFlags::kAlphaTest;
        if (!alphaBlend && (separateZPass || alphaTest))
            return static_cast<uint32_t>(mesh.pso) + 1u;
        return static_cast<uint32_t>(mesh.pso);
    }

    bool QueryGpuDrawingCapabilities(std::wstring& reasonOut)
    {
        reasonOut.clear();

        D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
        if (FAILED(g_Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
            options.ResourceBindingTier < D3D12_RESOURCE_BINDING_TIER_2)
        {
            reasonOut = L"Device requires D3D12 Resource Binding Tier 2 or higher for bindless GPU-driven rendering.";
            return false;
        }

        D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 = {};
        if (FAILED(g_Device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1))) ||
            !options1.WaveOps)
        {
            reasonOut = L"Device does not support HLSL Wave operations required by GPU culling and command building.";
            return false;
        }

#if defined(_M_X64)
        constexpr D3D_SHADER_MODEL kRequiredShaderModel = D3D_SHADER_MODEL_6_2;
        constexpr const wchar_t* kRequiredShaderModelName = L"6.2";
#else
        constexpr D3D_SHADER_MODEL kRequiredShaderModel = D3D_SHADER_MODEL_6_0;
        constexpr const wchar_t* kRequiredShaderModelName = L"6.0";
#endif
        D3D12_FEATURE_DATA_SHADER_MODEL shaderModel = { kRequiredShaderModel };
        if (FAILED(g_Device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shaderModel, sizeof(shaderModel))) ||
            shaderModel.HighestShaderModel < kRequiredShaderModel)
        {
            reasonOut = std::wstring(L"Device does not support required Shader Model ") + kRequiredShaderModelName + L".";
            return false;
        }

        return true;
    }

    void EnsureGpuDrivenPipelinesInitialized()
    {
        if (s_GpuPipelinesInitialized || !s_Initialized)
            return;

        s_GpuPipelinesInitialized = true;
        s_SupportsGpuDrawing = QueryGpuDrawingCapabilities(s_GpuDrawingDisabledReason);
        if (!s_SupportsGpuDrawing)
            return;

        const SamplerDesc defaultSamplerDesc = MakeDefaultMaterialSamplerDesc();
        const SamplerDesc cubeMapSamplerDesc = defaultSamplerDesc;

        s_GpuGraphicsRootSig = std::make_unique<RootSignature>(kNumGpuGraphicsRootBindings, 3);
        s_GpuGraphicsRootSig->InitStaticSampler(10, defaultSamplerDesc, D3D12_SHADER_VISIBILITY_PIXEL);
        s_GpuGraphicsRootSig->InitStaticSampler(11, SamplerShadowDesc, D3D12_SHADER_VISIBILITY_PIXEL);
        s_GpuGraphicsRootSig->InitStaticSampler(12, cubeMapSamplerDesc, D3D12_SHADER_VISIBILITY_PIXEL);
        (*s_GpuGraphicsRootSig)[kGpuVisibleBase].InitAsConstants(0, 1, D3D12_SHADER_VISIBILITY_VERTEX, 0);
        (*s_GpuGraphicsRootSig)[kGpuGlobalCBV].InitAsConstantBuffer(1, D3D12_SHADER_VISIBILITY_ALL, 0);
        (*s_GpuGraphicsRootSig)[kGpuObjectsSRV].InitAsBufferSRV(0, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*s_GpuGraphicsRootSig)[kGpuTransformsSRV].InitAsBufferSRV(1, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*s_GpuGraphicsRootSig)[kGpuVisibleIDsSRV].InitAsBufferSRV(2, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*s_GpuGraphicsRootSig)[kGpuMaterialsSRV].InitAsBufferSRV(3, D3D12_SHADER_VISIBILITY_PIXEL, 2);
        (*s_GpuGraphicsRootSig)[kGpuTexturesTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 1);
        (*s_GpuGraphicsRootSig)[kGpuSamplersTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 1);
        (*s_GpuGraphicsRootSig)[kGpuCommonSRVsTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, kCommonTextureDescriptorCount, D3D12_SHADER_VISIBILITY_PIXEL, 0);

        constexpr uint32_t kDirectTableMask =
            (1u << kGpuTexturesTable) | (1u << kGpuSamplersTable) | (1u << kGpuCommonSRVsTable);
        s_GpuGraphicsRootSig->Finalize(
            L"GpuDrivenGraphicsRootSig",
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            kDirectTableMask);

        s_CullRootSig = std::make_unique<RootSignature>(kNumGpuCullRootBindings, 0);
        (*s_CullRootSig)[kCullConstantsCBV].InitAsConstantBuffer(0);
        (*s_CullRootSig)[kCullObjectsSRV].InitAsBufferSRV(0);
        (*s_CullRootSig)[kCullGroupsSRV].InitAsBufferSRV(1);
        (*s_CullRootSig)[kCullTransformsSRV].InitAsBufferSRV(2);
        (*s_CullRootSig)[kCullVisibleIDsUAV].InitAsBufferUAV(0);
        (*s_CullRootSig)[kCullInstanceCountsUAV].InitAsBufferUAV(1);
        s_CullRootSig->Finalize(L"GpuCullRootSig");

        s_CullPSO = std::make_unique<ComputePSO>(L"Renderer: Cull Instances CS");
        s_CullPSO->SetRootSignature(*s_CullRootSig);
        s_CullPSO->SetComputeShader(g_pCullInstancesCS, sizeof(g_pCullInstancesCS));
        s_CullPSO->Finalize();

        s_BuildRootSig = std::make_unique<RootSignature>(kNumGpuBuildRootBindings, 0);
        (*s_BuildRootSig)[kBuildConstantsCBV].InitAsConstantBuffer(0);
        (*s_BuildRootSig)[kBuildDrawItemsSRV].InitAsBufferSRV(0);
        (*s_BuildRootSig)[kBuildBinRangesSRV].InitAsBufferSRV(1);
        (*s_BuildRootSig)[kBuildTemplatesSRV].InitAsBufferSRV(2);
        (*s_BuildRootSig)[kBuildInstanceCountsSRV].InitAsBufferSRV(3);
        (*s_BuildRootSig)[kBuildArgsUAV].InitAsBufferUAV(0);
        (*s_BuildRootSig)[kBuildCommandCountsUAV].InitAsBufferUAV(1);
        s_BuildRootSig->Finalize(L"GpuBuildRootSig");

        s_BuildPSO = std::make_unique<ComputePSO>(L"Renderer: Build Draw Commands CS");
        s_BuildPSO->SetRootSignature(*s_BuildRootSig);
        s_BuildPSO->SetComputeShader(g_pBuildDrawCommandsCS, sizeof(g_pBuildDrawCommandsCS));
        s_BuildPSO->Finalize();
    }

    D3D12_CPU_DESCRIPTOR_HANDLE GetMaterialSampler(uint32_t addressModes)
    {
        SamplerDesc samplerDesc;
        samplerDesc.AddressU = D3D12_TEXTURE_ADDRESS_MODE(addressModes & 0x3);
        samplerDesc.AddressV = D3D12_TEXTURE_ADDRESS_MODE(addressModes >> 2);
        return samplerDesc.CreateDescriptor();
    }
}

void Renderer::Initialize(void)
{
    if (s_Initialized)
        return;

    SamplerDesc DefaultSamplerDesc = MakeDefaultMaterialSamplerDesc();
    SamplerDesc CubeMapSamplerDesc = DefaultSamplerDesc;

    m_RootSig.Reset(kNumRootBindings, 3);
    m_RootSig.InitStaticSampler(10, DefaultSamplerDesc, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig.InitStaticSampler(11, SamplerShadowDesc, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig.InitStaticSampler(12, CubeMapSamplerDesc, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig[kMeshConstants].InitAsConstantBuffer(0, D3D12_SHADER_VISIBILITY_VERTEX);
    m_RootSig[kMaterialConstants].InitAsConstantBuffer(0, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig[kMaterialSRVs].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 10, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig[kMaterialSamplers].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, 10, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig[kCommonSRVs].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, 10, D3D12_SHADER_VISIBILITY_PIXEL);
    m_RootSig[kCommonCBV].InitAsConstantBuffer(1);
    m_RootSig[kSkinMatrices].InitAsBufferSRV(20, D3D12_SHADER_VISIBILITY_VERTEX);
    m_RootSig.Finalize(L"RootSig", D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);

    DXGI_FORMAT ColorFormat = g_SceneColorBuffer.GetFormat();
    DXGI_FORMAT DepthFormat = g_SceneDepthBuffer.GetFormat();

    D3D12_INPUT_ELEMENT_DESC posOnly[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_INPUT_ELEMENT_DESC posAndUV[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT,       0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_INPUT_ELEMENT_DESC skinPos[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "BLENDWEIGHT", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_INPUT_ELEMENT_DESC skinPosAndUV[] =
    {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT,       0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "BLENDWEIGHT", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    ASSERT(sm_PSOs.size() == 0);

    // Depth Only PSOs

    GraphicsPSO DepthOnlyPSO(L"Renderer: Depth Only PSO");
    DepthOnlyPSO.SetRootSignature(m_RootSig);
    DepthOnlyPSO.SetRasterizerState(RasterizerDefault);
    DepthOnlyPSO.SetBlendState(BlendDisable);
    DepthOnlyPSO.SetDepthStencilState(DepthStateReadWrite);
    DepthOnlyPSO.SetInputLayout(_countof(posOnly), posOnly);
    DepthOnlyPSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    DepthOnlyPSO.SetRenderTargetFormats(0, nullptr, DepthFormat);
    DepthOnlyPSO.SetVertexShader(g_pDepthOnlyVS, sizeof(g_pDepthOnlyVS));
    DepthOnlyPSO.Finalize();
    sm_PSOs.push_back(DepthOnlyPSO);

    GraphicsPSO CutoutDepthPSO(L"Renderer: Cutout Depth PSO");
    CutoutDepthPSO = DepthOnlyPSO;
    CutoutDepthPSO.SetInputLayout(_countof(posAndUV), posAndUV);
    CutoutDepthPSO.SetRasterizerState(RasterizerTwoSided);
    CutoutDepthPSO.SetVertexShader(g_pCutoutDepthVS, sizeof(g_pCutoutDepthVS));
    CutoutDepthPSO.SetPixelShader(g_pCutoutDepthPS, sizeof(g_pCutoutDepthPS));
    CutoutDepthPSO.Finalize();
    sm_PSOs.push_back(CutoutDepthPSO);

    GraphicsPSO SkinDepthOnlyPSO = DepthOnlyPSO;
    SkinDepthOnlyPSO.SetInputLayout(_countof(skinPos), skinPos);
    SkinDepthOnlyPSO.SetVertexShader(g_pDepthOnlySkinVS, sizeof(g_pDepthOnlySkinVS));
    SkinDepthOnlyPSO.Finalize();
    sm_PSOs.push_back(SkinDepthOnlyPSO);

    GraphicsPSO SkinCutoutDepthPSO = CutoutDepthPSO;
    SkinCutoutDepthPSO.SetInputLayout(_countof(skinPosAndUV), skinPosAndUV);
    SkinCutoutDepthPSO.SetVertexShader(g_pCutoutDepthSkinVS, sizeof(g_pCutoutDepthSkinVS));
    SkinCutoutDepthPSO.Finalize();
    sm_PSOs.push_back(SkinCutoutDepthPSO);

    ASSERT(sm_PSOs.size() == 4);

    // Shadow PSOs

    DepthOnlyPSO.SetRasterizerState(RasterizerShadow);
    DepthOnlyPSO.SetRenderTargetFormats(0, nullptr, g_ShadowBuffer.GetFormat());
    DepthOnlyPSO.Finalize();
    sm_PSOs.push_back(DepthOnlyPSO);

    CutoutDepthPSO.SetRasterizerState(RasterizerShadowTwoSided);
    CutoutDepthPSO.SetRenderTargetFormats(0, nullptr, g_ShadowBuffer.GetFormat());
    CutoutDepthPSO.Finalize();
    sm_PSOs.push_back(CutoutDepthPSO);

    SkinDepthOnlyPSO.SetRasterizerState(RasterizerShadow);
    SkinDepthOnlyPSO.SetRenderTargetFormats(0, nullptr, g_ShadowBuffer.GetFormat());
    SkinDepthOnlyPSO.Finalize();
    sm_PSOs.push_back(SkinDepthOnlyPSO);

    SkinCutoutDepthPSO.SetRasterizerState(RasterizerShadowTwoSided);
    SkinCutoutDepthPSO.SetRenderTargetFormats(0, nullptr, g_ShadowBuffer.GetFormat());
    SkinCutoutDepthPSO.Finalize();
    sm_PSOs.push_back(SkinCutoutDepthPSO);

    ASSERT(sm_PSOs.size() == 8);

    // Default PSO

    m_DefaultPSO.SetRootSignature(m_RootSig);
    m_DefaultPSO.SetRasterizerState(RasterizerDefault);
    m_DefaultPSO.SetBlendState(BlendDisable);
    m_DefaultPSO.SetDepthStencilState(DepthStateReadWrite);
    m_DefaultPSO.SetInputLayout(0, nullptr);
    m_DefaultPSO.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    m_DefaultPSO.SetRenderTargetFormats(1, &ColorFormat, DepthFormat);
    m_DefaultPSO.SetVertexShader(g_pDefaultVS, sizeof(g_pDefaultVS));
    m_DefaultPSO.SetPixelShader(g_pDefaultPS, sizeof(g_pDefaultPS));

    // Skybox PSO

    m_SkyboxPSO = m_DefaultPSO;
    m_SkyboxPSO.SetDepthStencilState(DepthStateReadOnly);
    m_SkyboxPSO.SetInputLayout(0, nullptr);
    m_SkyboxPSO.SetVertexShader(g_pSkyboxVS, sizeof(g_pSkyboxVS));
    m_SkyboxPSO.SetPixelShader(g_pSkyboxPS, sizeof(g_pSkyboxPS));
    m_SkyboxPSO.Finalize();

    TextureManager::Initialize(L"");

    s_TextureHeap.Create(L"Scene Texture Descriptors", D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kTextureHeapCapacity);

    // Maybe only need 2 for wrap vs. clamp?  Currently we allocate 1 for 1 with textures
    s_SamplerHeap.Create(L"Scene Sampler Descriptors", D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerHeapCapacity);

    Lighting::InitializeResources();

    // Allocate a descriptor table for the common textures at heap offset 0 (width 8).
    m_CommonTextures = s_TextureHeap.Alloc(kCommonTextureDescriptorCount);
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
        Lighting::m_LightShadowArray.GetSRV(),
        Lighting::m_LightGrid.GetSRV(),
        Lighting::m_LightGridBitMask.GetSRV(),
    };

    g_Device->CopyDescriptors(1, &m_CommonTextures, &DestCount, DestCount, SourceTextures, SourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    g_SSAOFullScreenID = g_SSAOFullScreen.GetVersionID();
    g_ShadowBufferID = g_ShadowBuffer.GetVersionID();

    s_Initialized = true;
}

bool Renderer::SupportsGpuDrawing(std::wstring* reasonOut)
{
    if (!s_Initialized)
    {
        if (reasonOut != nullptr)
            *reasonOut = L"Renderer is not initialized.";
        return false;
    }

    EnsureGpuDrivenPipelinesInitialized();
    if (reasonOut != nullptr)
        *reasonOut = s_SupportsGpuDrawing ? L"" : s_GpuDrawingDisabledReason;
    return s_SupportsGpuDrawing;
}

uint32_t Renderer::ResolveGpuPSO(Pass pass, const Mesh& mesh)
{
    EnsureGpuDrivenPipelinesInitialized();
    ASSERT(s_Initialized && s_SupportsGpuDrawing, "GPU-driven drawing is not supported or initialized.");
    ASSERT((mesh.psoFlags & (PSOFlags::kHasSkin | PSOFlags::kAlphaBlend)) == 0,
        "Skinned and alpha-blended meshes are not supported by GPU-driven PSOs.");

    uint32_t sourcePsoIdx = 0;
    switch (pass)
    {
    case Pass::Depth:
        sourcePsoIdx = SelectDepthSourcePSO(mesh.psoFlags, false);
        break;
    case Pass::Shadow:
        sourcePsoIdx = SelectDepthSourcePSO(mesh.psoFlags, true);
        break;
    case Pass::Opaque:
        sourcePsoIdx = SelectColorSourcePSO(mesh, true);
        break;
    default:
        ASSERT(false, "Invalid Renderer::Pass value.");
        return 0;
    }

    ASSERT(sourcePsoIdx < sm_PSOs.size(), "Source CPU PSO index out of range.");

    const uint64_t cacheKey = (static_cast<uint64_t>(pass) << 32) | static_cast<uint64_t>(sourcePsoIdx);
    auto found = s_GpuPsoCache.find(cacheKey);
    if (found != s_GpuPsoCache.end())
        return found->second;

    GraphicsPSO gpuPso = sm_PSOs[sourcePsoIdx];
    gpuPso.SetRootSignature(*s_GpuGraphicsRootSig);

    if (pass == Pass::Depth || pass == Pass::Shadow)
    {
        if ((mesh.psoFlags & PSOFlags::kAlphaTest) == PSOFlags::kAlphaTest)
        {
            gpuPso.SetVertexShader(g_pGpuCutoutDepthVS, sizeof(g_pGpuCutoutDepthVS));
            gpuPso.SetPixelShader(g_pGpuCutoutDepthPS, sizeof(g_pGpuCutoutDepthPS));
        }
        else
        {
            gpuPso.SetVertexShader(g_pGpuDepthOnlyVS, sizeof(g_pGpuDepthOnlyVS));
        }
    }
    else
    {
        const bool hasTangent = (mesh.psoFlags & PSOFlags::kHasTangent) != 0;
        const bool hasUV1 = (mesh.psoFlags & PSOFlags::kHasUV1) != 0;
        if (hasTangent && hasUV1)
        {
            gpuPso.SetVertexShader(g_pGpuDefaultVS, sizeof(g_pGpuDefaultVS));
            gpuPso.SetPixelShader(g_pGpuDefaultPS, sizeof(g_pGpuDefaultPS));
        }
        else if (hasTangent)
        {
            gpuPso.SetVertexShader(g_pGpuDefaultNoUV1VS, sizeof(g_pGpuDefaultNoUV1VS));
            gpuPso.SetPixelShader(g_pGpuDefaultNoUV1PS, sizeof(g_pGpuDefaultNoUV1PS));
        }
        else if (hasUV1)
        {
            gpuPso.SetVertexShader(g_pGpuDefaultNoTangentVS, sizeof(g_pGpuDefaultNoTangentVS));
            gpuPso.SetPixelShader(g_pGpuDefaultNoTangentPS, sizeof(g_pGpuDefaultNoTangentPS));
        }
        else
        {
            gpuPso.SetVertexShader(g_pGpuDefaultNoTangentNoUV1VS, sizeof(g_pGpuDefaultNoTangentNoUV1VS));
            gpuPso.SetPixelShader(g_pGpuDefaultNoTangentNoUV1PS, sizeof(g_pGpuDefaultNoTangentNoUV1PS));
        }
    }

    gpuPso.Finalize();

    for (uint32_t i = 0; i < static_cast<uint32_t>(s_GpuPSOs.size()); ++i)
    {
        if (gpuPso.GetPipelineStateObject() == s_GpuPSOs[i].GetPipelineStateObject())
        {
            s_GpuPsoCache.emplace(cacheKey, i);
            return i;
        }
    }

    const uint32_t newId = static_cast<uint32_t>(s_GpuPSOs.size());
    s_GpuPSOs.push_back(gpuPso);
    s_GpuPsoCache.emplace(cacheKey, newId);
    return newId;
}

const GraphicsPSO& Renderer::GetGpuPSO(uint32_t psoID)
{
    ASSERT(psoID < s_GpuPSOs.size(), "GPU PSO index out of range.");
    return s_GpuPSOs[psoID];
}

const RootSignature& Renderer::GetGpuGraphicsRoot(void)
{
    ASSERT(s_GpuGraphicsRootSig != nullptr, "GPU graphics root signature is not initialized.");
    return *s_GpuGraphicsRootSig;
}

const ComputePSO& Renderer::GetCullPSO(void)
{
    ASSERT(s_CullPSO != nullptr, "GPU cull compute PSO is not initialized.");
    return *s_CullPSO;
}

const ComputePSO& Renderer::GetBuildPSO(void)
{
    ASSERT(s_BuildPSO != nullptr, "GPU build draw commands compute PSO is not initialized.");
    return *s_BuildPSO;
}

void Renderer::BindGpuGraphicsDescriptorTables(GraphicsContext& gfxContext)
{
    gfxContext.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, s_TextureHeap.GetHeapPointer());
    gfxContext.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, s_SamplerHeap.GetHeapPointer());
    gfxContext.SetDescriptorTable(kGpuTexturesTable, s_TextureHeap[kCommonTextureDescriptorCount]);
    gfxContext.SetDescriptorTable(kGpuSamplersTable, s_SamplerHeap[0]);
    gfxContext.SetDescriptorTable(kGpuCommonSRVsTable, m_CommonTextures);
}

void Renderer::UpdateGlobalDescriptors(void)
{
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

void Renderer::Shutdown(void)
{
    if (!s_Initialized)
        return;

    s_RadianceCubeMap = nullptr;
    s_IrradianceCubeMap = nullptr;
    s_SamplerPermutations.clear();
    s_GpuPsoCache.clear();
    s_GpuPSOs.clear();
    s_BuildPSO.reset();
    s_CullPSO.reset();
    s_BuildRootSig.reset();
    s_CullRootSig.reset();
    s_GpuGraphicsRootSig.reset();
    s_GpuPipelinesInitialized = false;
    s_SupportsGpuDrawing = false;
    s_GpuDrawingDisabledReason.clear();
    sm_PSOs.clear();
    Lighting::Shutdown();
    TextureManager::Shutdown();
    s_TextureHeap.Destroy();
    s_SamplerHeap.Destroy();
    s_Initialized = false;
}

bool Renderer::InitializeModelResources(Model& model, const ModelRenderInitData& initData, std::wstring& errorOut)
{
    static_assert((_alignof(MaterialConstants) & 255) == 0, "CBVs need 256 byte alignment");

    if (!s_Initialized)
    {
        errorOut = L"Renderer is not initialized.";
        return false;
    }

    if (initData.numMaterials > 0 && !s_TextureHeap.HasAvailableSpace(initData.numMaterials * kNumTextures))
    {
        errorOut = L"Texture descriptor heap capacity (4096) exceeded.";
        return false;
    }

    // Validate indices and count new sampler descriptor tables before mutating shared heaps.
    std::unordered_set<uint32_t> pendingSamplers;
    for (uint32_t matIdx = 0; matIdx < initData.numMaterials; ++matIdx)
    {
        const MaterialTextureData& srcMat = initData.materialTextures[matIdx];
        for (uint32_t j = 0; j < kNumTextures; ++j)
        {
            if (srcMat.stringIdx[j] != 0xFFFF && srcMat.stringIdx[j] >= initData.numTextures)
            {
                errorOut = L"Material texture index out of range.";
                return false;
            }
        }
        if (s_SamplerPermutations.find(srcMat.addressModes) == s_SamplerPermutations.end())
            pendingSamplers.insert(srcMat.addressModes);
    }

    if (!pendingSamplers.empty() && !s_SamplerHeap.HasAvailableSpace(static_cast<uint32_t>(pendingSamplers.size()) * kNumTextures))
    {
        errorOut = L"Sampler descriptor heap capacity (2048) exceeded.";
        return false;
    }

    bool validMeshMaterials = true;
    model.ForEachMesh([&](const Mesh& mesh)
    {
        if (mesh.materialCBV >= initData.numMaterials)
            validMeshMaterials = false;
    });
    if (!validMeshMaterials)
    {
        errorOut = L"Mesh material index out of range.";
        return false;
    }

    if (initData.geometrySize > 0)
    {
        if (initData.geometryUpload == nullptr ||
            initData.geometryUpload->GetResource() == nullptr ||
            initData.geometryUpload->GetBufferSize() < initData.geometrySize)
        {
            errorOut = L"Missing or undersized geometry upload buffer.";
            return false;
        }
        model.m_DataBuffer.Create(L"Model Data", initData.geometrySize, 1, *initData.geometryUpload);
    }

    if (initData.numMaterials > 0)
    {
        UploadBuffer materialUpload;
        materialUpload.Create(L"Material Constant Upload", initData.numMaterials * sizeof(MaterialConstants));
        MaterialConstants* materialCBV = reinterpret_cast<MaterialConstants*>(materialUpload.Map());
        for (uint32_t i = 0; i < initData.numMaterials; ++i)
        {
            std::memcpy(materialCBV + i, initData.materialConstants + i, sizeof(MaterialConstantData));
        }
        materialUpload.Unmap();
        model.m_MaterialConstants.Create(L"Material Constants", initData.numMaterials, sizeof(MaterialConstants), materialUpload);
    }

    model.textures.resize(initData.numTextures);
    for (uint32_t ti = 0; ti < initData.numTextures; ++ti)
    {
        std::wstring originalFile = initData.basePath + initData.textureNames[ti];
        CompileTextureOnDemand(originalFile, initData.textureOptions[ti]);

        std::wstring ddsFile = Utility::RemoveExtension(originalFile) + L".dds";
        model.textures[ti] = TextureManager::LoadDDSFromFile(ddsFile);
    }

    std::vector<uint32_t> tableOffsets(initData.numMaterials);
    model.m_GpuMaterials.resize(initData.numMaterials);
    for (uint32_t matIdx = 0; matIdx < initData.numMaterials; ++matIdx)
    {
        const MaterialTextureData& srcMat = initData.materialTextures[matIdx];

        DescriptorHandle TextureHandles = s_TextureHeap.Alloc(kNumTextures);
        uint32_t SRVDescriptorTable = s_TextureHeap.GetOffsetOfHandle(TextureHandles);

        uint32_t DestCount = kNumTextures;
        uint32_t SourceCounts[kNumTextures] = { 1, 1, 1, 1, 1 };

        D3D12_CPU_DESCRIPTOR_HANDLE DefaultTextures[kNumTextures] =
        {
            GetDefaultTexture(kWhiteOpaque2D),
            GetDefaultTexture(kWhiteOpaque2D),
            GetDefaultTexture(kWhiteOpaque2D),
            GetDefaultTexture(kBlackTransparent2D),
            GetDefaultTexture(kDefaultNormalMap)
        };

        D3D12_CPU_DESCRIPTOR_HANDLE SourceTextures[kNumTextures];
        for (uint32_t j = 0; j < kNumTextures; ++j)
        {
            if (srcMat.stringIdx[j] == 0xFFFF)
                SourceTextures[j] = DefaultTextures[j];
            else
                SourceTextures[j] = model.textures[srcMat.stringIdx[j]].GetSRV();
        }

        g_Device->CopyDescriptors(1, &TextureHandles, &DestCount,
            DestCount, SourceTextures, SourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        uint32_t SamplerDescriptorTable = 0;
        uint32_t addressModes = srcMat.addressModes;
        auto samplerMapLookup = s_SamplerPermutations.find(addressModes);
        if (samplerMapLookup == s_SamplerPermutations.end())
        {
            DescriptorHandle SamplerHandles = s_SamplerHeap.Alloc(kNumTextures);
            SamplerDescriptorTable = s_SamplerHeap.GetOffsetOfHandle(SamplerHandles);
            s_SamplerPermutations[addressModes] = SamplerDescriptorTable;

            D3D12_CPU_DESCRIPTOR_HANDLE SourceSamplers[kNumTextures];
            uint32_t modes = addressModes;
            for (uint32_t j = 0; j < kNumTextures; ++j)
            {
                SourceSamplers[j] = GetMaterialSampler(modes & 0xF);
                modes >>= 4;
            }
            g_Device->CopyDescriptors(1, &SamplerHandles, &DestCount,
                DestCount, SourceSamplers, SourceCounts, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        }
        else
        {
            SamplerDescriptorTable = samplerMapLookup->second;
        }

        ASSERT(SRVDescriptorTable >= kCommonTextureDescriptorCount &&
            SRVDescriptorTable + kNumTextures <= kTextureHeapCapacity &&
            SamplerDescriptorTable + kNumTextures <= kSamplerHeapCapacity,
            "Material descriptor offset out of bindless heap range.");

        tableOffsets[matIdx] = SRVDescriptorTable | (SamplerDescriptorTable << 16);

        const MaterialConstantData& src = initData.materialConstants[matIdx];
        GpuMaterial& dst = model.m_GpuMaterials[matIdx];
        std::memcpy(dst.baseColorFactor, src.baseColorFactor, sizeof(dst.baseColorFactor));
        std::memcpy(dst.emissiveFactor, src.emissiveFactor, sizeof(dst.emissiveFactor));
        dst.normalTextureScale = src.normalTextureScale;
        dst.metallicFactor = src.metallicFactor;
        dst.roughnessFactor = src.roughnessFactor;
        dst.flags = src.flags;
        dst.textureBase = SRVDescriptorTable - kCommonTextureDescriptorCount;
        dst.samplerBase = SamplerDescriptorTable;
        dst.reserved[0] = 0;
        dst.reserved[1] = 0;
        dst.reserved[2] = 0;
    }

    model.ForEachMesh([&](Mesh& mesh)
    {
        const uint32_t offsetPair = tableOffsets[mesh.materialCBV];
        mesh.srvTable = offsetPair & 0xFFFF;
        mesh.samplerTable = offsetPair >> 16;
        mesh.pso = GetPSO(mesh.psoFlags);
    });

    return true;
}

void Renderer::FillNodeConstants(const ModelInstance& instance, MeshConstants* dst)
{
    const Model* model = instance.GetModel();
    if (model == nullptr || model->m_NumNodes == 0)
        return;

    const AffineTransform* nodeWorlds = instance.GetNodeWorldTransforms();
    ASSERT(nodeWorlds != nullptr && dst != nullptr);

    const uint32_t numNodes = model->m_NumNodes;
    for (uint32_t i = 0; i < numNodes; ++i)
    {
        const Matrix4 world(nodeWorlds[i]);
        dst[i].World = world;
        dst[i].WorldIT = InverseTranspose(world.Get3x3());
    }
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

void Renderer::InitializeInstanceBuffers(const ModelInstance& instance)
{
    static_assert((_alignof(MeshConstants) & 255) == 0, "CBVs need 256 byte alignment");

    const Model* model = instance.GetModel();
    if (model == nullptr || model->m_NumNodes == 0)
        return;

    auto& buffers = instance.GetGpuTransformBuffers();
    const size_t requiredBytes = static_cast<size_t>(model->m_NumNodes) * sizeof(MeshConstants);
    if (buffers.meshConstantsGPU.GetResource() != nullptr &&
        buffers.meshConstantsCPU.GetBufferSize() == requiredBytes)
    {
        return;
    }

    buffers.meshConstantsCPU.Create(L"Mesh Constant Upload Buffer", requiredBytes);
    buffers.meshConstantsGPU.Create(L"Mesh Constant GPU Buffer", model->m_NumNodes, sizeof(MeshConstants));
}

void Renderer::UploadModelInstance(GraphicsContext& gfxContext, const ModelInstance& instance)
{
    const Model* model = instance.GetModel();
    if (model == nullptr || model->m_NumNodes == 0)
        return;

    auto& buffers = instance.GetGpuTransformBuffers();
    ASSERT(buffers.meshConstantsGPU.GetResource() != nullptr,
        "ModelInstance GPU transform buffers must be initialized before upload.");
    if (buffers.meshConstantsGPU.GetResource() == nullptr)
        return;

    MeshConstants* cb = reinterpret_cast<MeshConstants*>(buffers.meshConstantsCPU.Map());
    FillNodeConstants(instance, cb);
    buffers.meshConstantsCPU.Unmap();

    gfxContext.TransitionResource(buffers.meshConstantsGPU, D3D12_RESOURCE_STATE_COPY_DEST, true);
    gfxContext.GetCommandList()->CopyBufferRegion(
        buffers.meshConstantsGPU.GetResource(), 0,
        buffers.meshConstantsCPU.GetResource(), 0,
        buffers.meshConstantsCPU.GetBufferSize());
    gfxContext.TransitionResource(buffers.meshConstantsGPU, D3D12_RESOURCE_STATE_GENERIC_READ);
}

bool Renderer::IntersectMeshSphere(
    const float localBounds[4],
    const AffineTransform& nodeWorld,
    const AffineTransform& viewMat,
    const Frustum& viewFrustum,
    float* outDistance)
{
    Scalar scaleXSqr = LengthSquare((Vector3)nodeWorld.GetX());
    Scalar scaleYSqr = LengthSquare((Vector3)nodeWorld.GetY());
    Scalar scaleZSqr = LengthSquare((Vector3)nodeWorld.GetZ());
    Scalar sphereScale = Sqrt(Max(Max(scaleXSqr, scaleYSqr), scaleZSqr));

    BoundingSphere sphereLS(reinterpret_cast<const XMFLOAT4*>(localBounds));
    BoundingSphere sphereWS(nodeWorld * sphereLS.GetCenter(), sphereScale * sphereLS.GetRadius());
    BoundingSphere sphereVS(viewMat * sphereWS.GetCenter(), sphereWS.GetRadius());

    if (!viewFrustum.IntersectSphere(sphereVS))
        return false;

    if (outDistance != nullptr)
        *outDistance = -sphereVS.GetCenter().GetZ() - sphereVS.GetRadius();
    return true;
}

void Renderer::SubmitMesh(
    MeshSorter& sorter,
    const Model& model,
    const Mesh& mesh,
    D3D12_GPU_VIRTUAL_ADDRESS instanceMeshConstantsBase,
    const AffineTransform* nodeWorlds,
    const Joint* skeleton)
{
    ASSERT(nodeWorlds != nullptr);
    const Frustum& frustum = sorter.GetViewFrustum();
    const AffineTransform& viewMat = (const AffineTransform&)sorter.GetViewMatrix();

    float distance = 0.0f;
    if (IntersectMeshSphere(mesh.bounds, nodeWorlds[mesh.meshCBV], viewMat, frustum, &distance))
    {
        sorter.AddMesh(
            mesh,
            distance,
            instanceMeshConstantsBase + sizeof(MeshConstants) * mesh.meshCBV,
            model.m_MaterialConstants.GetGpuVirtualAddress() + sizeof(MaterialConstants) * mesh.materialCBV,
            model.m_DataBuffer.GetGpuVirtualAddress(),
            skeleton);
    }
}

void Renderer::SubmitModel(
    MeshSorter& sorter,
    const Model& model,
    const GpuBuffer& meshConstants,
    const AffineTransform sphereTransforms[],
    const Joint* skeleton)
{
    if (model.m_NumMeshes == 0 || sphereTransforms == nullptr)
        return;

    const D3D12_GPU_VIRTUAL_ADDRESS meshConstantsBase = meshConstants.GetGpuVirtualAddress();

    model.ForEachMesh([&](const Mesh& mesh)
    {
        SubmitMesh(sorter, model, mesh, meshConstantsBase, sphereTransforms, skeleton);
    });
}

void Renderer::SubmitModelInstance(MeshSorter& sorter, const ModelInstance& instance)
{
    if (instance.IsNull())
        return;

    SubmitModel(
        sorter,
        *instance.GetModel(),
        instance.GetMeshConstantsBuffer(),
        instance.GetNodeWorldTransforms(),
        instance.GetSkeleton());
}

uint8_t Renderer::GetPSO(uint16_t psoFlags)
{
    using namespace PSOFlags;

    GraphicsPSO ColorPSO = m_DefaultPSO;

    uint16_t Requirements = kHasPosition | kHasNormal;
    ASSERT((psoFlags & Requirements) == Requirements);

    std::vector<D3D12_INPUT_ELEMENT_DESC> vertexLayout;
    if (psoFlags & kHasPosition)
        vertexLayout.push_back({"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, D3D12_APPEND_ALIGNED_ELEMENT});
    if (psoFlags & kHasNormal)
        vertexLayout.push_back({"NORMAL",   0, DXGI_FORMAT_R10G10B10A2_UNORM,  0, D3D12_APPEND_ALIGNED_ELEMENT});
    if (psoFlags & kHasTangent)
        vertexLayout.push_back({"TANGENT",  0, DXGI_FORMAT_R10G10B10A2_UNORM,  0, D3D12_APPEND_ALIGNED_ELEMENT});
    if (psoFlags & kHasUV0)
        vertexLayout.push_back({"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT,       0, D3D12_APPEND_ALIGNED_ELEMENT});
    else
        vertexLayout.push_back({"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT,       1, D3D12_APPEND_ALIGNED_ELEMENT});
    if (psoFlags & kHasUV1)
        vertexLayout.push_back({"TEXCOORD", 1, DXGI_FORMAT_R16G16_FLOAT,       0, D3D12_APPEND_ALIGNED_ELEMENT});
    if (psoFlags & kHasSkin)
    {
        vertexLayout.push_back({ "BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
        vertexLayout.push_back({ "BLENDWEIGHT", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
    }

    ColorPSO.SetInputLayout((uint32_t)vertexLayout.size(), vertexLayout.data());

    if (psoFlags & kHasSkin)
    {
        if (psoFlags & kHasTangent)
        {
            if (psoFlags & kHasUV1)
            {
                ColorPSO.SetVertexShader(g_pDefaultSkinVS, sizeof(g_pDefaultSkinVS));
                ColorPSO.SetPixelShader(g_pDefaultPS, sizeof(g_pDefaultPS));
            }
            else
            {
                ColorPSO.SetVertexShader(g_pDefaultNoUV1SkinVS, sizeof(g_pDefaultNoUV1SkinVS));
                ColorPSO.SetPixelShader(g_pDefaultNoUV1PS, sizeof(g_pDefaultNoUV1PS));
            }
        }
        else
        {
            if (psoFlags & kHasUV1)
            {
                ColorPSO.SetVertexShader(g_pDefaultNoTangentSkinVS, sizeof(g_pDefaultNoTangentSkinVS));
                ColorPSO.SetPixelShader(g_pDefaultNoTangentPS, sizeof(g_pDefaultNoTangentPS));
            }
            else
            {
                ColorPSO.SetVertexShader(g_pDefaultNoTangentNoUV1SkinVS, sizeof(g_pDefaultNoTangentNoUV1SkinVS));
                ColorPSO.SetPixelShader(g_pDefaultNoTangentNoUV1PS, sizeof(g_pDefaultNoTangentNoUV1PS));
            }
        }
    }
    else
    {
        if (psoFlags & kHasTangent)
        {
            if (psoFlags & kHasUV1)
            {
                ColorPSO.SetVertexShader(g_pDefaultVS, sizeof(g_pDefaultVS));
                ColorPSO.SetPixelShader(g_pDefaultPS, sizeof(g_pDefaultPS));
            }
            else
            {
                ColorPSO.SetVertexShader(g_pDefaultNoUV1VS, sizeof(g_pDefaultNoUV1VS));
                ColorPSO.SetPixelShader(g_pDefaultNoUV1PS, sizeof(g_pDefaultNoUV1PS));
            }
        }
        else
        {
            if (psoFlags & kHasUV1)
            {
                ColorPSO.SetVertexShader(g_pDefaultNoTangentVS, sizeof(g_pDefaultNoTangentVS));
                ColorPSO.SetPixelShader(g_pDefaultNoTangentPS, sizeof(g_pDefaultNoTangentPS));
            }
            else
            {
                ColorPSO.SetVertexShader(g_pDefaultNoTangentNoUV1VS, sizeof(g_pDefaultNoTangentNoUV1VS));
                ColorPSO.SetPixelShader(g_pDefaultNoTangentNoUV1PS, sizeof(g_pDefaultNoTangentNoUV1PS));
            }
        }
    }

    if (psoFlags & kAlphaBlend)
    {
        ColorPSO.SetBlendState(BlendPreMultiplied);
        ColorPSO.SetDepthStencilState(DepthStateReadOnly);
    }
    if (psoFlags & kTwoSided)
    {
        ColorPSO.SetRasterizerState(RasterizerTwoSided);
    }
    ColorPSO.Finalize();

    // Look for an existing PSO
    for (uint32_t i = 0; i < sm_PSOs.size(); ++i)
    {
        if (ColorPSO.GetPipelineStateObject() == sm_PSOs[i].GetPipelineStateObject())
        {
            return (uint8_t)i;
        }
    }

    // If not found, keep the new one, and return its index
    sm_PSOs.push_back(ColorPSO);

    // The returned PSO index has read-write depth.  The index+1 tests for equal depth.
    ColorPSO.SetDepthStencilState(DepthStateTestEqual);
    ColorPSO.Finalize();
#ifdef DEBUG
    for (uint32_t i = 0; i < sm_PSOs.size(); ++i)
        ASSERT(ColorPSO.GetPipelineStateObject() != sm_PSOs[i].GetPipelineStateObject());
#endif
    sm_PSOs.push_back(ColorPSO);

    ASSERT(sm_PSOs.size() <= 256, "Ran out of room for unique PSOs");

    return (uint8_t)sm_PSOs.size() - 2;
}

void Renderer::DrawSkybox( GraphicsContext& gfxContext, const Camera& Camera, const D3D12_VIEWPORT& viewport, const D3D12_RECT& scissor )
{
    ScopedTimer _prof(L"Draw Skybox", gfxContext);

    __declspec(align(16)) struct SkyboxVSCB
    {
        Matrix4 ProjInverse;
        Matrix3 ViewInverse;
    } skyVSCB;
    skyVSCB.ProjInverse = Invert(Camera.GetProjMatrix());
    skyVSCB.ViewInverse = Invert(Camera.GetViewMatrix()).Get3x3();

    __declspec(align(16)) struct SkyboxPSCB
    {
        float TextureLevel;
    } skyPSCB;
    skyPSCB.TextureLevel = s_SpecularIBLBias;

    gfxContext.SetRootSignature(m_RootSig);
    gfxContext.SetPipelineState(m_SkyboxPSO);

    gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_READ);
    gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
    gfxContext.SetRenderTarget(g_SceneColorBuffer.GetRTV(), g_SceneDepthBuffer.GetDSV_DepthReadOnly());
    gfxContext.SetViewportAndScissor(viewport, scissor);

    gfxContext.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, s_TextureHeap.GetHeapPointer());
    gfxContext.SetDynamicConstantBufferView(kMeshConstants, sizeof(SkyboxVSCB), &skyVSCB);
    gfxContext.SetDynamicConstantBufferView(kMaterialConstants, sizeof(SkyboxPSCB), &skyPSCB);
    gfxContext.SetDescriptorTable(kCommonSRVs, m_CommonTextures);
    gfxContext.Draw(3);
}

void MeshSorter::AddMesh( const Mesh& mesh, float distance,
    D3D12_GPU_VIRTUAL_ADDRESS meshCBV,
    D3D12_GPU_VIRTUAL_ADDRESS materialCBV,
    D3D12_GPU_VIRTUAL_ADDRESS bufferPtr,
    const Joint* skeleton)
{
    ASSERT(m_SortObjects.size() <= 0xFFFF, "MeshSorter 16-bit SortKey.objectIdx capacity (65536) exceeded");

    SortKey key;
    key.value = m_SortObjects.size();

    bool alphaBlend = (mesh.psoFlags & PSOFlags::kAlphaBlend) == PSOFlags::kAlphaBlend;
    bool alphaTest = (mesh.psoFlags & PSOFlags::kAlphaTest) == PSOFlags::kAlphaTest;

    union float_or_int { float f; uint32_t u; } dist;
    dist.f = Max(distance, 0.0f);

	if (m_BatchType == kShadows)
	{
		if (alphaBlend)
			return;

		key.passID = kZPass;
		key.psoIdx = SelectDepthSourcePSO(mesh.psoFlags, true);
        key.key = dist.u;
		m_SortKeys.push_back(key.value);
		m_PassCounts[kZPass]++;
	}
    else if (alphaBlend)
    {
        key.passID = kTransparent;
        key.psoIdx = SelectColorSourcePSO(mesh, SeparateZPass);
        key.key = ~dist.u;
        m_SortKeys.push_back(key.value);
        m_PassCounts[kTransparent]++;
    }
    else if (SeparateZPass || alphaTest)
    {
        key.passID = kZPass;
        key.psoIdx = SelectDepthSourcePSO(mesh.psoFlags, false);
        key.key = dist.u;
        m_SortKeys.push_back(key.value);
        m_PassCounts[kZPass]++;

        key.passID = kOpaque;
        key.psoIdx = SelectColorSourcePSO(mesh, true);
        key.key = dist.u;
        m_SortKeys.push_back(key.value);
        m_PassCounts[kOpaque]++;
    }
    else
    {
        key.passID = kOpaque;
        key.psoIdx = SelectColorSourcePSO(mesh, false);
        key.key = dist.u;
        m_SortKeys.push_back(key.value);
        m_PassCounts[kOpaque]++;
    }

    SortObject object = { &mesh, skeleton, meshCBV, materialCBV, bufferPtr };
    m_SortObjects.push_back(object);
}

void MeshSorter::Sort()
{
    struct { bool operator()(uint64_t a, uint64_t b) const { return a < b; } } Cmp;
    std::sort(m_SortKeys.begin(), m_SortKeys.end(), Cmp);
}

void MeshSorter::RenderPreparedMeshes(
    DrawPass pass,
    GraphicsContext& context,
    const GlobalConstants& globals)
{
	ASSERT(m_DSV != nullptr);

    bool hasAnyDraws = false;
    for (DrawPass p = m_CurrentPass; p <= pass; p = (DrawPass)(p + 1))
    {
        if (m_PassCounts[p] > 0)
        {
            hasAnyDraws = true;
            break;
        }
    }
    if (!hasAnyDraws)
    {
        if (m_CurrentPass <= pass)
            m_CurrentPass = (DrawPass)(pass + 1);
        return;
    }

    Renderer::UpdateGlobalDescriptors();

    context.SetRootSignature(m_RootSig);
    context.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, s_TextureHeap.GetHeapPointer());
    context.SetDescriptorHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, s_SamplerHeap.GetHeapPointer());

    // Set common textures
    context.SetDescriptorTable(kCommonSRVs, m_CommonTextures);

    // Set common shader constants on a view-local copy so camera fields never leak across views.
    GlobalConstants viewGlobals = globals;
    Renderer::FillViewConstants(viewGlobals, *m_Camera);
	context.SetDynamicConstantBufferView(kCommonCBV, sizeof(GlobalConstants), &viewGlobals);

	if (m_BatchType == kDefault)
	{
		for (uint32_t i = 0; i < m_NumRTVs; ++i)
		{
			ASSERT(m_RTV[i] != nullptr);
			ASSERT(m_DSV->GetWidth() == m_RTV[i]->GetWidth());
			ASSERT(m_DSV->GetHeight() == m_RTV[i]->GetHeight());
		}

		if (m_Viewport.Width == 0)
		{
			m_Viewport.TopLeftX = 0.0f;
			m_Viewport.TopLeftY = 0.0f;
			m_Viewport.Width = (float)m_DSV->GetWidth();
			m_Viewport.Height = (float)m_DSV->GetHeight();
			m_Viewport.MaxDepth = 1.0f;
			m_Viewport.MinDepth = 0.0f;

			m_Scissor.left = 0;
			m_Scissor.right = m_DSV->GetWidth();
			m_Scissor.top = 0;
			m_Scissor.bottom = m_DSV->GetWidth();
		}
	}

    for ( ; m_CurrentPass <= pass; m_CurrentPass = (DrawPass)(m_CurrentPass + 1))
    {
        const uint32_t passCount = m_PassCounts[m_CurrentPass];
        if (passCount == 0)
            continue;

		if (m_BatchType == kDefault)
		{
			switch (m_CurrentPass)
			{
			case kZPass:
				context.TransitionResource(*m_DSV, D3D12_RESOURCE_STATE_DEPTH_WRITE);
				context.SetDepthStencilTarget(m_DSV->GetDSV());
				break;
			case kOpaque:
				if (SeparateZPass)
				{
					context.TransitionResource(*m_DSV, D3D12_RESOURCE_STATE_DEPTH_READ);
					context.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET);
					context.SetRenderTarget(g_SceneColorBuffer.GetRTV(), m_DSV->GetDSV_DepthReadOnly());
				}
				else
				{
					context.TransitionResource(*m_DSV, D3D12_RESOURCE_STATE_DEPTH_WRITE);
					context.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET);
					context.SetRenderTarget(g_SceneColorBuffer.GetRTV(), m_DSV->GetDSV());
				}
				break;
			case kTransparent:
				context.TransitionResource(*m_DSV, D3D12_RESOURCE_STATE_DEPTH_READ);
				context.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET);
				context.SetRenderTarget(g_SceneColorBuffer.GetRTV(), m_DSV->GetDSV_DepthReadOnly());
				break;
			}
		}

        if (m_BatchType != kShadows || m_Viewport.Width > 0.0f)
            context.SetViewportAndScissor(m_Viewport, m_Scissor);
        context.FlushResourceBarriers();

        const uint32_t lastDraw = m_CurrentDraw + passCount;

        while (m_CurrentDraw < lastDraw)
        {
            SortKey key;
            key.value = m_SortKeys[m_CurrentDraw];
            const SortObject& object = m_SortObjects[key.objectIdx];
            const Mesh& mesh = *object.mesh;

            context.SetConstantBuffer(kMeshConstants, object.meshCBV);
            context.SetConstantBuffer(kMaterialConstants, object.materialCBV);
            context.SetDescriptorTable(kMaterialSRVs, s_TextureHeap[mesh.srvTable]);
            context.SetDescriptorTable(kMaterialSamplers, s_SamplerHeap[mesh.samplerTable]);
            if (mesh.numJoints > 0)
            {
                ASSERT(object.skeleton != nullptr, "Unspecified joint matrix array");
                context.SetDynamicSRV(kSkinMatrices, sizeof(Joint) * mesh.numJoints, object.skeleton + mesh.startJoint);
            }
            context.SetPipelineState(sm_PSOs[key.psoIdx]);

            if (m_CurrentPass == kZPass)
            {
                context.SetVertexBuffer(0, {object.bufferPtr + mesh.vbDepthOffset, mesh.vbDepthSize, mesh.GetDepthVertexStride()});
            }
            else
            {
                context.SetVertexBuffer(0, {object.bufferPtr + mesh.vbOffset, mesh.vbSize, mesh.vbStride});
            }

            context.SetIndexBuffer({object.bufferPtr + mesh.ibOffset, mesh.ibSize, (DXGI_FORMAT)mesh.ibFormat});

            for (uint32_t i = 0; i < mesh.numDraws; ++i)
                context.DrawIndexed(mesh.draw[i].primCount, mesh.draw[i].startIndex, mesh.draw[i].baseVertex);

            ++m_CurrentDraw;
        }
    }
}

void MeshSorter::RenderMeshes(
    DrawPass pass,
    GraphicsContext& context,
    GlobalConstants& globals)
{
    ASSERT(m_DSV != nullptr);

    if (m_BatchType == kShadows)
    {
        Renderer::BeginShadow(context, *m_DSV, m_Viewport, m_Scissor);
        RenderPreparedMeshes(pass, context, globals);
        Renderer::EndShadow(context, *m_DSV);
    }
    else
    {
        RenderPreparedMeshes(pass, context, globals);
    }
}
