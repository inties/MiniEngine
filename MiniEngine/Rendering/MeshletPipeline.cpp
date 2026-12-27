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

#include "CompiledShaders/MeshletAS.h"
#include "CompiledShaders/VerifyMeshletAS.h"
#include "CompiledShaders/CullDepthOnlyMS.h"
#include "CompiledShaders/CullCutoutDepthMS.h"
#include "CompiledShaders/CullDefaultNoTangentNoUV1MS.h"
#include "CompiledShaders/CullDefaultNoTangentMS.h"
#include "CompiledShaders/CullDefaultNoUV1MS.h"
#include "CompiledShaders/CullDefaultMS.h"
#include "CompiledShaders/VerifyDepthOnlyMS.h"
#include "CompiledShaders/VerifyCutoutDepthMS.h"
#include "CompiledShaders/VerifyDefaultNoTangentNoUV1MS.h"
#include "CompiledShaders/VerifyDefaultNoTangentMS.h"
#include "CompiledShaders/VerifyDefaultNoUV1MS.h"
#include "CompiledShaders/VerifyDefaultMS.h"
#include "CompiledShaders/VerifyCullDepthOnlyMS.h"
#include "CompiledShaders/VerifyCullCutoutDepthMS.h"
#include "CompiledShaders/VerifyCullDefaultNoTangentNoUV1MS.h"
#include "CompiledShaders/VerifyCullDefaultNoTangentMS.h"
#include "CompiledShaders/VerifyCullDefaultNoUV1MS.h"
#include "CompiledShaders/VerifyCullDefaultMS.h"

namespace
{
    const D3D12_SHADER_BYTECODE AS[4] = {
        {}, {g_pMeshletAS, sizeof(g_pMeshletAS)}, {}, {g_pVerifyMeshletAS, sizeof(g_pVerifyMeshletAS)}
    };
    const D3D12_SHADER_BYTECODE MS[5][6] = {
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
        },
        {
            {g_pCullDepthOnlyMS, sizeof(g_pCullDepthOnlyMS)},
            {g_pCullCutoutDepthMS, sizeof(g_pCullCutoutDepthMS)},
            {g_pCullDefaultNoTangentNoUV1MS, sizeof(g_pCullDefaultNoTangentNoUV1MS)},
            {g_pCullDefaultNoTangentMS, sizeof(g_pCullDefaultNoTangentMS)},
            {g_pCullDefaultNoUV1MS, sizeof(g_pCullDefaultNoUV1MS)},
            {g_pCullDefaultMS, sizeof(g_pCullDefaultMS)}
        },
        {
            {g_pVerifyDepthOnlyMS, sizeof(g_pVerifyDepthOnlyMS)},
            {g_pVerifyCutoutDepthMS, sizeof(g_pVerifyCutoutDepthMS)},
            {g_pVerifyDefaultNoTangentNoUV1MS, sizeof(g_pVerifyDefaultNoTangentNoUV1MS)},
            {g_pVerifyDefaultNoTangentMS, sizeof(g_pVerifyDefaultNoTangentMS)},
            {g_pVerifyDefaultNoUV1MS, sizeof(g_pVerifyDefaultNoUV1MS)},
            {g_pVerifyDefaultMS, sizeof(g_pVerifyDefaultMS)}
        },
        {
            {g_pVerifyCullDepthOnlyMS, sizeof(g_pVerifyCullDepthOnlyMS)},
            {g_pVerifyCullCutoutDepthMS, sizeof(g_pVerifyCullCutoutDepthMS)},
            {g_pVerifyCullDefaultNoTangentNoUV1MS, sizeof(g_pVerifyCullDefaultNoTangentNoUV1MS)},
            {g_pVerifyCullDefaultNoTangentMS, sizeof(g_pVerifyCullDefaultNoTangentMS)},
            {g_pVerifyCullDefaultNoUV1MS, sizeof(g_pVerifyCullDefaultNoUV1MS)},
            {g_pVerifyCullDefaultMS, sizeof(g_pVerifyCullDefaultMS)}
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
    const auto ms = indirect ? D3D12_SHADER_VISIBILITY_ALL : D3D12_SHADER_VISIBILITY_MESH;
    constexpr auto ps = D3D12_SHADER_VISIBILITY_PIXEL;
    root[Constants].InitAsConstants(0, indirect ? 5 : 4, ms, 3);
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
        root[Instances].InitAsBufferSRV(2, ms, 2);
        root[Frustum].InitAsConstantBuffer(2, D3D12_SHADER_VISIBILITY_AMPLIFICATION, 3);
        root[VerifyConstants].InitAsConstants(3, 2, ms, 3);
        root[Records].InitAsBufferUAV(0, ms, 3);
        root[Models].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, ms, 4);
        mask |= 1u << Models;
    }
    else
    {
        root[ModelData].InitAsBufferSRV(1, ms, 3);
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
    const uint32_t id = uint32_t(m_Pipelines[0].size());
    const uint32_t count = m_Indirect ? 4 : 1;
    for (uint32_t i = 0; i < count; ++i)
    {
        MeshPSO pso(m_Indirect ? L"Meshlet indirect" : L"Meshlet direct");
        pso.SetRootSignature(*m_Root);
        ConfigureMeshState(pso, key);
        pso.SetPixelShader(PS[m_Indirect][variant]);
        const HRESULT hr = pso.FinalizeMesh(MS[m_Indirect ? i + 1 : 0][variant], AS[i]);
        if (FAILED(hr))
        {
            error = L"Could not create Meshlet pipeline " + std::to_wstring(i) +
                L", variant " + std::to_wstring(variant) + L", HRESULT " + std::to_wstring(hr);
            return kInvalidPipeline;
        }
        m_Pipelines[i].push_back(pso);
    }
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
    for (auto& pipelines : m_Pipelines)
        pipelines.clear();
}
