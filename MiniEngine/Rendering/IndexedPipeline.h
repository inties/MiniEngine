#pragma once

#include "MeshPipeline.h"
#include "../Core/PipelineState.h"
#include "../Core/RootSignature.h"

#include <map>

// Device lifetime. Direct draws and indirect commands use distinct root signatures and ID spaces.
class IndexedPipeline
{
public:
    enum DirectSlot { kGlobals, kTransform, kMaterial, kTextures, kSamplers, kCommon, kJoints, kSlotCount };
    enum GpuGraphicsRootBindings
    {
        kGpuVisibleBase = 0,
        kGpuGlobalCBV = 1,
        kGpuObjectsSRV = 2,
        kGpuTransformsSRV = 3,
        kGpuVisibleIDsSRV = 4,
        kGpuMaterialsSRV = 5,
        kGpuTexturesTable = 6,
        kGpuSamplersTable = 7,
        kGpuCommonSRVsTable = 8,

        kNumGpuGraphicsRootBindings
    };

    static IndexedPipeline Direct;
    static IndexedPipeline Indirect;

    void Initialize();
    uint32_t Resolve(MeshPipelineKey key);
    const GraphicsPSO& Get(uint32_t id) const { return m_Pipelines[id]; }
    const RootSignature& Root() const { return *m_Root; }
    void BindDirect(GraphicsContext& context, const RenderView& view) const;
    void BindIndirect(GraphicsContext& context, const RenderScene& data, const RenderView& view,
        const GpuBuffer& objects, const GpuBuffer& visible) const;
    void Shutdown();

private:
    explicit IndexedPipeline(bool indirect) : m_Indirect(indirect) {}
    const bool m_Indirect;
    std::unique_ptr<RootSignature> m_Root;
    std::map<MeshPipelineKey, uint32_t> m_PipelineIds;
    std::vector<GraphicsPSO> m_Pipelines;
};

const D3D12_VERTEX_BUFFER_VIEW& SelectVertexView(const IndexedGeometry& geometry, RenderPass pass);
