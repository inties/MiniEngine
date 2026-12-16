#pragma once

#include "GameCore.h"
#include "CameraController.h"
#include "Scene.h"
#include "SceneRenderer.h"
#include "PerformancePanel.h"
#include "GM/SceneGM.h"

#include <memory>
#include <string>

class EngineApp : public GameCore::IGameApp
{
public:
    EngineApp() = default;

    void Startup() override;
    void Cleanup() override;
    bool IsDone() override;
    int GetExitCode() const override { return m_ExitCode; }

    void Update(float deltaT) override;
    void RenderScene() override;
    void RenderUI(GraphicsContext& context) override;

private:
    void FailStartup(const std::wstring& message);

    PerformancePanel m_Performance;
    Scene m_Scene;
    std::unique_ptr<CameraController> m_CameraController;
    SceneGM m_GM;
    SceneRenderer m_SceneRenderer;

    bool m_StartupFailed = false;
    bool m_PerformanceInitialized = false;
    int m_ExitCode = 0;
};
