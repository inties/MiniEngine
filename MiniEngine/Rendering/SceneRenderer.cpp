#include "SceneRenderer.h"
#include "GpuDrivenDiagnostics.h"
#include "Renderer.h"
#include "LightManager.h"

#include "../Core/BufferManager.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/DepthOfField.h"
#include "../Core/Display.h"
#include "../Core/EngineTuning.h"
#include "../Core/FXAA.h"
#include "../Core/Math/Common.h"
#include "../Core/MotionBlur.h"
#include "../Core/ParticleEffectManager.h"
#include "../Core/PostEffects.h"
#include "../Core/SSAO.h"
#include "../Core/TemporalEffects.h"
#include "../Core/TextureManager.h"
#include "../Core/Utility.h"
#include "../Scene/Scene.h"

#include <utility>

using namespace Math;
using namespace Graphics;

namespace
{
    const char* s_DrawingModeLabels[] = { "CPU", "Indirect All", "GPU Cull" };
    EnumVar s_DrawingMode("Renderer/Drawing Mode", static_cast<int32_t>(DrawingMode::CPU), 3, s_DrawingModeLabels);

    const char* s_LightingModeLabels[] = { "Forward", "Forward+" };
    EnumVar s_LightingMode("Renderer/Lighting Mode", 0, 2, s_LightingModeLabels);

    BoolVar s_SeparateZPass("Renderer/Separate Z Pass", true);

    bool s_VerifyGpuFrameRequested = false;
    CallbackTrigger s_VerifyGpuFrame("Renderer/Verify GPU Frame", [](void*) { s_VerifyGpuFrameRequested = true; });
}

SceneRenderer::~SceneRenderer()
{
    Shutdown();
}

void SceneRenderer::LoadDefaultIBLTextures()
{
    WIN32_FIND_DATA ffd;
    HANDLE hFind = FindFirstFile(L"Textures/*_diffuseIBL.dds", &ffd);
    if (hFind == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            continue;

        std::wstring diffuseFile = ffd.cFileName;
        const size_t suffixPos = diffuseFile.rfind(L"_diffuseIBL.dds");
        if (suffixPos == std::wstring::npos)
            continue;

        std::wstring specularFile = diffuseFile.substr(0, suffixPos) + L"_specularIBL.dds";
        TextureRef diffuseTex = TextureManager::LoadDDSFromFile(L"Textures/" + diffuseFile);
        if (!diffuseTex.IsValid())
            continue;

        TextureRef specularTex = TextureManager::LoadDDSFromFile(L"Textures/" + specularFile);
        if (specularTex.IsValid())
        {
            Renderer::SetIBLTextures(diffuseTex, specularTex);
            break;
        }
    }
    while (FindNextFile(hFind, &ffd) != 0);

    FindClose(hFind);
}

