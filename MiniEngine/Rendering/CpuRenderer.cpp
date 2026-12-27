#include "CpuRenderer.h"

#include "MeshPipeline.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"
#include "../Scene/Scene.h"

#include "CompiledShaders/DefaultVS.h"
#include "CompiledShaders/DefaultNoUV1VS.h"
#include "CompiledShaders/DefaultNoTangentVS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1VS.h"
#include "CompiledShaders/DefaultSkinVS.h"
#include "CompiledShaders/DefaultNoUV1SkinVS.h"
#include "CompiledShaders/DefaultNoTangentSkinVS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1SkinVS.h"
#include "CompiledShaders/DefaultPS.h"
#include "CompiledShaders/DefaultNoUV1PS.h"
#include "CompiledShaders/DefaultNoTangentPS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/DepthOnlyVS.h"
#include "CompiledShaders/DepthOnlySkinVS.h"
#include "CompiledShaders/CutoutDepthVS.h"
#include "CompiledShaders/CutoutDepthSkinVS.h"
#include "CompiledShaders/CutoutDepthPS.h"

#include <algorithm>
#include <map>

namespace
{
    enum Slot { kGlobals, kTransform, kMaterial, kTextures, kSamplers, kCommon, kJoints, kSlotCount };

    std::unique_ptr<RootSignature> s_Root;
    std::map<MeshPipelineKey, uint32_t> s_PipelineIds;
    std::vector<GraphicsPSO> s_Pipelines;

    void InitializeRoot()
    {
        if (s_Root)
            return;

        auto root = std::make_unique<RootSignature>(kSlotCount, 3);
        Renderer::InitModelSamplers(*root);
        (*root)[kGlobals].InitAsConstantBuffer(1);
        (*root)[kTransform].InitAsBufferSRV(1, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*root)[kMaterial].InitAsBufferSRV(3, D3D12_SHADER_VISIBILITY_PIXEL, 2);
        (*root)[kTextures].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, kNumTextures, D3D12_SHADER_VISIBILITY_PIXEL);
        (*root)[kSamplers].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, kNumTextures, D3D12_SHADER_VISIBILITY_PIXEL);
        (*root)[kCommon].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, Renderer::kCommonTextureCount, D3D12_SHADER_VISIBILITY_PIXEL);
        (*root)[kJoints].InitAsBufferSRV(20, D3D12_SHADER_VISIBILITY_VERTEX);
        root->Finalize(L"CPU mesh root", D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            (1u << kTextures) | (1u << kSamplers) | (1u << kCommon));
        s_Root = std::move(root);
    }

    void SetShaders(GraphicsPSO& pso, const MeshPipelineKey& key)
    {
        const bool skin = (key.vertexFlags & kHasSkin) != 0;
        if (key.shader == ShaderFamily::DepthOnly)
        {
            if (skin)
                pso.SetVertexShader(g_pDepthOnlySkinVS, sizeof(g_pDepthOnlySkinVS));
            else
                pso.SetVertexShader(g_pDepthOnlyVS, sizeof(g_pDepthOnlyVS));
            return;
        }
        if (key.shader == ShaderFamily::CutoutDepth)
        {
            if (skin)
                pso.SetVertexShader(g_pCutoutDepthSkinVS, sizeof(g_pCutoutDepthSkinVS));
            else
                pso.SetVertexShader(g_pCutoutDepthVS, sizeof(g_pCutoutDepthVS));
            pso.SetPixelShader(g_pCutoutDepthPS, sizeof(g_pCutoutDepthPS));
            return;
        }

        const D3D12_SHADER_BYTECODE colorVS[2][4] = {
            {{g_pDefaultNoTangentNoUV1VS, sizeof(g_pDefaultNoTangentNoUV1VS)},
                {g_pDefaultNoTangentVS, sizeof(g_pDefaultNoTangentVS)},
                {g_pDefaultNoUV1VS, sizeof(g_pDefaultNoUV1VS)},
                {g_pDefaultVS, sizeof(g_pDefaultVS)}},
            {{g_pDefaultNoTangentNoUV1SkinVS, sizeof(g_pDefaultNoTangentNoUV1SkinVS)},
                {g_pDefaultNoTangentSkinVS, sizeof(g_pDefaultNoTangentSkinVS)},
                {g_pDefaultNoUV1SkinVS, sizeof(g_pDefaultNoUV1SkinVS)},
                {g_pDefaultSkinVS, sizeof(g_pDefaultSkinVS)}},
        };
        const D3D12_SHADER_BYTECODE colorPS[4] = {
            {g_pDefaultNoTangentNoUV1PS, sizeof(g_pDefaultNoTangentNoUV1PS)},
            {g_pDefaultNoTangentPS, sizeof(g_pDefaultNoTangentPS)},
            {g_pDefaultNoUV1PS, sizeof(g_pDefaultNoUV1PS)},
            {g_pDefaultPS, sizeof(g_pDefaultPS)},
        };
        const uint32_t variant = ColorShaderIndex(key.vertexFlags);
        pso.SetVertexShader(colorVS[skin][variant]);
        pso.SetPixelShader(colorPS[variant]);
    }

    uint32_t ResolvePSO(const MeshPipelineKey& key)
    {
        const auto cached = s_PipelineIds.find(key);
        if (cached != s_PipelineIds.end())
            return cached->second;

        GraphicsPSO pso(L"CPU mesh");
        pso.SetRootSignature(*s_Root);
        ConfigureMeshState(pso, key);
        ConfigureIndexedLayout(pso, key);
        SetShaders(pso, key);
        pso.Finalize();
        if (pso.GetPipelineStateObject() == nullptr)
            return kInvalidPipeline;

        const auto existing = std::find_if(s_Pipelines.begin(), s_Pipelines.end(), [&](const GraphicsPSO& entry)
        {
            return entry.GetPipelineStateObject() == pso.GetPipelineStateObject();
        });
        const uint32_t id = static_cast<uint32_t>(existing - s_Pipelines.begin());
        if (existing == s_Pipelines.end())
            s_Pipelines.push_back(std::move(pso));
        s_PipelineIds.emplace(key, id);
        return id;
    }
}

