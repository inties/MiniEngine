#include "EngineApp.h"

#include "FXAA.h"
#include "GameInput.h"
#include "MotionBlur.h"
#include "ModelLoader.h"
#include "PostEffects.h"
#include "Renderer.h"
#include "SceneLoader.h"
#include "SSAO.h"
#include "TemporalEffects.h"
#include "Utility.h"

#include <cmath>
#include <cstdio>

using namespace GameCore;
using namespace Math;
using namespace Graphics;

namespace Graphics
{
    extern EnumVar DebugZoom;
}

namespace
{
    bool ParseVec3Arg(const std::wstring& text, Vector3& outVec)
    {
        float x = 0.0f, y = 0.0f, z = 0.0f;
        wchar_t trailing = L'\0';
        if (swscanf_s(text.c_str(), L" %f , %f , %f %lc", &x, &y, &z, &trailing, 1u) != 3)
            return false;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            return false;
        outVec = Vector3(x, y, z);
        return true;
    }
}

void EngineApp::FailStartup(const std::wstring& message)
{
    m_StartupFailed = true;
    m_ExitCode = EXIT_FAILURE;

    std::wstring line = L"[MiniEngine] Startup failed: " + message + L"\n";
    OutputDebugStringW(line.c_str());
    fwprintf(stderr, L"%ls", line.c_str());
    fflush(stderr);
}

void EngineApp::Startup()
{
    MotionBlur::Enable = true;
    TemporalEffects::EnableTAA = true;
    FXAA::Enable = false;
    PostEffects::EnableHDR = true;
    PostEffects::EnableAdaptation = true;
    SSAO::Enable = true;

    std::wstring scenePath;
    std::wstring modelPath;
    const bool hasSceneArg = CommandLineArgs::GetString(L"scene", scenePath);
    const bool hasModelArg = CommandLineArgs::GetString(L"model", modelPath);
    if (hasSceneArg && hasModelArg)
    {
        FailStartup(L"Conflicting startup arguments: -scene and -model cannot be used together.");
        return;
    }
    if (hasModelArg && modelPath.empty())
    {
        FailStartup(L"Invalid startup argument: -model path must not be empty.");
        return;
    }
    if (hasSceneArg && scenePath.empty())
    {
        FailStartup(L"Invalid startup argument: -scene path must not be empty.");
        return;
    }

    bool forceRebuild = false;
    uint32_t rebuildValue = 0;
    if (CommandLineArgs::GetInteger(L"rebuild", rebuildValue))
        forceRebuild = rebuildValue != 0;

    Vector3 eyeOverride(kZero);
    Vector3 targetOverride(kZero);
    std::wstring text;
    const bool hasEyeArg = CommandLineArgs::GetString(L"eye", text);
    if (hasEyeArg && !ParseVec3Arg(text, eyeOverride))
    {
        FailStartup(L"Invalid startup argument: -eye must be three finite numbers formatted as x,y,z.");
        return;
    }
    const bool hasTargetArg = CommandLineArgs::GetString(L"target", text);
    if (hasTargetArg && !ParseVec3Arg(text, targetOverride))
    {
        FailStartup(L"Invalid startup argument: -target must be three finite numbers formatted as x,y,z.");
        return;
    }
    if (hasEyeArg && hasTargetArg && float(LengthSquare(targetOverride - eyeOverride)) < 1e-12f)
    {
        FailStartup(L"Invalid startup arguments: -eye and -target must be distinct.");
        return;
    }

    Renderer::Initialize();

    // Configure ModelLoader once for this load session and delegate the full scene load.
    ModelLoader modelLoader(Renderer::InitializeModelResources, forceRebuild);
    std::wstring loadError;
    bool loaded = false;
    if (hasModelArg)
    {
        SceneDescription singleDesc = SceneLoader::MakeSingleModelDescription(modelPath);
        if (singleDesc.nodes.empty() || singleDesc.nodes[0].model.empty())
        {
            FailStartup(L"Invalid startup argument: -model path could not be converted to UTF-8.");
            return;
        }
        loaded = SceneLoader::BuildScene(singleDesc, L"", modelPath, modelLoader, m_Scene, loadError);
    }
    else
    {
        if (!hasSceneArg)
            scenePath = L"../../../../../../Assets/Scenes/Bistro.scene.json";
        loaded = SceneLoader::Load(scenePath, modelLoader, m_Scene, loadError);
    }

    if (!loaded)
    {
        FailStartup(loadError.empty() ? L"Could not load the requested scene." : loadError);
        return;
    }

    MotionBlur::Enable = false;

    Camera& activeCamera = m_Scene.GetActiveCamera();
    if (hasEyeArg || hasTargetArg)
    {
        const Vector3 eye = hasEyeArg ? eyeOverride : activeCamera.GetPosition();
        const Vector3 target = hasTargetArg ? targetOverride : m_Scene.GetInitialCameraTarget();
        if (float(LengthSquare(target - eye)) < 1e-12f)
        {
            FailStartup(L"Invalid startup camera override: final eye and target must be distinct.");
            return;
        }
        activeCamera.SetEyeAtUp(eye, target, Vector3(kYUnitVector));
        m_Scene.UpdateCameraFarClip();
        activeCamera.Update();
    }

    std::wstring rendererError;
    if (!m_SceneRenderer.Initialize(m_Scene, rendererError))
    {
        FailStartup(rendererError.empty() ? L"Could not initialize SceneRenderer." : rendererError);
        return;
    }

    auto controller = new FlyingFPSCamera(activeCamera, Vector3(kYUnitVector));
    float speed = 5.0f;
    CommandLineArgs::GetFloat(L"speed", speed);
    controller->SetMoveSpeed(Max(speed, 0.01f));
    m_CameraController.reset(controller);

    m_Performance.Initialize();
    m_PerformanceInitialized = true;

    if (!m_GM.Initialize(activeCamera))
        Utility::Printf("Could not start the local GM service.\n");
}

void EngineApp::Cleanup()
{
    m_GM.Shutdown();
    if (m_PerformanceInitialized)
    {
        m_Performance.Shutdown();
        m_PerformanceInitialized = false;
    }
    m_CameraController.reset();
    m_SceneRenderer.Shutdown();
    m_Scene.Clear();

    Renderer::Shutdown();
}

bool EngineApp::IsDone()
{
    return m_StartupFailed || IGameApp::IsDone();
}

void EngineApp::RenderUI(GraphicsContext& context)
{
    m_Performance.Render(context);
}

void EngineApp::Update(float deltaT)
{
    m_Performance.Update();
    ScopedTimer _prof(L"Update State");

    if (GameInput::IsFirstPressed(GameInput::kLShoulder))
        DebugZoom.Decrement();
    else if (GameInput::IsFirstPressed(GameInput::kRShoulder))
        DebugZoom.Increment();

    m_GM.Process();
    m_CameraController->ApplyInput(deltaT);
    m_Scene.Update(deltaT);
}

void EngineApp::RenderScene()
{
    m_SceneRenderer.Render(m_Scene);
}
