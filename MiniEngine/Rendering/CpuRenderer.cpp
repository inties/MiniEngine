#include "CpuRenderer.h"

#include "IndexedPipeline.h"
#include "Renderer.h"
#include "../Core/CommandContext.h"
#include "../Scene/Scene.h"

#include <algorithm>
#include <map>

bool CpuRenderer::Initialize(const RenderScene& data, const IndexedGeometryResources& geometry, std::wstring& error)
{
    m_Geometry = GeometryPipeline::Indexed;
    m_Indexed = &geometry;
    IndexedPipeline::Direct.Initialize();
    return PreparePipelines(data, error);
}

bool CpuRenderer::Initialize(const RenderScene& data, const MeshletGeometryResources& geometry, std::wstring& error)
{
    m_Geometry = GeometryPipeline::Meshlet;
    m_Meshlets = &geometry;
    m_MeshletPipeline.Initialize(false);
    return PreparePipelines(data, error);
}

bool CpuRenderer::PreparePipelines(const RenderScene& data, std::wstring& error)
{
    const bool meshlet = m_Geometry == GeometryPipeline::Meshlet;
    // Keep the first-seen Indexed variant order for equal-distance blending.
    std::map<MeshPipelineKey, uint32_t> transparentOrder;
    m_Pipelines.resize(data.items.size());
    for (size_t i = 0; i < data.items.size(); ++i)
    {
        const RenderItem& item = data.items[i];
        const auto& geometry = data.geometries[item.geometryIndex];
        const RenderMaterial& material = data.materials[item.materialIndex];
        CpuItemPipelines& pipelines = m_Pipelines[i];
        const auto prepare = [&](RenderPass pass, bool separateZ, uint32_t& id)
        {
            MeshPipelineKey key;
            if (!SelectPipeline(pass, separateZ, geometry.attributeFlags, material, key))
                return true;
            id = meshlet ? m_MeshletPipeline.Resolve(key, error) : IndexedPipeline::Direct.Resolve(key);
            if (pass == RenderPass::Transparent)
                pipelines.transparentOrder = meshlet ?
                    transparentOrder.emplace(key, uint32_t(transparentOrder.size())).first->second : id;
            return id != kInvalidPipeline;
        };
        if (!prepare(RenderPass::Depth, true, pipelines.depthWithPrepass) ||
            !prepare(RenderPass::Depth, false, pipelines.depthWithoutPrepass) ||
            !prepare(RenderPass::Shadow, true, pipelines.shadow) ||
            !prepare(RenderPass::Opaque, false, pipelines.opaqueWrite) ||
            !prepare(RenderPass::Opaque, true, pipelines.opaqueEqual) ||
            !prepare(RenderPass::Transparent, true, pipelines.transparent))
        {
            error += L" Could not create a direct draw pipeline for render item " + std::to_wstring(i) + L".";
            Shutdown();
            return false;
        }
    }
    return true;
}

void CpuRenderer::Prepare(const Scene& scene, const RenderScene& data, const RenderView& view,
    const FrameOptions& options, const std::vector<uint32_t>& directOnly)
{
    const bool shadow = view.id == ViewId::Shadow;
    constexpr RenderPass mainPasses[] = {RenderPass::Depth, RenderPass::Opaque, RenderPass::Transparent};
    const RenderPass shadowPass = RenderPass::Shadow;
    const RenderPass* passes = shadow ? &shadowPass : mainPasses;
    const size_t count = shadow ? 1u : sizeof(mainPasses) / sizeof(mainPasses[0]);
    for (size_t p = 0; p < count; ++p)
        m_Draws[size_t(passes[p])].clear();

    const auto intersect = m_Geometry == GeometryPipeline::Meshlet ? IntersectMeshletSphere : IntersectMeshSphere;
    const auto collect = [&](uint32_t i)
    {
        const RenderItem& item = data.items[i];
        const auto& geometry = data.geometries[item.geometryIndex];
        const CpuItemPipelines& pipelines = m_Pipelines[i];
        const uint32_t active[] = {
            options.separateZ ? pipelines.depthWithPrepass : pipelines.depthWithoutPrepass,
            options.needColor ? (options.separateZ ? pipelines.opaqueEqual : pipelines.opaqueWrite) : kInvalidPipeline,
            pipelines.shadow,
            options.needColor ? pipelines.transparent : kInvalidPipeline,
        };
        if (std::none_of(passes, passes + count, [&](RenderPass pass) { return active[size_t(pass)] != kInvalidPipeline; }))
            return;

        const uint32_t node = item.transformIndex - data.transforms.base[item.instanceIndex];
        const auto& world = scene.GetInstance(item.instanceIndex).GetNodeWorldTransforms()[node];
        float distance;
        if (!intersect(Math::BoundingSphere(geometry.localSphere), world, Math::AffineTransform(view.camera.GetViewMatrix()),
            view.camera.GetViewSpaceFrustum(), &distance))
            return;

        for (size_t p = 0; p < count; ++p)
        {
            const size_t pass = size_t(passes[p]);
            if (active[pass] != kInvalidPipeline)
                m_Draws[pass].push_back({i, active[pass], distance});
        }
    };

    if (options.mode == DrawingMode::CPU)
    {
        for (uint32_t i = 0; i < data.items.size(); ++i)
            collect(i);
    }
    else
    {
        for (uint32_t i : directOnly)
            collect(i);
    }

    for (size_t p = 0; p < count; ++p)
    {
        const bool reverse = passes[p] == RenderPass::Transparent;
        auto& draws = m_Draws[size_t(passes[p])];
        std::sort(draws.begin(), draws.end(), [this, reverse](const CpuDrawItem& lhs, const CpuDrawItem& rhs)
        {
            if (lhs.distance != rhs.distance)
                return reverse ? lhs.distance > rhs.distance : lhs.distance < rhs.distance;
            if (reverse)
                return std::tie(m_Pipelines[lhs.itemIndex].transparentOrder, lhs.itemIndex) <
                    std::tie(m_Pipelines[rhs.itemIndex].transparentOrder, rhs.itemIndex);
            return std::tie(lhs.psoIndex, lhs.itemIndex) < std::tie(rhs.psoIndex, rhs.itemIndex);
        });
    }
}

