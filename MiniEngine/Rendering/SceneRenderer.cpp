#include "SceneRenderer.h"
#include "Renderer.h"

#include "../Core/BufferManager.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/DepthOfField.h"
#include "../Core/Display.h"
#include "../Core/EngineTuning.h"
#include "../Core/Math/Common.h"
#include "../Core/MotionBlur.h"
#include "../Core/ParticleEffectManager.h"
#include "../Core/SSAO.h"
#include "../Core/TemporalEffects.h"
#include "../Core/Utility.h"
#include "../Model/ConstantBuffers.h"
#include "../Scene/Scene.h"

#include <cmath>
#include <direct.h>
#include <utility>
#include <vector>

using namespace Math;
using namespace Graphics;
using Renderer::MeshSorter;

namespace
{
    uint64_t g_SunIntensityEditCount = 0;

    void OnSunLightIntensityAdjusted(EngineVar::ActionType)
    {
        ++g_SunIntensityEditCount;
    }

    ExpVar g_SunLightIntensity("Viewer/Lighting/Sun Light Intensity", 4.0f, 0.0f, 16.0f, 0.1f, OnSunLightIntensityAdjusted);
    NumVar g_SunOrientation("Viewer/Lighting/Sun Orientation", -0.5f, -100.0f, 100.0f, 0.1f);
    NumVar g_SunInclination("Viewer/Lighting/Sun Inclination", 0.75f, 0.0f, 1.0f, 0.01f);

    void ChangeIBLSet(EngineVar::ActionType);
    void ChangeIBLBias(EngineVar::ActionType);

    DynamicEnumVar g_IBLSet("Viewer/Lighting/Environment", ChangeIBLSet);
    std::vector<std::pair<TextureRef, TextureRef>> g_IBLTextures;
    NumVar g_IBLBias("Viewer/Lighting/Gloss Reduction", 2.0f, 0.0f, 10.0f, 1.0f, ChangeIBLBias);
    bool g_IBLMenuInitialized = false;

    void ChangeIBLSet(EngineVar::ActionType)
    {
        int setIdx = g_IBLSet - 1;
        if (setIdx < 0 || setIdx >= static_cast<int>(g_IBLTextures.size()))
        {
            Renderer::SetIBLTextures(nullptr, nullptr);
        }
        else
        {
            const auto& texturePair = g_IBLTextures[setIdx];
            Renderer::SetIBLTextures(texturePair.first, texturePair.second);
        }
    }

    void ChangeIBLBias(EngineVar::ActionType)
    {
        Renderer::SetIBLBias(g_IBLBias);
    }
}

SceneRenderer::~SceneRenderer()
{
    Shutdown();
}

void SceneRenderer::LoadDefaultIBLTextures()
{
    char CWD[256] = {};
    _getcwd(CWD, sizeof(CWD));

    Utility::Printf("Loading IBL environment maps\n");

    g_IBLTextures.clear();

    WIN32_FIND_DATA ffd;
    HANDLE hFind = FindFirstFile(L"Textures/*_diffuseIBL.dds", &ffd);

    if (!g_IBLMenuInitialized)
    {
        g_IBLSet.AddEnum(L"None");
        g_IBLMenuInitialized = true;
    }

    if (hFind != INVALID_HANDLE_VALUE) do
    {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;

        std::wstring diffuseFile = ffd.cFileName;
        std::wstring baseFile = diffuseFile;
        baseFile.resize(baseFile.rfind(L"_diffuseIBL.dds"));
        std::wstring specularFile = baseFile + L"_specularIBL.dds";

        TextureRef diffuseTex = TextureManager::LoadDDSFromFile(L"Textures/" + diffuseFile);
        if (diffuseTex.IsValid())
        {
            TextureRef specularTex = TextureManager::LoadDDSFromFile(L"Textures/" + specularFile);
            if (specularTex.IsValid())
            {
                g_IBLSet.AddEnum(baseFile);
                g_IBLTextures.push_back(std::make_pair(diffuseTex, specularTex));
            }
        }
    }
    while (FindNextFile(hFind, &ffd) != 0);

    if (hFind != INVALID_HANDLE_VALUE)
        FindClose(hFind);

    Utility::Printf("Found %u IBL environment map sets\n", g_IBLTextures.size());

    if (!g_IBLTextures.empty())
        g_IBLSet.Increment();
}

