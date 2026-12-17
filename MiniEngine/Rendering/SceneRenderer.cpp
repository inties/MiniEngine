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
#include "../Model/ConstantBuffers.h"
#include "../Scene/Scene.h"

using namespace Math;
using namespace Graphics;
using Renderer::MeshSorter;

namespace
{
    const char* s_DrawingModeLabels[] = { "CPU", "Indirect All", "GPU Cull" };
    EnumVar s_DrawingMode("Renderer/Drawing Mode", static_cast<int32_t>(DrawingMode::CPU), 3, s_DrawingModeLabels);

    bool s_VerifyGpuFrameRequested = false;
    CallbackTrigger s_VerifyGpuFrame("Renderer/Verify GPU Frame", [](void*) { s_VerifyGpuFrameRequested = true; });

    const wchar_t* DrawingModeName(DrawingMode mode)
    {
        switch (mode)
        {
        case DrawingMode::CPU: return L"CPU";
        case DrawingMode::IndirectAll: return L"Indirect All";
        case DrawingMode::GpuCull: return L"GPU Cull";
        default: return L"Unknown";
        }
    }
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

bool SceneRenderer::Initialize(const Scene& scene, std::wstring& errorOut)
{
    Shutdown();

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

    const uint32_t instanceCount = scene.GetInstanceCount();
    m_SceneTransforms.transformBase.resize(instanceCount, 0);
    uint64_t totalNodes = 0;
    for (uint32_t i = 0; i < instanceCount; ++i)
    {
        m_SceneTransforms.transformBase[i] = static_cast<uint32_t>(totalNodes);
        const Model* model = scene.GetInstance(i).GetModel();
        if (model != nullptr)
            totalNodes += model->m_NumNodes;
    }

    constexpr uint64_t kMaxTransformNodes = static_cast<uint64_t>(UINT32_MAX) / sizeof(MeshConstants);
    if (totalNodes > kMaxTransformNodes)
    {
        Shutdown();
        errorOut = L"Scene total node transform count exceeds 32-bit byte-addressing limit.";
        return false;
    }

    m_SceneTransforms.totalNodeCount = static_cast<uint32_t>(totalNodes);
    if (m_SceneTransforms.totalNodeCount > 0)
    {
        m_SceneTransforms.gpuBuffer.Create(L"Scene Transforms", m_SceneTransforms.totalNodeCount, sizeof(MeshConstants));
    }

    if (!m_GpuDrivenRenderer.Initialize(scene, m_SceneTransforms, errorOut))
    {
        Shutdown();
        return false;
    }

    m_HasLoggedMode = false;
    m_LastFallbackReason.clear();

    return true;
}

void SceneRenderer::Shutdown()
{
    m_GpuDrivenRenderer.Shutdown();
    m_SceneTransforms.Destroy();
    m_HasLoggedMode = false;
    m_LastFallbackReason.clear();
    Renderer::SetIBLTextures(nullptr, nullptr);
}

void SceneRenderer::SubmitAllInstancesCpu(MeshSorter& sorter, const Scene& scene) const
{
    if (m_SceneTransforms.totalNodeCount == 0)
        return;

    const D3D12_GPU_VIRTUAL_ADDRESS sceneTransformsBase = m_SceneTransforms.gpuBuffer.GetGpuVirtualAddress();
    const uint32_t instanceCount = scene.GetInstanceCount();
    for (uint32_t i = 0; i < instanceCount; ++i)
    {
        const ModelInstance& instance = scene.GetInstance(i);
        const Model* model = instance.GetModel();
        if (model == nullptr || model->m_NumMeshes == 0)
            continue;

        const D3D12_GPU_VIRTUAL_ADDRESS instanceCBV =
            sceneTransformsBase + static_cast<uint64_t>(m_SceneTransforms.transformBase[i]) * sizeof(MeshConstants);
        const AffineTransform* nodeWorlds = instance.GetNodeWorldTransforms();
        const Joint* skeleton = instance.GetSkeleton();

        model->ForEachMesh([&](const Mesh& mesh)
        {
            Renderer::SubmitMesh(sorter, *model, mesh, instanceCBV, nodeWorlds, skeleton);
        });
    }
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

void SceneRenderer::Render(const Scene& scene)
{
    UpdateViewport();

    GraphicsContext& gfxContext = GraphicsContext::Begin(L"Scene Render");

    const uint32_t instanceCount = scene.GetInstanceCount();

    const DrawingMode requestedMode = static_cast<DrawingMode>(static_cast<int32_t>(s_DrawingMode));
    const bool separateZPass = static_cast<bool>(Renderer::SeparateZPass);
    std::wstring fallbackReason;
    const DrawingMode effectiveMode = m_GpuDrivenRenderer.ResolveMode(requestedMode, separateZPass, &fallbackReason);
    LogModeStateIfChanged(requestedMode, effectiveMode, fallbackReason);
    const bool useGpuPath = (effectiveMode != DrawingMode::CPU);
    const bool needColor = !SSAO::DebugDraw;
    const bool verifyGpuFrame = s_VerifyGpuFrameRequested;
    if (verifyGpuFrame)
        s_VerifyGpuFrameRequested = false;

    // Upload all scene node transforms in one allocation and one CopyBufferRegion per frame.
    // Known limitation: T > 8,192 nodes (> 2 MB LinearAllocator page) falls into AllocateLargePage.
    if (m_SceneTransforms.totalNodeCount > 0)
    {
        ScopedTimer _prof(L"Upload Scene Transforms", gfxContext);
        const size_t totalBytes = static_cast<size_t>(m_SceneTransforms.totalNodeCount) * sizeof(MeshConstants);
        DynAlloc upload = gfxContext.ReserveUploadMemory(totalBytes);
        MeshConstants* dst = reinterpret_cast<MeshConstants*>(upload.DataPtr);
        for (uint32_t i = 0; i < instanceCount; ++i)
        {
            const ModelInstance& instance = scene.GetInstance(i);
            const Model* model = instance.GetModel();
            if (model == nullptr || model->m_NumNodes == 0)
                continue;
            Renderer::FillNodeConstants(instance, dst + m_SceneTransforms.transformBase[i]);
        }
        gfxContext.CopyBufferRegion(m_SceneTransforms.gpuBuffer, 0, upload.Buffer, upload.Offset, totalBytes);
        gfxContext.TransitionResource(m_SceneTransforms.gpuBuffer, D3D12_RESOURCE_STATE_GENERIC_READ);
    }

    const Camera& camera = scene.GetActiveCamera();
    uint32_t FrameIndex = TemporalEffects::GetFrameIndexMod2();
    const D3D12_VIEWPORT& viewport = m_MainViewport;
    const D3D12_RECT& scissor = m_MainScissor;

    ParticleEffectManager::Update(gfxContext.GetComputeContext(), Graphics::GetFrameTime());

    {
        const SceneDirectionalLight& sun = scene.GetSunLight();
        const Vector3 sunDirection = Normalize(sun.direction);

        const BoundingSphere& worldBounds = scene.GetWorldBounds();
        const float boundsRadius = Max(1.0f, float(worldBounds.GetRadius()));
        const Vector3 shadowBounds(boundsRadius);
        m_SunShadowCamera.UpdateMatrix(-sunDirection, worldBounds.GetCenter(), shadowBounds * 2.0f,
            (uint32_t)g_ShadowBuffer.GetWidth(), (uint32_t)g_ShadowBuffer.GetHeight(), 16);

        GlobalConstants globals;
        globals.ViewProjMatrix = camera.GetViewProjMatrix();
        globals.SunShadowMatrix = m_SunShadowCamera.GetShadowMatrix();
        globals.CameraPos = camera.GetPosition();
        globals.SunDirection = sunDirection;
        globals.SunIntensity = sun.GetRadiance();

        MeshSorter sorter(MeshSorter::kDefault);
        sorter.SetCamera(camera);
        sorter.SetViewport(viewport);
        sorter.SetScissor(scissor);
        sorter.SetDepthStencilTarget(g_SceneDepthBuffer);
        sorter.AddRenderTarget(g_SceneColorBuffer);

        {
            ScopedTimer _prof(L"CPU Collect & Sort Main", gfxContext);
            if (useGpuPath)
                m_GpuDrivenRenderer.SubmitCpuSubset(sorter, scene, m_SceneTransforms, false);
            else
                SubmitAllInstancesCpu(sorter, scene);
            sorter.Sort();
        }

        if (useGpuPath)
            m_GpuDrivenRenderer.PrepareMain(gfxContext, camera, m_SceneTransforms, effectiveMode, needColor);

        gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_WRITE, true);
        gfxContext.ClearDepth(g_SceneDepthBuffer);

        {
            ScopedTimer _prof(L"Depth Pre-Pass", gfxContext);
            if (useGpuPath)
            {
                gfxContext.SetDepthStencilTarget(g_SceneDepthBuffer.GetDSV());
                gfxContext.SetViewportAndScissor(viewport, scissor);
                ScopedTimer _gpuProf(L"GPU Draw Depth", gfxContext);
                m_GpuDrivenRenderer.Draw(gfxContext, Renderer::Pass::Depth, camera, m_SceneTransforms, globals);
            }
            sorter.RenderPreparedMeshes(MeshSorter::kZPass, gfxContext, globals);
        }

        SSAO::Render(gfxContext, camera);

        if (needColor)
        {
            ScopedTimer _outerprof(L"Main Render", gfxContext);

            {
                ScopedTimer _prof(L"Sun Shadow Map", gfxContext);

                MeshSorter shadowSorter(MeshSorter::kShadows);
                shadowSorter.SetCamera(m_SunShadowCamera);
                shadowSorter.SetDepthStencilTarget(g_ShadowBuffer);

                {
                    ScopedTimer _cpuProf(L"CPU Collect & Sort Shadow", gfxContext);
                    if (useGpuPath)
                        m_GpuDrivenRenderer.SubmitCpuSubset(shadowSorter, scene, m_SceneTransforms, true);
                    else
                        SubmitAllInstancesCpu(shadowSorter, scene);
                    shadowSorter.Sort();
                }

                if (useGpuPath)
                    m_GpuDrivenRenderer.PrepareShadow(gfxContext, m_SunShadowCamera, m_SceneTransforms, effectiveMode);

                D3D12_VIEWPORT shadowViewport = {};
                D3D12_RECT shadowScissor = {};
                Renderer::BeginShadow(gfxContext, g_ShadowBuffer, shadowViewport, shadowScissor);
                shadowSorter.SetViewport(shadowViewport);
                shadowSorter.SetScissor(shadowScissor);

                if (useGpuPath)
                {
                    ScopedTimer _gpuProf(L"GPU Draw Shadow", gfxContext);
                    m_GpuDrivenRenderer.Draw(gfxContext, Renderer::Pass::Shadow, m_SunShadowCamera, m_SceneTransforms, globals);
                }

                shadowSorter.RenderPreparedMeshes(MeshSorter::kZPass, gfxContext, globals);
                Renderer::EndShadow(gfxContext, g_ShadowBuffer);
            }

            gfxContext.TransitionResource(g_SceneColorBuffer, D3D12_RESOURCE_STATE_RENDER_TARGET, true);
            gfxContext.ClearColor(g_SceneColorBuffer);

            {
                ScopedTimer _prof(L"Render Color", gfxContext);

                gfxContext.TransitionResource(g_SSAOFullScreen, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                gfxContext.TransitionResource(g_SceneDepthBuffer, D3D12_RESOURCE_STATE_DEPTH_READ);
                gfxContext.FlushResourceBarriers();
                gfxContext.SetRenderTarget(g_SceneColorBuffer.GetRTV(), g_SceneDepthBuffer.GetDSV_DepthReadOnly());
                gfxContext.SetViewportAndScissor(viewport, scissor);

                if (useGpuPath)
                {
                    ScopedTimer _gpuProf(L"GPU Draw Opaque", gfxContext);
                    m_GpuDrivenRenderer.Draw(gfxContext, Renderer::Pass::Opaque, camera, m_SceneTransforms, globals);
                }

                sorter.RenderPreparedMeshes(MeshSorter::kOpaque, gfxContext, globals);
            }

            Renderer::DrawSkybox(gfxContext, camera, viewport, scissor);

            {
                ScopedTimer _prof(L"Render Transparent", gfxContext);
                sorter.RenderPreparedMeshes(MeshSorter::kTransparent, gfxContext, globals);
            }
        }
    }

    MotionBlur::GenerateCameraVelocityBuffer(gfxContext, camera, true);

    TemporalEffects::ResolveImage(gfxContext);

    ParticleEffectManager::Render(gfxContext, camera, g_SceneColorBuffer, g_SceneDepthBuffer, g_LinearDepth[FrameIndex]);

    if (DepthOfField::Enable)
        DepthOfField::Render(gfxContext, camera.GetNearClip(), camera.GetFarClip());
    else
        MotionBlur::RenderObjectBlur(gfxContext, g_VelocityBuffer);

    if (verifyGpuFrame)
    {
        if (!useGpuPath)
        {
            gfxContext.Finish();
            GpuDrivenFrameVerifier::LogSkippedCpuMode(requestedMode, fallbackReason);
        }
        else
        {
            GpuDrivenFrameVerifier verifier;
            verifier.RecordCopies(gfxContext, m_GpuDrivenRenderer.GetDiagnosticResources(), needColor);
            const uint64_t fenceValue = gfxContext.Finish();
            verifier.WaitAndVerify(
                fenceValue, scene, m_SceneTransforms, camera, m_SunShadowCamera, effectiveMode, needColor);
        }
    }
    else
    {
        gfxContext.Finish();
    }
}
