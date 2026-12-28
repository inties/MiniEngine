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
#include "../Core/GraphicsCore.h"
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
    const char* s_GeometryLabels[] = { "Indexed", "Meshlet" };
    EnumVar s_Geometry("Renderer/Geometry Pipeline", int32_t(GeometryPipeline::Indexed), 2, s_GeometryLabels);

    const char* s_DrawingModeLabels[] = { "CPU", "Indirect All", "GPU Cull" };
    EnumVar s_DrawingMode("Renderer/Drawing Mode", static_cast<int32_t>(DrawingMode::CPU), 3, s_DrawingModeLabels);

    const char* s_LightingModeLabels[] = { "Forward", "Forward+" };
    EnumVar s_LightingMode("Renderer/Lighting Mode", 1, 2, s_LightingModeLabels);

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

    if (!m_Data.Initialize(scene, errorOut))
    {
        Shutdown();
        return false;
    }

    std::vector<uint32_t> candidates;
    for (uint32_t i = 0; i < m_Data.items.size(); ++i)
    {
        const auto& item = m_Data.items[i];
        if (scene.GetInstance(item.instanceIndex).GetModel()->hasSkin ||
            m_Data.materials[item.materialIndex].alpha == AlphaMode::Blend)
            m_DirectOnly.push_back(i);
        else
            candidates.push_back(i);
    }

    auto& indexed = m_Backends[size_t(GeometryPipeline::Indexed)];
    auto& meshlet = m_Backends[size_t(GeometryPipeline::Meshlet)];
    for (const Model* model : m_Data.models)
    {
        if (model->geometries.empty())
            continue;
        const auto it = uploads.find(model);
        if (it == uploads.end() || !it->second.indexed)
            indexed.directReason = L"Scene lacks complete Indexed geometry.";
        if (it == uploads.end() || !it->second.meshlet)
            meshlet.directReason = L"Scene lacks complete Meshlet geometry.";
    }
    if (m_Data.items.empty())
        meshlet.directReason = L"Empty scene.";
    else if (g_MeshShaderUnavailableReason)
        meshlet.directReason = g_MeshShaderUnavailableReason;
    indexed.directReady = indexed.directReason.empty();
    meshlet.directReady = meshlet.directReason.empty();
    if (!indexed.directReady && !meshlet.directReady)
    {
        errorOut = indexed.directReason + L" " + meshlet.directReason;
        Shutdown();
        return false;
    }
    if ((indexed.directReady && (!m_Indexed.Initialize(m_Data.models, uploads, errorOut) ||
            !indexed.cpu.Initialize(m_Data, &m_Indexed, nullptr, {}, errorOut))) ||
        (meshlet.directReady && (!m_Meshlets.Initialize(m_Data.models, uploads, errorOut) ||
            !meshlet.cpu.Initialize(m_Data, nullptr, &m_Meshlets, candidates, errorOut))))
    {
        Shutdown();
        return false;
    }

    for (auto& backend : m_Backends)
    {
        if (!backend.directReady || !GpuDrivenRenderer::QuerySupport(backend.indirectReason))
            continue;
        const auto result = backend.gpu.Initialize(m_Data, &backend == &indexed ? &m_Indexed : nullptr,
            &backend == &meshlet ? &m_Meshlets : nullptr, candidates, backend.indirectReason);
        if (result == GpuInitResult::Error)
        {
            errorOut = backend.indirectReason;
            Shutdown();
            return false;
        }
        backend.indirectReady = result == GpuInitResult::Ready;
    }
    return true;
}