bool SceneRenderer::Initialize(const Scene& scene, std::wstring& errorOut)
{
    Shutdown();

    const SceneEnvironment& env = scene.GetEnvironment();
    if (env.HasExplicitMaps())
    {
        TextureRef diffuseTex = TextureManager::LoadDDSFromFile(env.diffuseIBLPath);
        if (!diffuseTex.IsValid())
        {
            errorOut = L"Could not load diffuse IBL texture: " + env.diffuseIBLPath;
            return false;
        }
        TextureRef specularTex = TextureManager::LoadDDSFromFile(env.specularIBLPath);
        if (!specularTex.IsValid())
        {
            errorOut = L"Could not load specular IBL texture: " + env.specularIBLPath;
            return false;
        }
        m_ExplicitDiffuseIBL = diffuseTex;
        m_ExplicitSpecularIBL = specularTex;
        Renderer::SetIBLTextures(m_ExplicitDiffuseIBL, m_ExplicitSpecularIBL);
    }
    else
    {
        LoadDefaultIBLTextures();
    }

    g_IBLBias = env.bias;
    Renderer::SetIBLBias(env.bias);

    const SceneDirectionalLight& sun = scene.GetSunLight();
    const Vector3 sunDir = Normalize(sun.direction);
    const float sx = float(sunDir.GetX());
    const float sy = Clamp(float(sunDir.GetY()), 0.0f, 1.0f);
    const float sz = float(sunDir.GetZ());
    m_InitSunInclination = asinf(sy) / (3.14159f * 0.5f);
    m_InitSunOrientation = (sx * sx + sz * sz > 1e-8f) ? atan2f(sz, sx) : 0.0f;
    g_SunOrientation = m_InitSunOrientation;
    g_SunInclination = m_InitSunInclination;
    g_SunLightIntensity = Max(sun.intensity, 1.0f);
    m_SunIntensityEditSnapshot = g_SunIntensityEditCount;

    const uint32_t instanceCount = scene.GetInstanceCount();
    for (uint32_t i = 0; i < instanceCount; ++i)
        Renderer::InitializeInstanceBuffers(scene.GetInstance(i));

    return true;
}

void SceneRenderer::Shutdown()
{
    m_ExplicitDiffuseIBL = nullptr;
    m_ExplicitSpecularIBL = nullptr;
    g_IBLTextures.clear();
    m_SunIntensityEditSnapshot = g_SunIntensityEditCount;
}

void SceneRenderer::UpdateViewport()
{
    TemporalEffects::GetJitterOffset(m_MainViewport.TopLeftX, m_MainViewport.TopLeftY);

    m_MainViewport.Width = (float)g_SceneColorBuffer.GetWidth();
    m_MainViewport.Height = (float)g_SceneColorBuffer.GetHeight();
    m_MainViewport.MinDepth = 0.0f;
    m_MainViewport.MaxDepth = 1.0f;

    m_MainScissor.left = 0;
    m_MainScissor.top = 0;
    m_MainScissor.right = (LONG)g_SceneColorBuffer.GetWidth();
    m_MainScissor.bottom = (LONG)g_SceneColorBuffer.GetHeight();
}

