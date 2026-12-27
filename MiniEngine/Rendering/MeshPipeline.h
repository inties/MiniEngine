#pragma once

#include "RenderScene.h"

#include <tuple>

class GraphicsPSO;

enum class ShaderFamily { DepthOnly, CutoutDepth, Default };
enum class DepthMode { Write, Equal, ReadOnly };

struct MeshPipelineKey
{
    RenderPass pass;
    uint8_t vertexFlags;
    ShaderFamily shader;
    DepthMode depth;
    bool twoSided;

    bool operator<(const MeshPipelineKey& rhs) const
    {
        return std::tie(pass, vertexFlags, shader, depth, twoSided) <
            std::tie(rhs.pass, rhs.vertexFlags, rhs.shader, rhs.depth, rhs.twoSided);
    }
};

bool SelectPipeline(RenderPass pass, bool separateZ, uint32_t attributeFlags,
    const RenderMaterial& material, MeshPipelineKey& key);
void ConfigureMeshState(GraphicsPSO& pso, const MeshPipelineKey& key);
void ConfigureIndexedLayout(GraphicsPSO& pso, const MeshPipelineKey& key);
const D3D12_VERTEX_BUFFER_VIEW& SelectVertexView(const IndexedGeometry& geometry, RenderPass pass);

inline uint32_t ColorShaderIndex(uint8_t flags)
{
    return ((flags & kHasTangent) != 0 ? 2u : 0u) | ((flags & kHasUV1) != 0 ? 1u : 0u);
}
