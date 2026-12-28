#include "MeshletPipeline.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"

#include "CompiledShaders/CutoutDepthPS.h"
#include "CompiledShaders/DefaultNoTangentPS.h"
#include "CompiledShaders/DefaultPS.h"
#include "CompiledShaders/GpuCutoutDepthPS.h"
#include "CompiledShaders/GpuDefaultNoTangentPS.h"
#include "CompiledShaders/GpuDefaultPS.h"

#include "CompiledShaders/DirectMeshletAS.h"
#include "CompiledShaders/MeshletAS.h"
#include "CompiledShaders/VerifyMeshletAS.h"

#include "CompiledShaders/MeshletVariants.h"

namespace
{
    constexpr uint32_t IndirectStart = 2;
    const D3D12_SHADER_BYTECODE AS[] = {
        {}, {g_pDirectMeshletAS, sizeof(g_pDirectMeshletAS)},
        {}, {g_pMeshletAS, sizeof(g_pMeshletAS)}, {}, {g_pVerifyMeshletAS, sizeof(g_pVerifyMeshletAS)}
    };
    MeshPipelineKey LayoutKey(MeshPipelineKey key, uint32_t attributes)
    {
        if (key.shader != ShaderFamily::DepthOnly || (attributes & kHasSkin))
            key.vertexFlags = uint8_t(attributes);
        return key;
    }

    // The path order matches the six sets of entry points in Rendering.vcxproj.
#define BYTECODE(name) {g_p##name, sizeof(g_p##name)}
#define RIGID(name) BYTECODE(name##0), BYTECODE(name##1), BYTECODE(name##2), BYTECODE(name##3), \
    BYTECODE(name##4), BYTECODE(name##5), BYTECODE(name##6), BYTECODE(name##7)
#define SKIN(name) BYTECODE(name##8), BYTECODE(name##9), BYTECODE(name##10), BYTECODE(name##11), \
    BYTECODE(name##12), BYTECODE(name##13), BYTECODE(name##14), BYTECODE(name##15)
#define PATHS(pass) {RIGID(Direct##pass), SKIN(Direct##pass)}, {RIGID(DirectCull##pass)}, \
    {RIGID(All##pass)}, {RIGID(Cull##pass)}, {RIGID(VerifyAll##pass)}, {RIGID(VerifyCull##pass)}
    const D3D12_SHADER_BYTECODE RigidDepth[] = {BYTECODE(DirectDepth0), BYTECODE(DirectCullDepth0), BYTECODE(AllDepth0),
        BYTECODE(CullDepth0), BYTECODE(VerifyAllDepth0), BYTECODE(VerifyCullDepth0)};
    const D3D12_SHADER_BYTECODE SkinDepth[] = {SKIN(DirectDepth)};
    const D3D12_SHADER_BYTECODE Cutout[][16] = {PATHS(Cutout)};
    const D3D12_SHADER_BYTECODE Color[][16] = {PATHS(Color)};
#undef PATHS
#undef SKIN
#undef RIGID
#undef BYTECODE

    D3D12_SHADER_BYTECODE MeshShader(const MeshPipelineKey& key, uint32_t path)
    {
        static_assert(kHasTangent == 4 && kHasUV0 == 8 && kHasUV1 == 16 && kHasSkin == 32);
        const uint32_t layout = key.vertexFlags >> 2;
        if (key.shader == ShaderFamily::DepthOnly)
            return layout ? SkinDepth[layout - 8] : RigidDepth[path];
        if (key.shader == ShaderFamily::CutoutDepth)
            return Cutout[path][layout];
        return Color[path][layout];
    }

    const D3D12_SHADER_BYTECODE PS[2][4] = {
        {
            {},
            {g_pCutoutDepthPS, sizeof(g_pCutoutDepthPS)},
            {g_pDefaultNoTangentPS, sizeof(g_pDefaultNoTangentPS)},
            {g_pDefaultPS, sizeof(g_pDefaultPS)}
        },
        {
            {},
            {g_pGpuCutoutDepthPS, sizeof(g_pGpuCutoutDepthPS)},
            {g_pGpuDefaultNoTangentPS, sizeof(g_pGpuDefaultNoTangentPS)},
            {g_pGpuDefaultPS, sizeof(g_pGpuDefaultPS)}
        }
    };
}

void MeshletPipeline::Initialize(bool indirect)
{
    m_Indirect = indirect;
    const uint32_t count = indirect ? uint32_t(IndirectCount) : uint32_t(DirectCount);
    m_Root = std::make_unique<RootSignature>(count, 3);
    auto& root = *m_Root;
    Renderer::InitModelSamplers(root);
    constexpr auto ms = D3D12_SHADER_VISIBILITY_ALL;
    constexpr auto ps = D3D12_SHADER_VISIBILITY_PIXEL;
    root[Constants].InitAsConstants(0, indirect ? 5 : 4, ms, 3);
    root[Globals].InitAsConstantBuffer(1);
    root[Frustum].InitAsConstantBuffer(2, D3D12_SHADER_VISIBILITY_AMPLIFICATION, 3);
    root[Transforms].InitAsBufferSRV(1, ms, 2);
    root[Materials].InitAsBufferSRV(3, indirect ? D3D12_SHADER_VISIBILITY_ALL : ps, 2);
    root[GeometryTable].InitAsBufferSRV(0, ms, 3);
    root[Common].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, Renderer::kCommonTextureCount, ps);
    const uint32_t length = indirect ? UINT_MAX : uint32_t(kNumTextures);
    root[Textures].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, length, ps, indirect ? 1 : 0);
    root[Samplers].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, length, ps, indirect ? 1 : 0);
    uint32_t mask = (1u << Textures) | (1u << Samplers) | (1u << Common);
    if (indirect)
    {
        root[Instances].InitAsBufferSRV(2, ms, 2);
        root[VerifyConstants].InitAsConstants(3, 2, ms, 3);
        root[Records].InitAsBufferUAV(0, ms, 3);
        root[Models].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, ms, 4);
        mask |= 1u << Models;
    }
    else
    {
        root[ModelData].InitAsBufferSRV(1, ms, 3);
        root[Joints].InitAsBufferSRV(20, D3D12_SHADER_VISIBILITY_MESH);
    }
    root.Finalize(indirect ? L"Meshlet indirect" : L"Meshlet direct", D3D12_ROOT_SIGNATURE_FLAG_NONE, mask);
}