bool SceneRenderer::Initialize(const Scene& scene, GeometryUploads uploads, std::wstring& errorOut)
{
    Shutdown();

    if (scene.GetPointLights().size() > Lighting::MaxLights)
    {
        errorOut = L"Scene has " + std::to_wstring(scene.GetPointLights().size()) +
            L" point lights, renderer limit is " + std::to_wstring(Lighting::MaxLights) + L".";
        return false;
    }

    MotionBlur::Enable = false;
    TemporalEffects::EnableTAA = true;
    FXAA::Enable = false;
    PostEffects::EnableHDR = true;
    PostEffects::EnableAdaptation = true;
    SSAO::Enable = true;

    const SceneEnvironment& env = scene.GetEnvironment();
    if (env.HasExplicitMaps())
    {
        TextureRef diffuseTex = TextureManager::LoadDDSFromFile(env.diffuseIBLPath);
        if (!diffuseTex.IsValid())
        {
            Shutdown();
            errorOut = L"Could not load diffuse IBL texture: " + env.diffuseIBLPath;
            return false;
        }
        TextureRef specularTex = TextureManager::LoadDDSFromFile(env.specularIBLPath);
        if (!specularTex.IsValid())
        {
            Shutdown();
            errorOut = L"Could not load specular IBL texture: " + env.specularIBLPath;
            return false;
        }
        Renderer::SetIBLTextures(diffuseTex, specularTex);
    }
    else
    {
        LoadDefaultIBLTextures();
    }

    Renderer::SetIBLBias(env.bias);

    if (!m_Data.Initialize(scene, uploads, errorOut) || !m_CpuRenderer.Initialize(m_Data, errorOut))
    {
        Shutdown();
        return false;
    }

    if (GpuDrivenRenderer::QuerySupport(m_GpuUnavailableReason))
    {
        std::vector<uint32_t> candidates;
        for (uint32_t i = 0; i < m_Data.items.size(); ++i)
        {
            const RenderItem& item = m_Data.items[i];
            if (scene.GetInstance(item.instanceIndex).GetModel()->hasSkin ||
                m_Data.materials[item.materialIndex].alpha == AlphaMode::Blend)
                m_DirectOnly.push_back(i);
            else
                candidates.push_back(i);
        }
        const GpuInitResult result = m_GpuDrivenRenderer.Initialize(m_Data, candidates, m_GpuUnavailableReason);
        if (result == GpuInitResult::Error)
        {
            errorOut = m_GpuUnavailableReason;
            Shutdown();
            return false;
        }
        m_GpuReady = result == GpuInitResult::Ready;
    }

    return true;
}

void SceneRenderer::Shutdown()
{
    m_GpuDrivenRenderer.Shutdown();
    m_CpuRenderer.Shutdown();
    m_DirectOnly.clear();
    m_Data.Shutdown();
    m_GpuReady = false;
    m_GpuUnavailableReason.clear();
    m_LastLightingStatus.clear();
    m_HasLoggedMode = false;
    m_LastFallbackReason.clear();
    Renderer::SetIBLTextures(nullptr, nullptr);
}

void SceneRenderer::ShutdownDeviceResources()
{
    GpuDrivenRenderer::ShutdownDeviceResources();
    CpuRenderer::ShutdownDeviceResources();
}

