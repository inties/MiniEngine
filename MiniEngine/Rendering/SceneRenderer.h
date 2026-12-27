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
    void LogModeStateIfChanged(GeometryPipeline geometry, DrawingMode mode, const FrameOptions& options,
        const std::wstring& reason);

    D3D12_VIEWPORT m_MainViewport = {};
    D3D12_RECT m_MainScissor = {};
    ShadowCamera m_SunShadowCamera;
    RenderScene m_Data;
    IndexedGeometryResources m_Indexed;
    MeshletGeometryResources m_Meshlets;
    struct Backend
    {
        CpuRenderer cpu;
        GpuDrivenRenderer gpu;
        bool directReady = false, indirectReady = false;
        std::wstring directReason, indirectReason;
    };
    Backend m_Backends[2];
    std::vector<uint32_t> m_DirectOnly;
    GeometryPipeline m_LastRequestedGeometry = GeometryPipeline::Indexed;
    GeometryPipeline m_LastEffectiveGeometry = GeometryPipeline::Indexed;
    bool m_LastNeedColor = false, m_LastSeparateZ = false;

    Lighting::ClusterGrid m_LastGrid = {};
    bool m_LastLightingRequest = false;
    std::string m_LastLightingStatus;
    bool m_HasLoggedMode = false;
    DrawingMode m_LastRequestedMode = DrawingMode::CPU;
    DrawingMode m_LastEffectiveMode = DrawingMode::CPU;
    std::wstring m_LastFallbackReason;
};