bool CpuRenderer::Initialize(const RenderScene& data, const IndexedGeometryResources* indexed,
    const MeshletGeometryResources* meshlets, std::wstring& error)
{
    m_Indexed = indexed;
    m_Meshlets = meshlets;
    if (m_Meshlets)
        m_MeshletPipeline.Initialize(false);
    else
        InitializeRoot();
    // Mesh shaders can share one PSO across skinned and rigid meshes. Keep
    // the first-seen Indexed variant order for equal-distance blending.
    std::map<MeshPipelineKey, uint32_t> transparentOrder;
    m_Pipelines.resize(data.items.size());
    for (size_t i = 0; i < data.items.size(); ++i)
    {
        const RenderItem& item = data.items[i];
        const auto& geometry = data.geometries[item.geometryIndex];
        const RenderMaterial& material = data.materials[item.materialIndex];
        CpuItemPipelines& pipelines = m_Pipelines[i];
        const auto prepare = [&](RenderPass pass, bool separateZ, uint32_t& id)
        {
            MeshPipelineKey key;
            if (!SelectPipeline(pass, separateZ, geometry.attributeFlags, material, key))
                return true;
            id = m_Meshlets ? m_MeshletPipeline.Resolve(key, error) : ResolvePSO(key);
            if (pass == RenderPass::Transparent)
                pipelines.transparentOrder = m_Meshlets ?
                    transparentOrder.emplace(key, uint32_t(transparentOrder.size())).first->second : id;
            return id != kInvalidPipeline;
        };
        if (!prepare(RenderPass::Depth, true, pipelines.depthWithPrepass) ||
            !prepare(RenderPass::Depth, false, pipelines.depthWithoutPrepass) ||
            !prepare(RenderPass::Shadow, true, pipelines.shadow) ||
            !prepare(RenderPass::Opaque, false, pipelines.opaqueWrite) ||
            !prepare(RenderPass::Opaque, true, pipelines.opaqueEqual) ||
            !prepare(RenderPass::Transparent, true, pipelines.transparent))
        {
            error += L" Could not create a direct draw pipeline for render item " + std::to_wstring(i) + L".";
            return false;
        }
    }
    return true;
}