void SceneRenderer::LogModeStateIfChanged(DrawingMode requested, DrawingMode effective, const std::wstring& reason)
{
    if (m_HasLoggedMode &&
        requested == m_LastRequestedMode &&
        effective == m_LastEffectiveMode &&
        reason == m_LastFallbackReason)
    {
        return;
    }

    m_HasLoggedMode = true;
    m_LastRequestedMode = requested;
    m_LastEffectiveMode = effective;
    m_LastFallbackReason = reason;

    if (effective != requested)
    {
        Utility::Printf(L"[SceneRenderer] Drawing Mode: requested=%ls, effective=%ls (fallback: %ls)\n",
            DrawingModeName(requested), DrawingModeName(effective), reason.c_str());
    }
    else
    {
        Utility::Printf(L"[SceneRenderer] Drawing Mode: %ls\n", DrawingModeName(effective));
    }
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

void SceneRenderer::PrepareLighting(GraphicsContext& context, const Camera& camera, const FrameOptions& options,
    bool requestGrid, GlobalConstants& globals)
{
    const char* status = "Forward";
    if (!options.needColor)
        status = "skipped (no color pass)";
    else if (!globals.PointLightCount)
        status = "skipped (no point lights)";
    else if (requestGrid)
    {
        if (!options.separateZ)
            status = "Forward (Separate Z Pass disabled)";
        else if (!Lighting::FillLightGrid(context, camera, m_MainViewport, globals.PointLightCount))
            status = "Forward (light grid does not cover viewport)";
        else
        {
            status = "Forward+";
            globals.UseLightGrid = 1;
            globals.TileCountX = Lighting::TileCountX(g_SceneColorBuffer.GetWidth());
            globals.TileDim = Lighting::GetTileDim();
        }
    }

    if (m_LastLightingRequest != requestGrid || m_LastLightingStatus != status)
    {
        Utility::Printf("[SceneRenderer] Lighting Mode: requested=%s, effective=%s\n",
            s_LightingModeLabels[requestGrid], status);
        m_LastLightingRequest = requestGrid;
        m_LastLightingStatus = status;
    }
}

void SceneRenderer::Render(const Scene& scene)
{
    UpdateViewport();
    const Camera& camera = scene.GetActiveCamera();
    const auto requestedMode = static_cast<DrawingMode>(static_cast<int32_t>(s_DrawingMode));
    const bool requestGrid = s_LightingMode == 1;
    FrameOptions options = {requestedMode, static_cast<bool>(s_SeparateZPass), !SSAO::DebugDraw};
    std::wstring fallbackReason;
    if (requestedMode != DrawingMode::CPU && (!options.separateZ || !m_GpuReady))
    {
        options.mode = DrawingMode::CPU;
        fallbackReason = !options.separateZ ? L"Separate Z Pass disabled." : m_GpuUnavailableReason;
    }
    LogModeStateIfChanged(requestedMode, options.mode, fallbackReason);
    const bool useGpuPath = options.mode != DrawingMode::CPU;
    const bool verifyGpuFrame = std::exchange(s_VerifyGpuFrameRequested, false);

    GraphicsContext& gfxContext = GraphicsContext::Begin(L"Scene Render");
    {
        ScopedTimer _prof(L"Upload Scene Transforms", gfxContext);
        m_Data.UploadTransforms(gfxContext, scene);
    }

    ParticleEffectManager::Update(gfxContext.GetComputeContext(), Graphics::GetFrameTime());
    Renderer::UpdateGlobalDescriptors();

    const SceneDirectionalLight& sun = scene.GetSunLight();
    const Vector3 sunDirection = Normalize(sun.direction);
    const BoundingSphere& bounds = scene.GetWorldBounds();
    const Vector3 shadowBounds(Max(1.0f, float(bounds.GetRadius())));
    m_SunShadowCamera.UpdateMatrix(-sunDirection, bounds.GetCenter(), shadowBounds * 2.0f,
        g_ShadowBuffer.GetWidth(), g_ShadowBuffer.GetHeight(), 16);

    GlobalConstants globals = {};
    globals.SunShadowMatrix = m_SunShadowCamera.GetShadowMatrix();
    globals.SunDirection = sunDirection;
    globals.SunIntensity = sun.GetRadiance();

    RenderView mainView{ViewId::Main, camera, globals};
    RenderView shadowView{ViewId::Shadow, m_SunShadowCamera, globals};
    Renderer::FillViewConstants(mainView.globals, mainView.camera);
    Renderer::FillViewConstants(shadowView.globals, shadowView.camera);
    if (options.needColor)
        mainView.globals.PointLightCount = Lighting::UploadPointLights(gfxContext, scene);

    {
        ScopedTimer _prof(L"CPU Collect & Sort Main", gfxContext);
        m_CpuRenderer.Prepare(scene, m_Data, mainView, options, m_DirectOnly);
    }
    if (useGpuPath)
        m_GpuDrivenRenderer.Prepare(gfxContext, m_Data, mainView, options);

    auto draw = [&](const RenderView& view, RenderPass pass, const wchar_t* gpuTimer)
    {
        if (useGpuPath)
        {
            ScopedTimer _prof(gpuTimer, gfxContext);
            m_GpuDrivenRenderer.Draw(gfxContext, m_Data, view, pass);
        }
        m_CpuRenderer.Draw(gfxContext, scene, m_Data, view, pass);
    };

    {
        ScopedTimer _prof(L"Depth Pre-Pass", gfxContext);
        gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
        gfxContext.ClearDepth(g_SceneDepthBuffer);
        gfxContext.SetDepthStencilTarget(g_SceneDepthBuffer.GetDSV());
        gfxContext.SetViewportAndScissor(m_MainViewport, m_MainScissor);
        draw(mainView, RenderPass::Depth, L"GPU Draw Depth");
    }
    PrepareLighting(gfxContext, camera, options, requestGrid, mainView.globals);
    SSAO::Render(gfxContext, camera);

    if (options.needColor)
    {
        ScopedTimer _main(L"Main Render", gfxContext);
        {
            ScopedTimer _shadow(L"Sun Shadow Map", gfxContext);
            {
                ScopedTimer _collect(L"CPU Collect & Sort Shadow", gfxContext);
                m_CpuRenderer.Prepare(scene, m_Data, shadowView, options, m_DirectOnly);
            }
            if (useGpuPath)
                m_GpuDrivenRenderer.Prepare(gfxContext, m_Data, shadowView, options);

            D3D12_VIEWPORT viewport = {};
            D3D12_RECT scissor = {};
            Renderer::BeginShadow(gfxContext, g_ShadowBuffer, viewport, scissor);
            draw(shadowView, RenderPass::Shadow, L"GPU Draw Shadow");
            Renderer::EndShadow(gfxContext, g_ShadowBuffer);
        }

        {
            ScopedTimer _color(L"Render Color", gfxContext);
            gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET);
            gfxContext.TransitionResource(g_SSAOFullScreen, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            gfxContext.TransitionResource(g_SceneDepthBuffer, options.separateZ ?
                D3D12_RESOURCE_STATE_DEPTH_READ : D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
            gfxContext.ClearColor(g_SceneColorBuffer);
            gfxContext.SetRenderTarget(g_SceneColorBuffer.GetRTV(), options.separateZ ?
                g_SceneDepthBuffer.GetDSV_DepthReadOnly() : g_SceneDepthBuffer.GetDSV());
            gfxContext.SetViewportAndScissor(m_MainViewport, m_MainScissor);
            draw(mainView, RenderPass::Opaque, L"GPU Draw Opaque");
        }

        gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_READ, true);
        gfxContext.SetRenderTarget(g_SceneColorBuffer.GetRTV(), g_SceneDepthBuffer.GetDSV_DepthReadOnly());
        Renderer::DrawSkybox(gfxContext, camera);
        {
            ScopedTimer _transparent(L"Render Transparent", gfxContext);
            // Transparent surfaces are absent from the depth used to cull lights.
            mainView.globals.UseLightGrid = 0;
            m_CpuRenderer.Draw(gfxContext, scene, m_Data, mainView, RenderPass::Transparent);
        }
    }

    const uint32_t FrameIndex = TemporalEffects::GetFrameIndexMod2();
    MotionBlur::GenerateCameraVelocityBuffer(gfxContext, camera, true);

    TemporalEffects::ResolveImage(gfxContext);

    ParticleEffectManager::Render(gfxContext, camera, g_SceneColorBuffer, g_SceneDepthBuffer, g_LinearDepth[FrameIndex]);

    if (DepthOfField::Enable)
        DepthOfField::Render(gfxContext, camera.GetNearClip(), camera.GetFarClip());
    else
        MotionBlur::RenderObjectBlur(gfxContext, g_VelocityBuffer);

    if (verifyGpuFrame && useGpuPath)
    {
        GpuDrivenFrameVerifier verifier;
        verifier.RecordCopies(gfxContext, m_GpuDrivenRenderer.GetDiagnosticResources(), options.needColor);
        const uint64_t fence = gfxContext.Finish();
        verifier.WaitAndVerify(fence, scene, m_Data.transforms, camera, m_SunShadowCamera, options.mode);
    }
    else
    {
        gfxContext.Finish();
        if (verifyGpuFrame)
            GpuDrivenFrameVerifier::LogSkippedCpuMode(requestedMode, fallbackReason);
    }
}