uint32_t MeshletPipeline::Find(MeshPipelineKey key, uint32_t attributes) const
{
    const auto it = m_Ids.find(LayoutKey(key, attributes));
    return it == m_Ids.end() ? kInvalidPipeline : it->second;
}

uint32_t MeshletPipeline::Resolve(MeshPipelineKey key, uint32_t attributes, std::wstring& error, bool directCull)
{
    key = LayoutKey(key, attributes);
    const uint32_t id = m_Ids.try_emplace(key, uint32_t(m_Ids.size())).first->second;
    const uint32_t first = directCull ? 1 : 0;
    if (id < m_Pipelines[first].size() && Get(id, directCull).GetPipelineStateObject())
        return id;
    const uint32_t variant = key.shader == ShaderFamily::DepthOnly ? 0 :
        key.shader == ShaderFamily::CutoutDepth ? 1 : 2 + ((key.vertexFlags & kHasTangent) != 0);
    const uint32_t end = m_Indirect ? 4 : first + 1;
    for (uint32_t i = first; i < end; ++i)
    {
        GraphicsPSO pso(m_Indirect ? L"Meshlet indirect" : L"Meshlet direct");
        pso.SetRootSignature(*m_Root);
        ConfigureMeshState(pso, key);
        pso.SetPixelShader(PS[m_Indirect][variant]);
        const uint32_t path = m_Indirect ? IndirectStart + i : i;
        const HRESULT hr = pso.FinalizeMesh(MeshShader(key, path), AS[path]);
        if (FAILED(hr))
        {
            error = L"Could not create Meshlet pipeline " + std::to_wstring(i) +
                L", variant " + std::to_wstring(variant) + L", HRESULT " + std::to_wstring(hr);
            return kInvalidPipeline;
        }
        auto& pipelines = m_Pipelines[i];
        if (id >= pipelines.size())
            pipelines.resize(id + 1);
        pipelines[id] = pso;
    }
    return id;
}

void MeshletPipeline::Bind(GraphicsContext& context, const RenderScene& scene, const MeshletGeometryResources& resources,
    const RenderView& view) const
{
    context.SetRootSignature(*m_Root);
    Renderer::BindSceneHeaps(context);
    context.SetDynamicConstantBufferView(Globals, sizeof(view.globals), &view.globals);
    context.SetDescriptorTable(Common, Renderer::TextureHandle(0));
    context.SetBufferSRV(Transforms, scene.transforms.buffer);
    context.SetBufferSRV(GeometryTable, resources.table);
    if (m_Indirect)
    {
        context.SetBufferSRV(Materials, scene.materialBuffer);
        context.SetDescriptorTable(Textures, Renderer::TextureHandle(Renderer::kCommonTextureCount));
        context.SetDescriptorTable(Samplers, Renderer::SamplerHandle(0));
        context.SetDescriptorTable(Models, Renderer::TextureHandle(resources.firstSRV));
    }
    else
    {
        CullConstants constants = {};
        constants.SetView(view.camera);
        context.SetDynamicConstantBufferView(Frustum, sizeof(constants), &constants);
    }
}

void MeshletPipeline::Shutdown()
{
    m_Root.reset();
    m_Ids.clear();
    for (auto& pipelines : m_Pipelines)
        pipelines.clear();
}
