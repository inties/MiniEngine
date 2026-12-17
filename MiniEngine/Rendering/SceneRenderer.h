#pragma once

#include "../Core/GpuBuffer.h"
#include "../Core/ShadowCamera.h"

#include <cstdint>
#include <d3d12.h>
#include <string>
#include <vector>

class Scene;
namespace Renderer { class MeshSorter; }

enum class DrawingMode : uint32_t
{
    CPU = 0,
    IndirectAll = 1,
    GpuCull = 2
};

struct SceneTransforms
{
    ByteAddressBuffer gpuBuffer;
    std::vector<uint32_t> transformBase; // First node transform index per Scene instance
    uint32_t totalNodeCount = 0;

    void Destroy()
    {
        gpuBuffer.Destroy();
        transformBase.clear();
        totalNodeCount = 0;
    }
};

// Manages viewport/jitter, IBL environment binding, shadow camera, per-frame
// unified transform upload scheduling, and multi-view / multi-pass rendering over a Scene.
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
    void SubmitAllInstancesCpu(Renderer::MeshSorter& sorter, const Scene& scene) const;
    void LogModeStateIfChanged(DrawingMode requested, DrawingMode effective, const std::wstring& reason);

    D3D12_VIEWPORT m_MainViewport = {};
    D3D12_RECT m_MainScissor = {};
    ShadowCamera m_SunShadowCamera;
    SceneTransforms m_SceneTransforms;

    bool m_HasLoggedMode = false;
    DrawingMode m_LastRequestedMode = DrawingMode::CPU;
    DrawingMode m_LastEffectiveMode = DrawingMode::CPU;
    std::wstring m_LastFallbackReason;
};
