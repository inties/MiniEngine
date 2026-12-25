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

#pragma once

#include <cstdint>
#include <string>

class StructuredBuffer;
class ByteAddressBuffer;
struct D3D12_VIEWPORT;
namespace Math { class Camera; }
class GraphicsContext;
class Scene;

namespace Lighting
{
    struct ClusterGrid
    {
        static constexpr uint32_t tileSize = 128, slices = 64;
        uint32_t nx, ny, indexCapacity;
        float nearZ, farZ, logStep, invLogStep;
    };

    extern StructuredBuffer m_LightBuffer;
    extern ByteAddressBuffer m_LightGrid;
    extern ByteAddressBuffer m_LightIndices;

    void InitializeResources();
    bool PreparePointLights(size_t count, std::wstring& errorOut);
    uint32_t UploadPointLights(GraphicsContext& context, const Scene& scene);
    const char* PrepareGrid(ClusterGrid& grid, const Math::Camera& camera, uint32_t pointLightCount);
    void FillLightGrid(GraphicsContext& context, const Math::Camera& camera,
        const D3D12_VIEWPORT& viewport, uint32_t pointLightCount, const ClusterGrid& grid);
    void Shutdown();
}
