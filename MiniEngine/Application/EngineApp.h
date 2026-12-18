#pragma once

#include "GameCore.h"
#include "CameraController.h"
#include "Scene.h"
#include "SceneRenderer.h"
#ifndef RELEASE
#include "PerformancePanel.h"
#endif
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
#ifndef RELEASE
    void RenderUI(GraphicsContext& context) override;
#endif

private:
    void FailStartup(const std::wstring& message);

#ifndef RELEASE
    PerformancePanel m_Performance;
#endif
    Scene m_Scene;
    std::unique_ptr<CameraController> m_CameraController;
    SceneGM m_GM;
    SceneRenderer m_SceneRenderer;

    bool m_StartupFailed = false;
#ifndef RELEASE
    bool m_PerformanceInitialized = false;
#endif
    int m_ExitCode = 0;
};
