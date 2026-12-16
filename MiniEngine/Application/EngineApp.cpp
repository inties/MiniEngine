#include "EngineApp.h"

#include "GameInput.h"
#include "ModelLoader.h"
#include "Renderer.h"
#include "SceneLoader.h"
#include "TextRenderer.h"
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
    Scene* g_ActiveScene = nullptr;

    // Exposes a single underlying scene/renderer value to EngineTuning without storing a duplicate copy.
    class BoundFloatVar final : public EngineVar
    {
    public:
        using Getter = bool(*)(float&);
        using Setter = void(*)(float);

        BoundFloatVar(const std::string& path, float minValue, float maxValue, float stepSize,
            Getter getter, Setter setter)
            : EngineVar(path)
            , m_MinValue(minValue)
            , m_MaxValue(maxValue)
            , m_StepSize(stepSize)
            , m_Getter(getter)
            , m_Setter(setter)
        {}

        void Increment() override { Adjust(m_StepSize); EngineVar::Increment(); }
        void Decrement() override { Adjust(-m_StepSize); EngineVar::Decrement(); }

        void DisplayValue(TextContext& text) const override
        {
            float value = 0.0f;
            if (m_Getter(value))
                text.DrawFormattedString("%-11f", value);
            else
                text.DrawString("-");
        }

        std::string ToString() const override
        {
            float value = 0.0f;
            if (!m_Getter(value))
                return "";
            char buf[128];
            sprintf_s(buf, "%f", value);
            return buf;
        }

        void SetValue(FILE*, const std::string&) override {}

    private:
        void Adjust(float delta)
        {
            float value = 0.0f;
            if (!m_Getter(value))
                return;
            m_Setter(Clamp(value + delta, m_MinValue, m_MaxValue));
        }

        float m_MinValue;
        float m_MaxValue;
        float m_StepSize;
        Getter m_Getter;
        Setter m_Setter;
    };

    void GetSunAngles(const Vector3& direction, float& outOrientation, float& outInclination)
    {
        const Vector3 sunDir = Normalize(direction);
        const float sx = float(sunDir.GetX());
        const float sy = Clamp(float(sunDir.GetY()), -1.0f, 1.0f);
        const float sz = float(sunDir.GetZ());
        outInclination = asinf(sy) / XM_PIDIV2;
        outOrientation = (sx * sx + sz * sz > 1e-8f) ? atan2f(sz, sx) : 0.0f;
    }

    void SetSunAngles(SceneDirectionalLight& sun, float orientation, float inclination)
    {
        const float clampedInclination = Clamp(inclination, -0.99f, 0.99f);
        const float costheta = cosf(orientation);
        const float sintheta = sinf(orientation);
        const float cosphi = cosf(clampedInclination * XM_PIDIV2);
        const float sinphi = sinf(clampedInclination * XM_PIDIV2);
        sun.direction = Normalize(Vector3(costheta * cosphi, sinphi, sintheta * cosphi));
    }

    bool GetSunIntensity(float& out)
    {
        if (!g_ActiveScene)
            return false;
        out = g_ActiveScene->GetSunLight().intensity;
        return true;
    }

    void SetSunIntensity(float value)
    {
        if (g_ActiveScene)
            g_ActiveScene->GetSunLight().intensity = value;
    }

    bool GetSunOrientation(float& out)
    {
        if (!g_ActiveScene)
            return false;
        float unusedInclination = 0.0f;
        GetSunAngles(g_ActiveScene->GetSunLight().direction, out, unusedInclination);
        return true;
    }

    void SetSunOrientation(float value)
    {
        if (!g_ActiveScene)
            return;
        SceneDirectionalLight& sun = g_ActiveScene->GetSunLight();
        float unusedOrientation = 0.0f;
        float inclination = 0.0f;
        GetSunAngles(sun.direction, unusedOrientation, inclination);
        SetSunAngles(sun, value, inclination);
    }

    bool GetSunInclination(float& out)
    {
        if (!g_ActiveScene)
            return false;
        float unusedOrientation = 0.0f;
        GetSunAngles(g_ActiveScene->GetSunLight().direction, unusedOrientation, out);
        return true;
    }

    void SetSunInclination(float value)
    {
        if (!g_ActiveScene)
            return;
        SceneDirectionalLight& sun = g_ActiveScene->GetSunLight();
        float orientation = 0.0f;
        float unusedInclination = 0.0f;
        GetSunAngles(sun.direction, orientation, unusedInclination);
        SetSunAngles(sun, orientation, value);
    }

    bool GetIBLBias(float& out)
    {
        if (!g_ActiveScene)
            return false;
        out = Renderer::GetIBLBias();
        return true;
    }

    void SetIBLBias(float value)
    {
        if (g_ActiveScene)
            Renderer::SetIBLBias(value);
    }

    BoundFloatVar g_SunLightIntensity("Viewer/Lighting/Sun Light Intensity", 0.0f, 65536.0f, 0.25f, GetSunIntensity, SetSunIntensity);
    BoundFloatVar g_SunOrientation("Viewer/Lighting/Sun Orientation", -10.0f, 10.0f, 0.1f, GetSunOrientation, SetSunOrientation);
    BoundFloatVar g_SunInclination("Viewer/Lighting/Sun Inclination", -0.99f, 0.99f, 0.01f, GetSunInclination, SetSunInclination);
    BoundFloatVar g_IBLBias("Viewer/Lighting/Gloss Reduction", 0.0f, 10.0f, 1.0f, GetIBLBias, SetIBLBias);

    std::wstring GetSceneDirectory()
    {
        wchar_t exePath[MAX_PATH];
        const DWORD len = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring dir(exePath, len);
        dir.resize(dir.find_last_of(L'\\') + 1);
        return dir + L"Assets\\Scenes\\";
    }

    bool IsAbsolutePath(const std::wstring& path)
    {
        return path.size() >= 2 && (path[1] == L':' || (path[0] == L'\\' && path[1] == L'\\'));
    }

    // Returns the first *.scene.json in directory, or empty if none exists.
    std::wstring FindFirstScene(const std::wstring& directory)
    {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((directory + L"*.scene.json").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE)
            return L"";
        std::wstring name = fd.cFileName;
        FindClose(h);
        return directory + name;
    }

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

    std::wstring scenePath;
    const bool hasSceneArg = CommandLineArgs::GetString(L"scene", scenePath);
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

    // Scenes live in <exe>/Assets/Scenes. -scene may be absolute, or relative to that directory;
    // without -scene the first scene found there is used.
    const std::wstring sceneDirectory = GetSceneDirectory();
    if (!hasSceneArg)
    {
        scenePath = FindFirstScene(sceneDirectory);
        if (scenePath.empty())
        {
            FailStartup(L"No -scene given and no *.scene.json found in " + sceneDirectory);
            return;
        }
    }
    else if (!IsAbsolutePath(scenePath))
    {
        scenePath = sceneDirectory + scenePath;
    }

    Renderer::Initialize();

    // Configure ModelLoader once for this load session and delegate the full scene load.
    ModelLoader modelLoader(Renderer::InitializeModelResources, forceRebuild);
    std::wstring loadError;
    if (!SceneLoader::Load(scenePath, modelLoader, m_Scene, loadError))
    {
        FailStartup(loadError.empty() ? L"Could not load the requested scene." : loadError);
        return;
    }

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
    g_ActiveScene = &m_Scene;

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
    g_ActiveScene = nullptr;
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
