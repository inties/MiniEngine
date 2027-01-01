#include "MeshPipeline.h"

#include "../Core/BufferManager.h"
#include "../Core/GraphicsCommon.h"
#include "../Core/PipelineState.h"

#include "CompiledShaders/CutoutDepthPS.h"
#include "CompiledShaders/DefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/DefaultNoTangentPS.h"
#include "CompiledShaders/DefaultNoUV1PS.h"
#include "CompiledShaders/DefaultPS.h"
#include "CompiledShaders/GpuCutoutDepthPS.h"
#include "CompiledShaders/GpuDefaultNoTangentNoUV1PS.h"
#include "CompiledShaders/GpuDefaultNoTangentPS.h"
#include "CompiledShaders/GpuDefaultNoUV1PS.h"
#include "CompiledShaders/GpuDefaultPS.h"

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

D3D12_SHADER_BYTECODE SelectPixelShader(const MeshPipelineKey& key, bool indirect)
{
    static const D3D12_SHADER_BYTECODE PS[2][6] = {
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
    const uint32_t variant = key.shader == ShaderFamily::DepthOnly ? 0 :
        key.shader == ShaderFamily::CutoutDepth ? 1 : 2 + ColorShaderIndex(key.vertexFlags);
    return PS[indirect][variant];
}