void CpuRenderer::Prepare(const Scene& scene, const RenderScene& data, const RenderView& view,
    const FrameOptions& options, const std::vector<uint32_t>& directOnly)
{
    const bool shadow = view.id == ViewId::Shadow;
    constexpr RenderPass mainPasses[] = {RenderPass::Depth, RenderPass::Opaque, RenderPass::Transparent};
    const RenderPass shadowPass = RenderPass::Shadow;
    const RenderPass* passes = shadow ? &shadowPass : mainPasses;
    const size_t count = shadow ? 1u : sizeof(mainPasses) / sizeof(mainPasses[0]);
    for (size_t p = 0; p < count; ++p)
        m_Draws[size_t(passes[p])].clear();

    const auto collect = [&](uint32_t i)
    {
        const RenderItem& item = data.items[i];
        const auto& geometry = data.geometries[item.geometryIndex];
        const CpuItemPipelines& pipelines = m_Pipelines[i];
        const uint32_t active[] = {
            options.separateZ ? pipelines.depthWithPrepass : pipelines.depthWithoutPrepass,
            options.needColor ? (options.separateZ ? pipelines.opaqueEqual : pipelines.opaqueWrite) : kInvalidPipeline,
            pipelines.shadow,
            options.needColor ? pipelines.transparent : kInvalidPipeline,
        };
        if (std::none_of(passes, passes + count, [&](RenderPass pass) { return active[size_t(pass)] != kInvalidPipeline; }))
            return;

        const uint32_t node = item.transformIndex - data.transforms.base[item.instanceIndex];
        const auto& world = scene.GetInstance(item.instanceIndex).GetNodeWorldTransforms()[node];
        float distance;
        const auto intersect = m_Meshlets ? IntersectMeshletSphere : IntersectMeshSphere;
        if (!intersect(Math::BoundingSphere(geometry.localSphere), world, Math::AffineTransform(view.camera.GetViewMatrix()),
            view.camera.GetViewSpaceFrustum(), &distance))
            return;

        for (size_t p = 0; p < count; ++p)
        {
            const size_t pass = size_t(passes[p]);
            if (active[pass] != kInvalidPipeline)
                m_Draws[pass].push_back({i, active[pass], distance});
        }
    };

    if (options.mode == DrawingMode::CPU)
    {
        for (uint32_t i = 0; i < data.items.size(); ++i)
            collect(i);
    }
    else
    {
        for (uint32_t i : directOnly)
            collect(i);
    }

    for (size_t p = 0; p < count; ++p)
    {
        const bool reverse = passes[p] == RenderPass::Transparent;
        auto& draws = m_Draws[size_t(passes[p])];
        std::sort(draws.begin(), draws.end(), [this, reverse](const CpuDrawItem& lhs, const CpuDrawItem& rhs)
        {
            if (lhs.distance != rhs.distance)
                return reverse ? lhs.distance > rhs.distance : lhs.distance < rhs.distance;
            if (reverse)
                return std::tie(m_Pipelines[lhs.itemIndex].transparentOrder, lhs.itemIndex) <
                    std::tie(m_Pipelines[rhs.itemIndex].transparentOrder, rhs.itemIndex);
            return std::tie(lhs.psoIndex, lhs.itemIndex) < std::tie(rhs.psoIndex, rhs.itemIndex);
        });
    }
}

void CpuRenderer::Draw(GraphicsContext& context, const Scene& scene, const RenderScene& data,
    const RenderView& view, RenderPass pass) const
{
    const auto& draws = m_Draws[size_t(pass)];
    if (draws.empty())
        return;

    if (m_Meshlets)
    {
        DrawMeshlets(context, scene, data, view, pass);
        return;
    }

    context.SetRootSignature(*s_Root);
    Renderer::BindSceneHeaps(context);
    context.SetDynamicConstantBufferView(kGlobals, sizeof(view.globals), &view.globals);
    context.SetDescriptorTable(kCommon, Renderer::TextureHandle(0));
    context.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context.SetVertexBuffer(1, D3D12_VERTEX_BUFFER_VIEW{});

    for (const CpuDrawItem& draw : draws)
    {
        const RenderItem& item = data.items[draw.itemIndex];
        const auto& geometry = m_Indexed->geometries[item.geometryIndex];
        const RenderMaterial& material = data.materials[item.materialIndex];
        context.SetPipelineState(s_Pipelines[draw.psoIndex]);
        context.SetBufferSRV(kTransform, data.transforms.buffer, uint64_t(item.transformIndex) * sizeof(TransformData));
        context.SetBufferSRV(kMaterial, data.materialBuffer, uint64_t(item.materialIndex) * sizeof(GpuMaterial));
        context.SetDescriptorTable(kTextures, Renderer::TextureHandle(material.textureTable));
        context.SetDescriptorTable(kSamplers, Renderer::SamplerHandle(material.samplerTable));
        if (item.numJoints != 0)
        {
            const Joint* skeleton = scene.GetInstance(item.instanceIndex).GetSkeleton();
            context.SetDynamicSRV(kJoints, sizeof(Joint) * item.numJoints, skeleton + item.startJoint);
        }

        context.SetVertexBuffer(0, SelectVertexView(geometry, pass));
        context.SetIndexBuffer(geometry.ib);
        for (const auto& range : geometry.draws)
            context.DrawIndexed(range.primCount, range.startIndex, static_cast<int32_t>(range.baseVertex));
    }
}

