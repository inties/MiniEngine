#pragma once

#include "CpuRenderer.h"
#include "GpuDrivenRenderer.h"
#include "LightManager.h"
#include "RenderScene.h"
#include "../Core/ShadowCamera.h"

#include <d3d12.h>
#include <string>

class Scene;

// Manages viewport/jitter, IBL environment binding, shadow camera, per-frame
// unified transform upload scheduling, and multi-view / multi-pass rendering over a Scene.
class SceneRenderer
{
public:
    SceneRenderer() = default;
    ~SceneRenderer();

    SceneRenderer(const SceneRenderer&) = delete;
    SceneRenderer& operator=(const SceneRenderer&) = delete;

    bool Initialize(const Scene& scene, GeometryUploads uploads, std::wstring& errorOut);
    void Shutdown();
    static void ShutdownDeviceResources();

    void Render(const Scene& scene);

private:
    void LoadDefaultIBLTextures();
    void UpdateViewport();
    Lighting::ClusterGrid PrepareLighting(const Math::Camera& camera, bool needColor, GlobalConstants& globals);
    void LogModeStateIfChanged(DrawingMode requested, DrawingMode effective, const std::wstring& reason);

    D3D12_VIEWPORT m_MainViewport = {};
    D3D12_RECT m_MainScissor = {};
    ShadowCamera m_SunShadowCamera;
    RenderScene m_Data;
    IndexedGeometryResources m_Indexed;
    MeshletGeometryResources m_Meshlets;
    CpuRenderer m_CpuRenderer;
    std::vector<uint32_t> m_DirectOnly;
    bool m_GpuReady = false;
    std::wstring m_GpuUnavailableReason;
    GpuDrivenRenderer m_GpuDrivenRenderer;

    Lighting::ClusterGrid m_LastGrid = {};
    bool m_LastLightingRequest = false;
    std::string m_LastLightingStatus;
    bool m_HasLoggedMode = false;
    DrawingMode m_LastRequestedMode = DrawingMode::CPU;
    DrawingMode m_LastEffectiveMode = DrawingMode::CPU;
    std::wstring m_LastFallbackReason;
};