void CpuRenderer::Draw(GraphicsContext& context, const Scene& scene, const RenderScene& data,
    const RenderView& view, RenderPass pass) const
{
    const auto& draws = m_Draws[size_t(pass)];
    if (draws.empty())
        return;

    if (m_Geometry == GeometryPipeline::Meshlet)
        DrawMeshlets(context, scene, data, view, pass);
    else
        DrawIndexed(context, scene, data, view, pass);
}

void CpuRenderer::DrawIndexed(GraphicsContext& context, const Scene& scene, const RenderScene& data,
    const RenderView& view, RenderPass pass) const
{
    const auto& draws = m_Draws[size_t(pass)];
    using Slot = IndexedPipeline;
    IndexedPipeline::Direct.BindDirect(context, view);

    for (const CpuDrawItem& draw : draws)
    {
        const RenderItem& item = data.items[draw.itemIndex];
        const auto& geometry = m_Indexed->geometries[item.geometryIndex];
        const RenderMaterial& material = data.materials[item.materialIndex];
        context.SetPipelineState(IndexedPipeline::Direct.Get(draw.psoIndex));
        context.SetBufferSRV(Slot::kTransform, data.transforms.buffer, uint64_t(item.transformIndex) * sizeof(TransformData));
        context.SetBufferSRV(Slot::kMaterial, data.materialBuffer, uint64_t(item.materialIndex) * sizeof(GpuMaterial));
        context.SetDescriptorTable(Slot::kTextures, Renderer::TextureHandle(material.textureTable));
        context.SetDescriptorTable(Slot::kSamplers, Renderer::SamplerHandle(material.samplerTable));
        if (item.numJoints != 0)
        {
            const Joint* skeleton = scene.GetInstance(item.instanceIndex).GetSkeleton();
            context.SetDynamicSRV(Slot::kJoints, sizeof(Joint) * item.numJoints, skeleton + item.startJoint);
        }

        context.SetVertexBuffer(0, SelectVertexView(geometry, pass));
        context.SetIndexBuffer(geometry.ib);
        for (const auto& range : geometry.draws)
            context.DrawIndexed(range.primCount, range.startIndex, static_cast<int32_t>(range.baseVertex));
    }
}

void CpuRenderer::DrawMeshlets(GraphicsContext& context, const Scene& scene, const RenderScene& data,
    const RenderView& view, RenderPass pass) const
{
    using Slot = MeshletPipeline;
    const auto& draws = m_Draws[size_t(pass)];
    m_MeshletPipeline.Bind(context, data, *m_Meshlets, view);

    context.SetBufferSRV(Slot::Joints, data.transforms.buffer);

    for (const auto& draw : draws)
    {
        const auto& item = data.items[draw.itemIndex];
        const auto& mat = data.materials[item.materialIndex];
        const auto& geometry = m_Meshlets->geometries[item.geometryIndex];
        context.SetPipelineState(m_MeshletPipeline.Get(draw.psoIndex));
        context.SetBufferSRV(Slot::ModelData, *m_Meshlets->buffers[geometry.bufferIndex]);
        context.SetBufferSRV(Slot::Materials, data.materialBuffer, uint64_t(item.materialIndex) * sizeof(GpuMaterial));
        context.SetDescriptorTable(Slot::Textures, Renderer::TextureHandle(mat.textureTable));
        context.SetDescriptorTable(Slot::Samplers, Renderer::SamplerHandle(mat.samplerTable));
        if (item.numJoints)
        {
            const Joint* skeleton = scene.GetInstance(item.instanceIndex).GetSkeleton();
            context.SetDynamicSRV(Slot::Joints, sizeof(Joint) * item.numJoints, skeleton + item.startJoint);
        }

        for (uint32_t x = 0; x < geometry.data.meshletCount; )
        {
            const uint32_t width = std::min(65535u, geometry.data.meshletCount - x);
            context.SetConstants(Slot::Constants, item.geometryIndex, x, item.transformIndex, mat.baseColorUV);
            context.DispatchMesh(width, 1, 1);
            x += width;
        }
    }
}

void CpuRenderer::Shutdown()
{
    for (auto& draws : m_Draws)
        draws.clear();
    m_Pipelines.clear();
    m_Indexed = nullptr;
    m_Geometry = GeometryPipeline::Indexed;
    m_MeshletPipeline.Shutdown();
}

void CpuRenderer::ShutdownDeviceResources()
{
    IndexedPipeline::Direct.Shutdown();
}
