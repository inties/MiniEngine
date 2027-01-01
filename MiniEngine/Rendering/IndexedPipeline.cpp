#include "IndexedPipeline.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"

#include <algorithm>

#include "CompiledShaders/DefaultVS.h"
#include "CompiledShaders/DefaultNoUV1VS.h"
#include "CompiledShaders/DefaultNoTangentVS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1VS.h"
#include "CompiledShaders/DefaultSkinVS.h"
#include "CompiledShaders/DefaultNoUV1SkinVS.h"
#include "CompiledShaders/DefaultNoTangentSkinVS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1SkinVS.h"
#include "CompiledShaders/DepthOnlyVS.h"
#include "CompiledShaders/DepthOnlySkinVS.h"
#include "CompiledShaders/CutoutDepthVS.h"
#include "CompiledShaders/CutoutDepthSkinVS.h"
#include "CompiledShaders/GpuDepthOnlyVS.h"
#include "CompiledShaders/GpuCutoutDepthVS.h"
#include "CompiledShaders/GpuDefaultVS.h"
#include "CompiledShaders/GpuDefaultNoUV1VS.h"
#include "CompiledShaders/GpuDefaultNoTangentVS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1VS.h"

IndexedPipeline IndexedPipeline::Direct(false);
IndexedPipeline IndexedPipeline::Indirect(true);

namespace
{
    void SetDirectVertexShader(GraphicsPSO& pso, const MeshPipelineKey& key)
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
        const uint32_t variant = ColorShaderIndex(key.vertexFlags);
        pso.SetVertexShader(colorVS[skin][variant]);
    }

    void SetIndirectVertexShader(GraphicsPSO& pso, const MeshPipelineKey& key)
    {
        if (key.shader == ShaderFamily::DepthOnly)
        {
            pso.SetVertexShader(g_pGpuDepthOnlyVS, sizeof(g_pGpuDepthOnlyVS));
        }
        else if (key.shader == ShaderFamily::CutoutDepth)
        {
            pso.SetVertexShader(g_pGpuCutoutDepthVS, sizeof(g_pGpuCutoutDepthVS));
        }
        else
        {
            const D3D12_SHADER_BYTECODE vertex[4] = {
                {g_pGpuDefaultNoTangentNoUV1VS, sizeof(g_pGpuDefaultNoTangentNoUV1VS)},
                {g_pGpuDefaultNoTangentVS, sizeof(g_pGpuDefaultNoTangentVS)},
                {g_pGpuDefaultNoUV1VS, sizeof(g_pGpuDefaultNoUV1VS)},
                {g_pGpuDefaultVS, sizeof(g_pGpuDefaultVS)},
            };
            const uint32_t variant = ColorShaderIndex(key.vertexFlags);
            pso.SetVertexShader(vertex[variant]);
        }
    }

    void ConfigureIndexedLayout(GraphicsPSO& pso, const MeshPipelineKey& key)
    {
        D3D12_INPUT_ELEMENT_DESC layout[7];
        uint32_t count = 0;
        const auto add = [&](const char* semantic, DXGI_FORMAT format, uint32_t slot = 0, uint32_t index = 0)
        {
            layout[count++] = {semantic, index, format, slot, D3D12_APPEND_ALIGNED_ELEMENT,
                D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
        };
        add("POSITION", DXGI_FORMAT_R32G32B32_FLOAT);
        if (key.shader == ShaderFamily::Default)
        {
            add("NORMAL", DXGI_FORMAT_R10G10B10A2_UNORM);
            if (key.vertexFlags & kHasTangent)
                add("TANGENT", DXGI_FORMAT_R10G10B10A2_UNORM);
            add("TEXCOORD", DXGI_FORMAT_R16G16_FLOAT, (key.vertexFlags & kHasUV0) ? 0u : 1u);
            if (key.vertexFlags & kHasUV1)
                add("TEXCOORD", DXGI_FORMAT_R16G16_FLOAT, 0, 1);
        }
        else if (key.shader == ShaderFamily::CutoutDepth)
        {
            add("TEXCOORD", DXGI_FORMAT_R16G16_FLOAT);
        }
        if (key.vertexFlags & kHasSkin)
        {
            add("BLENDINDICES", DXGI_FORMAT_R16G16B16A16_UINT);
            add("BLENDWEIGHT", DXGI_FORMAT_R16G16B16A16_UNORM);
        }
        pso.SetInputLayout(count, layout);
    }
}

const D3D12_VERTEX_BUFFER_VIEW& SelectVertexView(const IndexedGeometry& geometry, RenderPass pass)
{
    return (pass == RenderPass::Depth || pass == RenderPass::Shadow) ? geometry.depthVB : geometry.colorVB;
}

