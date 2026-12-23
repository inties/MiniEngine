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
#include "CommandListManager.h"
#include "GraphicsCore.h"
#include <algorithm>
#include <cmath>
#include "Camera.h"
#include "PipelineState.h"
#include "RootSignature.h"
#include "CompiledShaders/FillLightGridCS_32.h"
#include "CompiledShaders/FillLightGridCS_64.h"
#include "CompiledShaders/FillLightGridCS_128.h"
#include "CompiledShaders/FillLightGridCS_256.h"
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

    ByteAddressBuffer m_LightIndices;
    static ByteAddressBuffer m_Cursor;
    static constexpr uint64_t MaxElements = 1ull << D3D12_REQ_BUFFER_RESOURCE_TEXEL_COUNT_2_TO_EXP;
    static constexpr uint32_t LocalCapacity = 256;
    static RootSignature m_FillLightRootSig;
    static ComputePSO m_FillLightGridCS[] = {
        L"Fill Light Grid 32 CS", L"Fill Light Grid 64 CS", L"Fill Light Grid 128 CS", L"Fill Light Grid 256 CS"
    };
}

void Lighting::InitializeResources()
{
    m_FillLightRootSig.Reset(3, 0);
    m_FillLightRootSig[0].InitAsConstantBuffer(0);
    m_FillLightRootSig[1].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, 1);
    m_FillLightRootSig[2].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 0, 3);
    m_FillLightRootSig.Finalize(L"FillLightRS");

    const D3D12_SHADER_BYTECODE shaders[] = {
        { g_pFillLightGridCS_32, sizeof(g_pFillLightGridCS_32) },
        { g_pFillLightGridCS_64, sizeof(g_pFillLightGridCS_64) },
        { g_pFillLightGridCS_128, sizeof(g_pFillLightGridCS_128) },
        { g_pFillLightGridCS_256, sizeof(g_pFillLightGridCS_256) }
    };
    static_assert(_countof(shaders) == _countof(m_FillLightGridCS));
    for (uint32_t i = 0; i < _countof(shaders); ++i)
    {
        m_FillLightGridCS[i].SetRootSignature(m_FillLightRootSig);
        m_FillLightGridCS[i].SetComputeShader(shaders[i]);
        m_FillLightGridCS[i].Finalize();
    }

    m_LightBuffer.Create(L"Point Lights", 1, sizeof(GpuPointLight));
    m_LightGrid.Create(L"Cluster Headers", 1, 8);
    m_LightIndices.Create(L"Cluster Light Indices", 1, 4);
    m_Cursor.Create(L"Cluster Index Cursor", 1, 4);
}