void CpuRenderer::DrawMeshlets(GraphicsContext& context, const Scene& scene, const RenderScene& data,
    const RenderView& view, RenderPass pass) const
{
    using Slot = MeshletPipeline;
    const auto& draws = m_Draws[size_t(pass)];
    m_MeshletPipeline.Bind(context, data, *m_Meshlets, view);

    // SetDynamicSRV copies complete 16-byte blocks.
    std::vector<uint32_t> transforms(Math::AlignUp(draws.size(), 4));
    for (size_t i = 0; i < draws.size(); ++i)
        transforms[i] = data.items[draws[i].itemIndex].transformIndex;
    context.SetDynamicSRV(Slot::TransformIDs, transforms.size() * sizeof(uint32_t), transforms.data());
    context.SetBufferSRV(Slot::Joints, data.transforms.buffer);

    for (uint32_t first = 0; first < draws.size(); )
    {
        const auto& draw = draws[first];
        const auto& item = data.items[draw.itemIndex];
        const auto& mat = data.materials[item.materialIndex];
        const auto& geometry = m_Meshlets->geometries[item.geometryIndex];
        uint32_t end = first + 1;
        if (pass != RenderPass::Transparent && !scene.GetInstance(item.instanceIndex).GetModel()->hasSkin)
        {
            while (end < draws.size())
            {
                const auto& next = data.items[draws[end].itemIndex];
                if (draws[end].psoIndex != draw.psoIndex || item.geometryIndex != next.geometryIndex ||
                    item.materialIndex != next.materialIndex)
                    break;
                ++end;
            }
        }

        context.SetPipelineState(m_MeshletPipeline.Get(draw.psoIndex));
        context.SetBufferSRV(Slot::ModelData, *m_Meshlets->buffers[geometry.bufferIndex]);
        context.SetBufferSRV(Slot::Materials, data.materialBuffer, uint64_t(item.materialIndex) * sizeof(GpuMaterial));
        context.SetDescriptorTable(Slot::Textures, Renderer::TextureHandle(mat.textureTable));
        context.SetDescriptorTable(Slot::Samplers, Renderer::SamplerHandle(mat.samplerTable));
        if (item.numJoints)
        {
            const Joint* skeleton = scene.GetInstance(item.instanceIndex).GetSkeleton();
            context.SetDynamicSRV(Slot::Joints, sizeof(Joint) * item.numJoints, skeleton + item.startJoint);
        }

        for (uint32_t x = 0; x < geometry.data.meshletCount; )
        {
            const uint32_t width = std::min(65535u, geometry.data.meshletCount - x);
            const uint32_t limit = std::min(65535u, (1u << 22) / width);
            for (uint32_t y = first; y < end; )
            {
                const uint32_t height = std::min(limit, end - y);
                context.SetConstants(Slot::Constants, item.geometryIndex, x, y, mat.baseColorUV);
                context.DispatchMesh(width, height, 1);
                y += height;
            }
            x += width;
        }
        first = end;
    }
}

void CpuRenderer::Shutdown()
{
    for (auto& draws : m_Draws)
        draws.clear();
    m_Pipelines.clear();
    m_Indexed = nullptr;
    m_Meshlets = nullptr;
    m_MeshletPipeline.Shutdown();
}

void CpuRenderer::ShutdownDeviceResources()
{
    s_Pipelines.clear();
    s_PipelineIds.clear();
    s_Root.reset();
}
