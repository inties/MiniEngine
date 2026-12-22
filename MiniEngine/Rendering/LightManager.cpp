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
// Author(s):  Alex Nankervis
//             James Stanard
//

#include "LightManager.h"
#include "CommandContext.h"
#include "BufferManager.h"
#include "Camera.h"
#include "PipelineState.h"
#include "RootSignature.h"
#include "CompiledShaders/FillLightGridCS_16.h"
#include "../Scene/Scene.h"

using namespace Graphics;

namespace Lighting
{
    struct GpuPointLight
    {
        float positionWS[3];
        float rangeSq;
        float intensityRGB[3];
        float padding;
    };

    static_assert(sizeof(GpuPointLight) == 32);
    static_assert(offsetof(GpuPointLight, positionWS) == 0);
    static_assert(offsetof(GpuPointLight, rangeSq) == 12);
    static_assert(offsetof(GpuPointLight, intensityRGB) == 16);
    static_assert(offsetof(GpuPointLight, padding) == 28);

    StructuredBuffer m_LightBuffer;
    ByteAddressBuffer m_LightGrid;

    static constexpr uint32_t TileDim = 16;
    static constexpr uint32_t WordsPerTile = 1 + MaxLights;
    static RootSignature m_FillLightRootSig;
    static ComputePSO m_FillLightGridCS(L"Fill Light Grid 16 CS");
}

void Lighting::InitializeResources(void)
{
    m_FillLightRootSig.Reset(3, 0);
    m_FillLightRootSig[0].InitAsConstantBuffer(0);
    m_FillLightRootSig[1].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 2);
    m_FillLightRootSig[2].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 0, 1);
    m_FillLightRootSig.Finalize(L"FillLightRS");
    m_FillLightGridCS.SetRootSignature(m_FillLightRootSig);
    m_FillLightGridCS.SetComputeShader(g_pFillLightGridCS_16, sizeof(g_pFillLightGridCS_16));
    m_FillLightGridCS.Finalize();

    ResizeLightGrid();
    m_LightBuffer.Create(L"Point Lights", MaxLights, sizeof(GpuPointLight));
}

uint32_t Lighting::UploadPointLights(GraphicsContext& context, const Scene& scene)
{
    const auto& lights = scene.GetPointLights();
    if (lights.empty())
        return 0;

    ScopedTimer timer(L"Upload Point Lights", context);
    const size_t bytes = lights.size() * sizeof(GpuPointLight);
    DynAlloc upload = context.ReserveUploadMemory(bytes);
    auto* packed = static_cast<GpuPointLight*>(upload.DataPtr);
    for (const ScenePointLight& light : lights)
    {
        const Math::Vector3 pos = scene.GetNode(light.nodeIndex).worldTransform.GetTranslation();
        const Math::Vector3 rgb = light.color * Math::Scalar(light.intensity);
        *packed++ = { { pos.GetX(), pos.GetY(), pos.GetZ() }, light.range * light.range,
            { rgb.GetX(), rgb.GetY(), rgb.GetZ() }, 0.0f };
    }
    context.CopyBufferRegion(m_LightBuffer, 0, upload.Buffer, upload.Offset, bytes);
    context.TransitionResource(m_LightBuffer, D3D12_RESOURCE_STATE_GENERIC_READ);
    return static_cast<uint32_t>(lights.size());
}

void Lighting::Shutdown(void)
{
    m_LightGrid.Destroy();
    m_LightBuffer.Destroy();
}

uint32_t Lighting::GetTileDim()
{
    return TileDim;
}

uint32_t Lighting::TileCountX(uint32_t width)
{
    return Math::DivideByMultiple(width, TileDim);
}

bool Lighting::ResizeLightGrid()
{
    const uint32_t columns = TileCountX(g_SceneColorBuffer.GetWidth());
    const uint32_t rows = Math::DivideByMultiple(g_SceneColorBuffer.GetHeight(), TileDim);
    const uint64_t words = uint64_t(columns) * rows * WordsPerTile;
    if (words == 0 || words > (1ull << D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP) ||
        (m_LightGrid.GetResource() && m_LightGrid.GetElementCount() == words))
        return false;

    m_LightGrid.Create(L"Light Grid", static_cast<uint32_t>(words), sizeof(uint32_t));
    return true;
}

bool Lighting::FillLightGrid(GraphicsContext& gfxContext, const Math::Camera& camera,
    const D3D12_VIEWPORT& viewport, uint32_t pointLightCount)
{
    const uint32_t width = g_SceneDepthBuffer.GetWidth();
    const uint32_t height = g_SceneDepthBuffer.GetHeight();
    const uint32_t columns = TileCountX(width);
    const uint32_t rows = Math::DivideByMultiple(height, TileDim);
    if (pointLightCount == 0 || pointLightCount > MaxLights || !width || !height ||
        width != viewport.Width || height != viewport.Height ||
        width != g_SceneColorBuffer.GetWidth() || height != g_SceneColorBuffer.GetHeight() ||
        !m_LightGrid.GetResource() || uint64_t(columns) * rows * WordsPerTile > m_LightGrid.GetElementCount())
        return false;

    ScopedTimer timer(L"FillLightGrid", gfxContext);
    const Math::Matrix4& projection = camera.GetProjMatrix();
    struct GridConstants
    {
        uint32_t width, height, tileCountX, pointLightCount;
        float viewportOrigin[2], projectionScale[2];
        float q1, q2, padding[2];
        Math::Matrix4 view;
    } constants = {
        width, height, columns, pointLightCount,
        { viewport.TopLeftX, viewport.TopLeftY }, { projection.GetX().GetX(), projection.GetY().GetY() },
        projection.GetZ().GetZ(), projection.GetW().GetZ(), {}, camera.GetViewMatrix()
    };
    static_assert(sizeof(GridConstants) == 112 && offsetof(GridConstants, view) == 48);

    ComputeContext& context = gfxContext.GetComputeContext();
    context.SetRootSignature(m_FillLightRootSig);
    context.SetPipelineState(m_FillLightGridCS);
    context.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    context.TransitionResource(m_LightGrid, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    context.SetDynamicConstantBufferView(0, sizeof(constants), &constants);
    context.SetDynamicDescriptor(1, 0, m_LightBuffer.GetSRV());
    context.SetDynamicDescriptor(1, 1, g_SceneDepthBuffer.GetDepthSRV());
    context.SetDynamicDescriptor(2, 0, m_LightGrid.GetUAV());
    context.Dispatch(columns, rows, 1);
    context.TransitionResource(m_LightGrid, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, true);
    return true;
}
