#include "SceneRenderer.h"
#include "Renderer.h"

#include "../Core/BufferManager.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/DepthOfField.h"
#include "../Core/Display.h"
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
    for (uint32_t i = 0; i < instanceCount; ++i)
        Renderer::InitializeInstanceBuffers(scene.GetInstance(i));

    return true;
}

void SceneRenderer::Shutdown()
{
    Renderer::SetIBLTextures(nullptr, nullptr);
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
