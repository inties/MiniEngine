#include "MeshPipeline.h"

#include "../Core/BufferManager.h"
#include "../Core/GraphicsCommon.h"
#include "../Core/PipelineState.h"

using namespace Graphics;

bool SelectPipeline(RenderPass pass, bool separateZ, uint32_t attributeFlags,
    const RenderMaterial& material, MeshPipelineKey& key)
{
    const bool blend = material.alpha == AlphaMode::Blend;
    const bool cutout = material.alpha == AlphaMode::Mask;
    const bool depthOnly = pass == RenderPass::Depth || pass == RenderPass::Shadow;
    if (pass == RenderPass::Count || blend != (pass == RenderPass::Transparent) ||
        (pass == RenderPass::Depth && !separateZ && !cutout))
        return false;

    key = {pass, static_cast<uint8_t>(attributeFlags), ShaderFamily::Default, DepthMode::Write, material.twoSided};
    if (depthOnly)
    {
        key.vertexFlags &= kHasPosition | kHasSkin;
        key.shader = cutout ? ShaderFamily::CutoutDepth : ShaderFamily::DepthOnly;
        key.twoSided = cutout;
    }
    else if (blend)
    {
        key.depth = DepthMode::ReadOnly;
    }
    else if (separateZ || cutout)
    {
        key.depth = DepthMode::Equal;
    }
    return true;
}

void ConfigureMeshState(GraphicsPSO& pso, const MeshPipelineKey& key)
{
    const bool color = key.shader == ShaderFamily::Default;
    const bool shadow = key.pass == RenderPass::Shadow;
    pso.SetPrimitiveTopologyType(D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE);
    pso.SetRasterizerState(shadow ? (key.twoSided ? RasterizerShadowTwoSided : RasterizerShadow) :
        (key.twoSided ? RasterizerTwoSided : RasterizerDefault));
    pso.SetBlendState(key.pass == RenderPass::Transparent ? BlendPreMultiplied : BlendDisable);
    pso.SetDepthStencilState(key.depth == DepthMode::Write ? DepthStateReadWrite :
        key.depth == DepthMode::Equal ? DepthStateTestEqual : DepthStateReadOnly);

    const DXGI_FORMAT depthFormat = shadow ? g_ShadowBuffer.GetFormat() : g_SceneDepthBuffer.GetFormat();
    if (color)
        pso.SetRenderTargetFormat(g_SceneColorBuffer.GetFormat(), depthFormat);
    else
        pso.SetDepthTargetFormat(depthFormat);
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

const D3D12_VERTEX_BUFFER_VIEW& SelectVertexView(const IndexedGeometry& geometry, RenderPass pass)
{
    return (pass == RenderPass::Depth || pass == RenderPass::Shadow) ? geometry.depthVB : geometry.colorVB;
}