bool Lighting::PreparePointLights(size_t count, std::wstring& errorOut)
{
    const uint64_t bytes = uint64_t(count) * sizeof(GpuPointLight);
    if (count > MaxElements || bytes > UINT32_MAX)
    {
        errorOut = L"Scene requires " + std::to_wstring(count) + L" point lights (" +
            std::to_wstring(bytes) + L" bytes), exceeding the 32-bit buffer size limit.";
        return false;
    }

    if (count > m_LightBuffer.GetElementCount())
    {
        g_CommandManager.IdleGPU();
        m_LightBuffer.Create(L"Point Lights", static_cast<uint32_t>(count), sizeof(GpuPointLight));
    }
    return true;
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

void Lighting::Shutdown()
{
    m_Cursor.Destroy();
    m_LightIndices.Destroy();
    m_LightGrid.Destroy();
    m_LightBuffer.Destroy();
}

const char* Lighting::PrepareGrid(ClusterGrid& grid, const Math::Camera& camera, uint32_t pointLightCount)
{
    const uint64_t width = g_SceneColorBuffer.GetWidth();
    const uint64_t height = g_SceneColorBuffer.GetHeight();
    const uint64_t nx = (width + grid.tileSize - 1) / grid.tileSize;
    const uint64_t ny = (height + grid.tileSize - 1) / grid.tileSize;
    constexpr uint32_t maxGroups = D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
    if (!nx || !ny || nx > maxGroups || ny > maxGroups || grid.slices > maxGroups)
        return "Forward (invalid cluster dispatch dimensions)";

    grid.nearZ = camera.GetNearClip();
    grid.farZ = camera.GetFarClip();
    if (!(grid.nearZ > 0 && grid.nearZ < grid.farZ && std::isfinite(grid.farZ)))
        return "Forward (invalid camera clip planes)";
    grid.logStep = std::log2(grid.farZ / grid.nearZ) / grid.slices;
    if (!(grid.logStep > 0 && std::isfinite(grid.logStep)))
        return "Forward (invalid cluster depth range)";
    grid.invLogStep = 1.0f / grid.logStep;

    const uint64_t clusters = nx * ny * grid.slices;
    const uint64_t capacity = clusters * std::min(pointLightCount, 32u);
    // Raw views count 32-bit words. The cursor also counts unsuccessful reservations.
    if (clusters * 2 > MaxElements || capacity > MaxElements ||
        clusters * 8 > UINT32_MAX || capacity * 4 > UINT32_MAX ||
        clusters * std::min(pointLightCount, LocalCapacity) > UINT32_MAX)
        return "Forward (cluster buffers or cursor exceed address limits)";

    grid.nx = static_cast<uint32_t>(nx);
    grid.ny = static_cast<uint32_t>(ny);
    grid.indexCapacity = static_cast<uint32_t>(capacity);
    if (clusters > m_LightGrid.GetElementCount() || capacity > m_LightIndices.GetElementCount())
    {
        g_CommandManager.IdleGPU();
        if (clusters > m_LightGrid.GetElementCount())
            m_LightGrid.Create(L"Cluster Headers", static_cast<uint32_t>(clusters), 8);
        if (capacity > m_LightIndices.GetElementCount())
            m_LightIndices.Create(L"Cluster Light Indices", grid.indexCapacity, 4);
    }
    return nullptr;
}

void Lighting::FillLightGrid(GraphicsContext& gfxContext, const Math::Camera& camera,
    const D3D12_VIEWPORT& viewport, uint32_t pointLightCount, const ClusterGrid& grid)
{
    ScopedTimer timer(L"FillLightGrid", gfxContext);
    const Math::Matrix4& projection = camera.GetProjMatrix();
    struct GridConstants
    {
        uint32_t width, height, tileCountX, tileCountY;
        uint32_t tileDim, sliceCount, lightCount, indexCapacity;
        float viewportOrigin[2], projectionScale[2];
        float nearZ, farZ, logStep, padding;
        Math::Matrix4 view;
    } constants = {
        uint32_t(viewport.Width), uint32_t(viewport.Height), grid.nx, grid.ny,
        grid.tileSize, grid.slices, pointLightCount, grid.indexCapacity,
        { viewport.TopLeftX, viewport.TopLeftY }, { projection.GetX().GetX(), projection.GetY().GetY() },
        grid.nearZ, grid.farZ, grid.logStep, 0, camera.GetViewMatrix()
    };
    static_assert(sizeof(GridConstants) == 128 && offsetof(GridConstants, view) == 64);

    ComputeContext& context = gfxContext.GetComputeContext();
    context.TransitionResource(m_Cursor, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    context.ClearUAV(m_Cursor);
    context.InsertUAVBarrier(m_Cursor);
    context.TransitionResource(m_LightGrid, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    context.TransitionResource(m_LightIndices, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    context.SetRootSignature(m_FillLightRootSig);
    context.SetPipelineState(m_FillLightGridCS[grid.threadVariant]);
    context.SetDynamicConstantBufferView(0, sizeof(constants), &constants);
    context.SetDynamicDescriptor(1, 0, m_LightBuffer.GetSRV());
    context.SetDynamicDescriptor(2, 0, m_LightGrid.GetUAV());
    context.SetDynamicDescriptor(2, 1, m_LightIndices.GetUAV());
    context.SetDynamicDescriptor(2, 2, m_Cursor.GetUAV());
    context.Dispatch(grid.nx, grid.ny, grid.slices);
    context.TransitionResource(m_LightGrid, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    context.TransitionResource(m_LightIndices, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, true);
}
