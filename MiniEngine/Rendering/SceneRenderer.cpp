#include "SceneRenderer.h"
#include "GpuDrivenDiagnostics.h"
#include "Renderer.h"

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
    EnumVar s_LightingMode("Renderer/Lighting Mode", 1, 2, s_LightingModeLabels);

    const char* s_TileLabels[] = { "16", "32", "64", "128" };
    const char* s_SliceLabels[] = { "8", "16", "24", "32", "48", "64" };
    constexpr uint32_t s_SliceCounts[] = { 8, 16, 24, 32, 48, 64 };
    static_assert(_countof(s_SliceLabels) == _countof(s_SliceCounts));
    const char* s_ThreadLabels[] = { "32", "64", "128", "256" };
    EnumVar s_TileSize("Renderer/Cluster Tile Size", 3, _countof(s_TileLabels), s_TileLabels);
    EnumVar s_Slices("Renderer/Cluster Z Slices", 5, _countof(s_SliceLabels), s_SliceLabels);
    EnumVar s_Threads("Renderer/Cluster Threads", 0, _countof(s_ThreadLabels), s_ThreadLabels);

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

    if (!Lighting::PreparePointLights(scene.GetPointLights().size(), errorOut))
        return false;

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

Lighting::ClusterGrid SceneRenderer::PrepareLighting(const Camera& camera, bool needColor, GlobalConstants& globals)
{
    const bool requestGrid = s_LightingMode == 1;
    Lighting::ClusterGrid grid = { 16u << s_TileSize, s_SliceCounts[s_Slices], uint32_t(s_Threads) };
    const char* status = "Forward";
    if (!needColor)
        status = "skipped (no color pass)";
    else if (!globals.PointLightCount)
        status = "skipped (no point lights)";
    else if (requestGrid)
    {
        if (const char* fallback = Lighting::PrepareGrid(grid, camera, globals.PointLightCount))
            status = fallback;
        else
        {
            status = "Forward+";
            globals.UseLightGrid = 1;
            globals.TileCountX = grid.nx;
            globals.TileCountY = grid.ny;
            globals.TileDim = grid.tileSize;
            globals.SliceCount = grid.slices;
            globals.NearZ = grid.nearZ;
            globals.InvLogStep = grid.invLogStep;
        }
    }

    if (m_LastLightingRequest != requestGrid || m_LastLightingStatus != status ||
        grid.tileSize != m_LastGrid.tileSize || grid.slices != m_LastGrid.slices ||
        grid.threadVariant != m_LastGrid.threadVariant || grid.nx != m_LastGrid.nx || grid.ny != m_LastGrid.ny)
    {
        Utility::Printf("[SceneRenderer] Lighting Mode: requested=%s, effective=%s, tile=%u, slices=%u, threads=%u, grid=%ux%ux%u\n",
            s_LightingModeLabels[requestGrid], status, grid.tileSize, grid.slices, grid.ThreadCount(),
            grid.nx, grid.ny, globals.SliceCount);
        m_LastLightingRequest = requestGrid;
        m_LastLightingStatus = status;
        m_LastGrid = grid;
    }
    return grid;
}

void SceneRenderer::Render(const Scene& scene)
{
    UpdateViewport();
    const Camera& camera = scene.GetActiveCamera();
    const auto requestedMode = static_cast<DrawingMode>(static_cast<int32_t>(s_DrawingMode));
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

    const Lighting::ClusterGrid grid = PrepareLighting(camera, options.needColor, mainView.globals);
    Renderer::UpdateGlobalDescriptors();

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
    if (mainView.globals.UseLightGrid)
        Lighting::FillLightGrid(gfxContext, camera, m_MainViewport, mainView.globals.PointLightCount, grid);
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
