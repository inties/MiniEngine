#pragma once

#include "MeshPipeline.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"
#include <map>

class MeshletPipeline
{
public:
    enum Slot { Constants, Globals, Transforms, Materials, Common, Textures, Samplers, GeometryTable,
        ModelData, Joints, DirectCount };
    enum IndirectSlot { Instances = ModelData, Models, Frustum, VerifyConstants, Records, IndirectCount };

    void Initialize(bool indirect);
    uint32_t Resolve(const MeshPipelineKey& key, std::wstring& error);
    void Bind(GraphicsContext& context, const RenderScene& scene, const MeshletGeometryResources& resources,
        const RenderView& view) const;
    uint32_t Find(const MeshPipelineKey& key) const
    {
        const auto it = m_Ids.find(key);
        return it == m_Ids.end() ? kInvalidPipeline : it->second;
    }
    const MeshPSO& Get(uint32_t id, bool cull = false, bool verify = false) const
    {
        return m_Pipelines[2 * verify + cull][id];
    }
    const RootSignature& Root() const { return *m_Root; }
    void Shutdown();

private:
    bool m_Indirect = false;
    std::unique_ptr<RootSignature> m_Root;
    std::map<MeshPipelineKey, uint32_t> m_Ids;
    std::vector<MeshPSO> m_Pipelines[4];
};
