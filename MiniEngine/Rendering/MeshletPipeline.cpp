#include "MeshletPipeline.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"

#include "CompiledShaders/DepthOnlyMS.h"
#include "CompiledShaders/CutoutDepthMS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1MS.h"
#include "CompiledShaders/DefaultNoTangentMS.h"
#include "CompiledShaders/DefaultNoUV1MS.h"
#include "CompiledShaders/DefaultMS.h"
#include "CompiledShaders/CutoutDepthPS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/DefaultNoTangentPS.h"
#include "CompiledShaders/DefaultNoUV1PS.h"
#include "CompiledShaders/DefaultPS.h"
#include "CompiledShaders/GpuDepthOnlyMS.h"
#include "CompiledShaders/GpuCutoutDepthMS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1MS.h"
#include "CompiledShaders/GpuDefaultNoTangentMS.h"
#include "CompiledShaders/GpuDefaultNoUV1MS.h"
#include "CompiledShaders/GpuDefaultMS.h"
#include "CompiledShaders/GpuCutoutDepthPS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/GpuDefaultNoTangentPS.h"
#include "CompiledShaders/GpuDefaultNoUV1PS.h"
#include "CompiledShaders/GpuDefaultPS.h"

namespace
{
    const D3D12_SHADER_BYTECODE MS[2][6] = {
        {
            {g_pDepthOnlyMS, sizeof(g_pDepthOnlyMS)},
            {g_pCutoutDepthMS, sizeof(g_pCutoutDepthMS)},
            {g_pDefaultNoTangentNoUV1MS, sizeof(g_pDefaultNoTangentNoUV1MS)},
            {g_pDefaultNoTangentMS, sizeof(g_pDefaultNoTangentMS)},
            {g_pDefaultNoUV1MS, sizeof(g_pDefaultNoUV1MS)},
            {g_pDefaultMS, sizeof(g_pDefaultMS)}
        },
        {
            {g_pGpuDepthOnlyMS, sizeof(g_pGpuDepthOnlyMS)},
            {g_pGpuCutoutDepthMS, sizeof(g_pGpuCutoutDepthMS)},
            {g_pGpuDefaultNoTangentNoUV1MS, sizeof(g_pGpuDefaultNoTangentNoUV1MS)},
            {g_pGpuDefaultNoTangentMS, sizeof(g_pGpuDefaultNoTangentMS)},
            {g_pGpuDefaultNoUV1MS, sizeof(g_pGpuDefaultNoUV1MS)},
            {g_pGpuDefaultMS, sizeof(g_pGpuDefaultMS)}
        }
    };
    const D3D12_SHADER_BYTECODE PS[2][6] = {
        {
            {},
            {g_pCutoutDepthPS, sizeof(g_pCutoutDepthPS)},
            {g_pDefaultNoTangentNoUV1PS, sizeof(g_pDefaultNoTangentNoUV1PS)},
            {g_pDefaultNoTangentPS, sizeof(g_pDefaultNoTangentPS)},
            {g_pDefaultNoUV1PS, sizeof(g_pDefaultNoUV1PS)},
            {g_pDefaultPS, sizeof(g_pDefaultPS)}
        },
        {
            {},
            {g_pGpuCutoutDepthPS, sizeof(g_pGpuCutoutDepthPS)},
            {g_pGpuDefaultNoTangentNoUV1PS, sizeof(g_pGpuDefaultNoTangentNoUV1PS)},
            {g_pGpuDefaultNoTangentPS, sizeof(g_pGpuDefaultNoTangentPS)},
            {g_pGpuDefaultNoUV1PS, sizeof(g_pGpuDefaultNoUV1PS)},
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
    constexpr auto ms = D3D12_SHADER_VISIBILITY_MESH;
    constexpr auto ps = D3D12_SHADER_VISIBILITY_PIXEL;
    root[Constants].InitAsConstants(0, indirect ? 1 : 4, ms, 3);
    root[Globals].InitAsConstantBuffer(1);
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
        root[Objects].InitAsBufferSRV(0, ms, 2);
        root[Groups].InitAsBufferSRV(3, ms, 3);
        root[Visible].InitAsBufferSRV(4, ms, 3);
        root[Indices].InitAsBufferSRV(5, ms, 3);
        root[Models].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, ms, 4);
        mask |= 1u << Models;
    }
    else
    {
        root[ModelData].InitAsBufferSRV(1, ms, 3);
        root[TransformIDs].InitAsBufferSRV(2, ms, 3);
        root[Joints].InitAsBufferSRV(20, ms);
    }
    root.Finalize(indirect ? L"Meshlet indirect" : L"Meshlet direct", D3D12_ROOT_SIGNATURE_FLAG_NONE, mask);
}

uint32_t MeshletPipeline::Resolve(const MeshPipelineKey& key, std::wstring& error)
{
    const auto found = m_Ids.find(key);
    if (found != m_Ids.end())
        return found->second;
    const uint32_t variant = key.shader == ShaderFamily::DepthOnly ? 0 :
        key.shader == ShaderFamily::CutoutDepth ? 1 : 2 + ColorShaderIndex(key.vertexFlags);
    MeshPSO pso(m_Indirect ? L"Meshlet indirect" : L"Meshlet direct");
    pso.SetRootSignature(*m_Root);
    ConfigureMeshState(pso, key);
    pso.SetPixelShader(PS[m_Indirect][variant]);
    const HRESULT hr = pso.FinalizeMesh(MS[m_Indirect][variant]);
    if (FAILED(hr))
    {
        error = L"ID3D12Device2::CreatePipelineState failed for Meshlet variant " + std::to_wstring(variant) +
            L", HRESULT " + std::to_wstring(hr);
        return kInvalidPipeline;
    }
    uint32_t id = 0;
    while (id < m_Pipelines.size() && m_Pipelines[id].GetPipelineStateObject() != pso.GetPipelineStateObject())
        ++id;
    if (id == m_Pipelines.size())
        m_Pipelines.push_back(pso);
    m_Ids.emplace(key, id);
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
}

void MeshletPipeline::Shutdown()
{
    m_Root.reset();
    m_Ids.clear();
    m_Pipelines.clear();
}
