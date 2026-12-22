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

class StructuredBuffer;
class ByteAddressBuffer;
struct D3D12_VIEWPORT;
namespace Math { class Camera; }
class GraphicsContext;
class Scene;

namespace Lighting
{
    constexpr uint32_t MaxLights = 128;
    extern StructuredBuffer m_LightBuffer;
    extern ByteAddressBuffer m_LightGrid;

    uint32_t GetTileDim();
    uint32_t TileCountX(uint32_t width);
    bool ResizeLightGrid();
    bool FillLightGrid(GraphicsContext& context, const Math::Camera& camera,
        const D3D12_VIEWPORT& viewport, uint32_t pointLightCount);

    void InitializeResources(void);
    uint32_t UploadPointLights(GraphicsContext& context, const Scene& scene);
    void Shutdown(void);
}