void SceneRenderer::Shutdown()
{
    for (auto& backend : m_Backends)
    {
        backend.gpu.Shutdown();
        backend.cpu.Shutdown();
        backend.directReady = backend.indirectReady = false;
        backend.directReason.clear();
        backend.indirectReason.clear();
    }
    m_DirectOnly.clear();
    m_Meshlets.Shutdown();
    m_Indexed = {};
    m_Data.Shutdown();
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

void SceneRenderer::LogModeStateIfChanged(GeometryPipeline geometry, DrawingMode mode, const FrameOptions& options,
    const std::wstring& reason)
{
    if (m_HasLoggedMode && geometry == m_LastRequestedGeometry && options.geometry == m_LastEffectiveGeometry &&
        mode == m_LastRequestedMode && options.mode == m_LastEffectiveMode && reason == m_LastFallbackReason &&
        options.needColor == m_LastNeedColor && options.separateZ == m_LastSeparateZ)
        return;

    m_HasLoggedMode = true;
    m_LastRequestedGeometry = geometry;
    m_LastEffectiveGeometry = options.geometry;
    m_LastRequestedMode = mode;
    m_LastEffectiveMode = options.mode;
    m_LastFallbackReason = reason;
    m_LastNeedColor = options.needColor;
    m_LastSeparateZ = options.separateZ;
    Utility::Printf(L"[SceneRenderer] Geometry Pipeline: requested=%hs, effective=%hs; Drawing Mode: requested=%ls, "
        L"effective=%ls; separateZ=%d, color=%d%ls%ls\n", s_GeometryLabels[size_t(geometry)],
        s_GeometryLabels[size_t(options.geometry)], DrawingModeName(mode), DrawingModeName(options.mode),
        options.separateZ, options.needColor, reason.empty() ? L"" : L"; fallback: ", reason.c_str());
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
    Lighting::ClusterGrid grid = {};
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
        grid.nx != m_LastGrid.nx || grid.ny != m_LastGrid.ny)
    {
        Utility::Printf("[SceneRenderer] Lighting Mode: requested=%s, effective=%s, tile=%u, slices=%u, grid=%ux%ux%u\n",
            s_LightingModeLabels[requestGrid], status, grid.tileSize, grid.slices,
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
    const auto requestedGeometry = static_cast<GeometryPipeline>(int32_t(s_Geometry));
    FrameOptions options = {requestedGeometry, requestedMode, bool(s_SeparateZPass), !SSAO::DebugDraw};
    std::wstring fallbackReason;
    const auto& requested = m_Backends[size_t(requestedGeometry)];
    if (!requested.directReady)
    {
        fallbackReason = requested.directReason;
        options.geometry = requestedGeometry == GeometryPipeline::Indexed ? GeometryPipeline::Meshlet : GeometryPipeline::Indexed;
    }
    auto& backend = m_Backends[size_t(options.geometry)];
    if (requestedMode != DrawingMode::CPU && (!options.separateZ || !backend.indirectReady))
    {
        options.mode = DrawingMode::CPU;
        if (!fallbackReason.empty())
            fallbackReason += L" ";
        fallbackReason += !options.separateZ ? L"Separate Z Pass disabled." : backend.indirectReason;
    }
    LogModeStateIfChanged(requestedGeometry, requestedMode, options, fallbackReason);
    const bool useGpuPath = options.mode != DrawingMode::CPU;
    bool verifyGpuFrame = std::exchange(s_VerifyGpuFrameRequested, false);
    if (verifyGpuFrame && useGpuPath && !backend.gpu.BeginVerification(options))
    {
        GpuDrivenFrameVerifier::LogCapacityFailure();
        verifyGpuFrame = false;
    }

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
        backend.cpu.Prepare(scene, m_Data, mainView, options, m_DirectOnly);
    }
    if (useGpuPath)
        backend.gpu.Prepare(gfxContext, m_Data, mainView, options, verifyGpuFrame);

    auto draw = [&](const RenderView& view, RenderPass pass, const wchar_t* gpuTimer)
    {
        if (useGpuPath)
        {
            ScopedTimer _prof(gpuTimer, gfxContext);
            backend.gpu.Draw(gfxContext, m_Data, view, pass, options.mode, verifyGpuFrame);
        }
        backend.cpu.Draw(gfxContext, scene, m_Data, view, pass);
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
                backend.cpu.Prepare(scene, m_Data, shadowView, options, m_DirectOnly);
            }
            if (useGpuPath)
                backend.gpu.Prepare(gfxContext, m_Data, shadowView, options, verifyGpuFrame);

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
            backend.cpu.Draw(gfxContext, scene, m_Data, mainView, RenderPass::Transparent);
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
        verifier.RecordCopies(gfxContext, backend.gpu.GetDiagnosticResources(), options.needColor, options.mode);
        const uint64_t fence = gfxContext.Finish();
        verifier.WaitAndVerify(fence, scene, m_Data, camera, m_SunShadowCamera, options.mode);
    }
    else
    {
        gfxContext.Finish();
        if (verifyGpuFrame)
            GpuDrivenFrameVerifier::LogSkippedCpuMode(requestedMode, fallbackReason);
    }
}