void IndexedPipeline::Initialize()
{
    if (m_Root)
        return;

    if (m_Indirect)
    {
        m_Root = std::make_unique<RootSignature>(kNumGpuGraphicsRootBindings, 3);
        Renderer::InitModelSamplers(*m_Root);
        (*m_Root)[kGpuVisibleBase].InitAsConstants(0, 1, D3D12_SHADER_VISIBILITY_VERTEX, 0);
        (*m_Root)[kGpuGlobalCBV].InitAsConstantBuffer(1, D3D12_SHADER_VISIBILITY_ALL, 0);
        (*m_Root)[kGpuObjectsSRV].InitAsBufferSRV(0, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*m_Root)[kGpuTransformsSRV].InitAsBufferSRV(1, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*m_Root)[kGpuVisibleIDsSRV].InitAsBufferSRV(2, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*m_Root)[kGpuMaterialsSRV].InitAsBufferSRV(3, D3D12_SHADER_VISIBILITY_PIXEL, 2);
        (*m_Root)[kGpuTexturesTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 1);
        (*m_Root)[kGpuSamplersTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, UINT_MAX, D3D12_SHADER_VISIBILITY_PIXEL, 1);
        (*m_Root)[kGpuCommonSRVsTable].InitAsDescriptorRange(
            D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, Renderer::kCommonTextureCount, D3D12_SHADER_VISIBILITY_PIXEL, 0);

        constexpr uint32_t kDirectTableMask =
            (1u << kGpuTexturesTable) | (1u << kGpuSamplersTable) | (1u << kGpuCommonSRVsTable);
        m_Root->Finalize(
            L"GpuDrivenGraphicsRootSig",
            D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            kDirectTableMask);
    }
    else
    {
        m_Root = std::make_unique<RootSignature>(kSlotCount, 3);
        Renderer::InitModelSamplers(*m_Root);
        (*m_Root)[kGlobals].InitAsConstantBuffer(1);
        (*m_Root)[kTransform].InitAsBufferSRV(1, D3D12_SHADER_VISIBILITY_VERTEX, 2);
        (*m_Root)[kMaterial].InitAsBufferSRV(3, D3D12_SHADER_VISIBILITY_PIXEL, 2);
        (*m_Root)[kTextures].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 0, kNumTextures, D3D12_SHADER_VISIBILITY_PIXEL);
        (*m_Root)[kSamplers].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 0, kNumTextures, D3D12_SHADER_VISIBILITY_PIXEL);
        (*m_Root)[kCommon].InitAsDescriptorRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 10, Renderer::kCommonTextureCount, D3D12_SHADER_VISIBILITY_PIXEL);
        (*m_Root)[kJoints].InitAsBufferSRV(20, D3D12_SHADER_VISIBILITY_VERTEX);
        m_Root->Finalize(L"CPU mesh root", D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            (1u << kTextures) | (1u << kSamplers) | (1u << kCommon));
    }
}

uint32_t IndexedPipeline::Resolve(MeshPipelineKey key)
{
    if (key.shader != ShaderFamily::Default)
        key.vertexFlags &= kHasPosition | kHasSkin;

    const auto cached = m_PipelineIds.find(key);
    if (cached != m_PipelineIds.end())
        return cached->second;

    GraphicsPSO pso(m_Indirect ? L"GPU mesh" : L"CPU mesh");
    pso.SetRootSignature(*m_Root);
    ConfigureMeshState(pso, key);
    ConfigureIndexedLayout(pso, key);
    if (m_Indirect)
        SetIndirectVertexShader(pso, key);
    else
        SetDirectVertexShader(pso, key);
    pso.SetPixelShader(SelectPixelShader(key, m_Indirect));
    pso.Finalize();
    if (pso.GetPipelineStateObject() == nullptr)
        return kInvalidPipeline;

    const auto existing = std::find_if(m_Pipelines.begin(), m_Pipelines.end(), [&](const GraphicsPSO& entry)
    {
        return entry.GetPipelineStateObject() == pso.GetPipelineStateObject();
    });
    const uint32_t id = static_cast<uint32_t>(existing - m_Pipelines.begin());
    if (existing == m_Pipelines.end())
        m_Pipelines.push_back(std::move(pso));
    m_PipelineIds.emplace(key, id);
    return id;
}

void IndexedPipeline::BindDirect(GraphicsContext& context, const RenderView& view) const
{
    context.SetRootSignature(*m_Root);
    Renderer::BindSceneHeaps(context);
    context.SetDynamicConstantBufferView(kGlobals, sizeof(view.globals), &view.globals);
    context.SetDescriptorTable(kCommon, Renderer::TextureHandle(0));
    context.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context.SetVertexBuffer(1, D3D12_VERTEX_BUFFER_VIEW{});
}

void IndexedPipeline::BindIndirect(GraphicsContext& context, const RenderScene& data, const RenderView& view,
    const GpuBuffer& objects, const GpuBuffer& visible) const
{
    context.SetRootSignature(*m_Root);
    Renderer::BindSceneHeaps(context);
    context.SetDescriptorTable(kGpuTexturesTable, Renderer::TextureHandle(Renderer::kCommonTextureCount));
    context.SetDescriptorTable(kGpuSamplersTable, Renderer::SamplerHandle(0));
    context.SetDescriptorTable(kGpuCommonSRVsTable, Renderer::TextureHandle(0));
    context.SetDynamicConstantBufferView(kGpuGlobalCBV, sizeof(view.globals), &view.globals);
    context.SetBufferSRV(kGpuObjectsSRV, objects);
    context.SetBufferSRV(kGpuTransformsSRV, data.transforms.buffer);
    context.SetBufferSRV(kGpuVisibleIDsSRV, visible);
    context.SetBufferSRV(kGpuMaterialsSRV, data.materialBuffer);
    context.SetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context.SetVertexBuffer(1, D3D12_VERTEX_BUFFER_VIEW{});
}

void IndexedPipeline::Shutdown()
{
    m_Pipelines.clear();
    m_PipelineIds.clear();
    m_Root.reset();
}
