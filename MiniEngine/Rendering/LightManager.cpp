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
#include "../Scene/Scene.h"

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
}

void Lighting::InitializeResources(void)
{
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
    m_LightBuffer.Destroy();
}
