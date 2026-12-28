#pragma once

#include "MeshPipeline.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"
#include <map>

class MeshletPipeline
{
public:
    enum Slot { Constants, Globals, Transforms, Materials, Common, Textures, Samplers, GeometryTable,
        ModelData, Joints, Frustum, DirectCount };
    enum IndirectSlot { Instances = ModelData, Models, VerifyConstants = Frustum + 1, Records, IndirectCount };

    void Initialize(bool indirect);
    uint32_t Resolve(MeshPipelineKey key, uint32_t attributes, std::wstring& error, bool directCull = false);
    void Bind(GraphicsContext& context, const RenderScene& scene, const MeshletGeometryResources& resources,
        const RenderView& view) const;
    uint32_t Find(MeshPipelineKey key, uint32_t attributes) const;
    const GraphicsPSO& Get(uint32_t id, bool cull = false, bool verify = false) const
    {
        return m_Pipelines[2 * verify + cull][id];
    }
    const RootSignature& Root() const { return *m_Root; }
    void Shutdown();

private:
    bool m_Indirect = false;
    std::unique_ptr<RootSignature> m_Root;
    std::map<MeshPipelineKey, uint32_t> m_Ids;
    std::vector<GraphicsPSO> m_Pipelines[4];
};