void SceneRenderer::Render(const Scene& scene)
{
    UpdateViewport();

    GraphicsContext& gfxContext = GraphicsContext::Begin(L"Scene Render");

    const uint32_t instanceCount = scene.GetInstanceCount();

    // Upload all instance transforms once per frame before any view collection.
    {
        ScopedTimer _prof(L"Upload Instance Transforms", gfxContext);
        for (uint32_t i = 0; i < instanceCount; ++i)
            Renderer::UploadModelInstance(gfxContext, scene.GetInstance(i));
    }

    const Camera& camera = scene.GetActiveCamera();
    uint32_t FrameIndex = TemporalEffects::GetFrameIndexMod2();
    const D3D12_VIEWPORT& viewport = m_MainViewport;
    const D3D12_RECT& scissor = m_MainScissor;

    ParticleEffectManager::Update(gfxContext.GetComputeContext(), Graphics::GetFrameTime());

    {
        const SceneDirectionalLight& sun = scene.GetSunLight();
        Vector3 sunDirection = Normalize(sun.direction);
        if (std::fabs(float(g_SunOrientation) - m_InitSunOrientation) > 1e-4f ||
            std::fabs(float(g_SunInclination) - m_InitSunInclination) > 1e-4f)
        {
            float costheta = cosf(g_SunOrientation);
            float sintheta = sinf(g_SunOrientation);
            float cosphi = cosf(g_SunInclination * 3.14159f * 0.5f);
            float sinphi = sinf(g_SunInclination * 3.14159f * 0.5f);
            sunDirection = Normalize(Vector3(costheta * cosphi, sinphi, sintheta * cosphi));
        }

        const BoundingSphere& worldBounds = scene.GetWorldBounds();
        const float boundsRadius = Max(1.0f, float(worldBounds.GetRadius()));
        const Vector3 shadowBounds(boundsRadius);
        m_SunShadowCamera.UpdateMatrix(-sunDirection, worldBounds.GetCenter(), shadowBounds * 2.0f,
            (uint32_t)g_ShadowBuffer.GetWidth(), (uint32_t)g_ShadowBuffer.GetHeight(), 16);

        const bool sunIntensityOverridden = (g_SunIntensityEditCount != m_SunIntensityEditSnapshot);
        const float sunIntensity = sunIntensityOverridden ? float(g_SunLightIntensity) : sun.intensity;

        GlobalConstants globals;
        globals.ViewProjMatrix = camera.GetViewProjMatrix();
        globals.SunShadowMatrix = m_SunShadowCamera.GetShadowMatrix();
        globals.CameraPos = camera.GetPosition();
        globals.SunDirection = sunDirection;
        globals.SunIntensity = sun.color * Scalar(sunIntensity);

        gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
        gfxContext.ClearDepth(g_SceneDepthBuffer);

        MeshSorter sorter(MeshSorter::kDefault);
        sorter.SetCamera(camera);
        sorter.SetViewport(viewport);
        sorter.SetScissor(scissor);
        sorter.SetDepthStencilTarget(g_SceneDepthBuffer);
        sorter.AddRenderTarget(g_SceneColorBuffer);

        for (uint32_t i = 0; i < instanceCount; ++i)
            Renderer::SubmitModelInstance(sorter, scene.GetInstance(i));

        sorter.Sort();

        {
            ScopedTimer _prof(L"Depth Pre-Pass", gfxContext);
            sorter.RenderMeshes(MeshSorter::kZPass, gfxContext, globals);
        }

        SSAO::Render(gfxContext, camera);

        if (!SSAO::DebugDraw)
        {
            ScopedTimer _outerprof(L"Main Render", gfxContext);

            {
                ScopedTimer _prof(L"Sun Shadow Map", gfxContext);

                MeshSorter shadowSorter(MeshSorter::kShadows);
                shadowSorter.SetCamera(m_SunShadowCamera);
                shadowSorter.SetDepthStencilTarget(g_ShadowBuffer);

                for (uint32_t i = 0; i < instanceCount; ++i)
                    Renderer::SubmitModelInstance(shadowSorter, scene.GetInstance(i));

                shadowSorter.Sort();
                shadowSorter.RenderMeshes(MeshSorter::kZPass, gfxContext, globals);
            }

            gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
            gfxContext.ClearColor(g_SceneColorBuffer);

            {
                ScopedTimer _prof(L"Render Color", gfxContext);

                gfxContext.TransitionResource(g_SSAOFullScreen, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_READ);
                gfxContext.SetRenderTarget(g_SceneColorBuffer.GetRTV(), g_SceneDepthBuffer.GetDSV_DepthReadOnly());
                gfxContext.SetViewportAndScissor(viewport, scissor);

                sorter.RenderMeshes(MeshSorter::kOpaque, gfxContext, globals);
            }

            Renderer::DrawSkybox(gfxContext, camera, viewport, scissor);

            sorter.RenderMeshes(MeshSorter::kTransparent, gfxContext, globals);
        }
    }

    MotionBlur::GenerateCameraVelocityBuffer(gfxContext, camera, true);

    TemporalEffects::ResolveImage(gfxContext);

    ParticleEffectManager::Render(gfxContext, camera, g_SceneColorBuffer, g_SceneDepthBuffer, g_LinearDepth[FrameIndex]);

    if (DepthOfField::Enable)
        DepthOfField::Render(gfxContext, camera.GetNearClip(), camera.GetFarClip());
    else
        MotionBlur::RenderObjectBlur(gfxContext, g_VelocityBuffer);

    gfxContext.Finish();
}
