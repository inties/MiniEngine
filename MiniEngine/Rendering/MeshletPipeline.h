#pragma once

#include "MeshPipeline.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"
#include <map>

class MeshletPipeline
{
public:
    enum Slot { Constants, Globals, Transforms, Materials, Common, Textures, Samplers, GeometryTable,
        ModelData, TransformIDs, Joints, DirectCount };
    enum IndirectSlot { Objects = ModelData, Groups, Visible, Indices, Models, IndirectCount };

    void Initialize(bool indirect);
    uint32_t Resolve(const MeshPipelineKey& key, std::wstring& error);
    void Bind(GraphicsContext& context, const RenderScene& scene, const MeshletGeometryResources& resources,
        const RenderView& view) const;
    uint32_t Find(const MeshPipelineKey& key) const
    {
        const auto it = m_Ids.find(key);
        return it == m_Ids.end() ? kInvalidPipeline : it->second;
    }
    const MeshPSO& Get(uint32_t id) const { return m_Pipelines[id]; }
    void Shutdown();

private:
    bool m_Indirect = false;
    std::unique_ptr<RootSignature> m_Root;
    std::map<MeshPipelineKey, uint32_t> m_Ids;
    std::vector<MeshPSO> m_Pipelines;
};
