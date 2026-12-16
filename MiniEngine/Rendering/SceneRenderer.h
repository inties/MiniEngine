#pragma once

#include "../Core/ShadowCamera.h"
#include "../Core/VectorMath.h"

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

    Math::Vector3 m_LastSceneSunDirection = Math::Vector3(Math::kZero);
    float m_LastSceneSunIntensity = 0.0f;
};
