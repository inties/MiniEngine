#pragma once

#include "../Core/ShadowCamera.h"
#include "../Core/TextureManager.h"

#include <cstdint>
#include <d3d12.h>
#include <string>

class Scene;

// Manages viewport/jitter, IBL environment binding, shadow camera, per-frame
// instance upload scheduling, and multi-view / multi-pass rendering over a Scene.
class SceneRenderer
{
public:
    SceneRenderer() = default;
    ~SceneRenderer();

    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    bool Initialize(const Scene& scene, std::wstring& errorOut);
    void Shutdown();

    void Render(const Scene& scene);

private:
    void LoadDefaultIBLTextures();
    void UpdateViewport();

    D3D12_VIEWPORT m_MainViewport = {};
    D3D12_RECT m_MainScissor = {};
    ShadowCamera m_SunShadowCamera;
    TextureRef m_ExplicitDiffuseIBL;
    TextureRef m_ExplicitSpecularIBL;

    float m_InitSunOrientation = -0.5f;
    float m_InitSunInclination = 0.75f;
    uint64_t m_SunIntensityEditSnapshot = 0;
};
