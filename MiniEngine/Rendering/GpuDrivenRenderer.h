#pragma once

#include "IndirectDrawLayout.h"
#include "RenderTypes.h"
#include "../Core/GpuBuffer.h"

#include <memory>
#include <string>
#include <vector>

class GraphicsContext;
class RootSignature;
struct RenderScene;
struct IndexedGeometryResources;
struct SceneTransforms;
struct MeshletGeometryResources;
struct MeshletSubmission;

struct alignas(16) CullConstants
{
    uint32_t objectCount;
    uint32_t dispatchBase;
    uint32_t passIndex;
    alignas(16) float viewCols[4][4];
    float frustumPlanes[6][4];
};

constexpr std::array<RenderPass, 3> kIndirectPasses = {
    RenderPass::Depth, RenderPass::Opaque, RenderPass::Shadow,
};

enum class GpuInitResult { Ready, Unavailable, Error };

struct InstanceGroupKey
{
    uint32_t geometryIndex;
    std::array<uint32_t, kIndirectPasses.size()> passPSO;

    bool operator==(const InstanceGroupKey& rhs) const
    {
        return geometryIndex == rhs.geometryIndex && passPSO == rhs.passPSO;
    }
};

// Shared GPU scene records (matching Rendering/Shaders/GpuScene.hlsli).
struct GpuObject
{
    float localSphere[4];
    uint32_t transformIndex;
    uint32_t materialIndex;
    uint32_t groupID;
    uint32_t reserved;
};

struct InstanceGroup
{
    uint32_t firstObject;
    uint32_t objectCount;
};

struct DrawItem
{
    uint32_t groupID;
    uint32_t batchID;
};

struct BinRange
{
    uint32_t firstCommand;
    uint32_t capacity;
};

struct IndirectDrawCommand
{
    uint32_t words[INDIRECT_DRAW_WORD_COUNT];
};

static_assert(sizeof(GpuObject) == 32, "GpuObject must be 32 bytes");
static_assert(offsetof(GpuObject, localSphere) == 0, "GpuObject::localSphere offset mismatch");
static_assert(offsetof(GpuObject, transformIndex) == 16, "GpuObject::transformIndex offset mismatch");
static_assert(offsetof(GpuObject, materialIndex) == 20, "GpuObject::materialIndex offset mismatch");
static_assert(offsetof(GpuObject, groupID) == 24, "GpuObject::groupID offset mismatch");
static_assert(offsetof(GpuObject, reserved) == 28, "GpuObject::reserved offset mismatch");

static_assert(sizeof(InstanceGroup) == 8, "InstanceGroup must be 8 bytes");
static_assert(offsetof(InstanceGroup, firstObject) == 0, "InstanceGroup::firstObject offset mismatch");
static_assert(offsetof(InstanceGroup, objectCount) == 4, "InstanceGroup::objectCount offset mismatch");

static_assert(sizeof(DrawItem) == 8, "DrawItem must be 8 bytes");
static_assert(offsetof(DrawItem, groupID) == 0, "DrawItem::groupID offset mismatch");
static_assert(offsetof(DrawItem, batchID) == 4, "DrawItem::batchID offset mismatch");

static_assert(sizeof(BinRange) == 8, "BinRange must be 8 bytes");
static_assert(offsetof(BinRange, firstCommand) == 0, "BinRange::firstCommand offset mismatch");
static_assert(offsetof(BinRange, capacity) == 4, "BinRange::capacity offset mismatch");

static_assert(sizeof(UINT) == 4, "D3D12 UINT must be 4 bytes");
static_assert(sizeof(D3D12_VERTEX_BUFFER_VIEW) == 16, "D3D12_VERTEX_BUFFER_VIEW must be 16 bytes");
static_assert(sizeof(D3D12_INDEX_BUFFER_VIEW) == 16, "D3D12_INDEX_BUFFER_VIEW must be 16 bytes");
static_assert(sizeof(D3D12_DRAW_INDEXED_ARGUMENTS) == 20, "D3D12_DRAW_INDEXED_ARGUMENTS must be 20 bytes");
static_assert(offsetof(D3D12_DRAW_INDEXED_ARGUMENTS, InstanceCount) == 4, "InstanceCount must be word 10");
static_assert(sizeof(IndirectDrawCommand) == INDIRECT_DRAW_BYTE_STRIDE, "Invalid indirect command stride");

struct PipelineBatch
{
    uint32_t psoID = 0;
    uint32_t firstCommand = 0;
    uint32_t capacity = 0;
};

// Owns fixed-topology GPU scene tables, per-view culling outputs, per-pass
// command buffers, and indirect draw submission for supported opaque/cutout geometry.
class GpuDrivenRenderer
{
public:
    enum GpuCullRootBindings
    {
        kCullConstantsCBV, kCullObjectsSRV, kCullGroupsSRV, kCullTransformsSRV,
        kCullVisibleIDsUAV, kCullInstanceCountsUAV, kNumGpuCullRootBindings
    };
    static void InitCullBindings(RootSignature& root);

    enum View : uint32_t
    {
        kViewMain = 0,
        kViewShadow = 1,
        kViewCount = 2
    };

    static constexpr View GetViewForPass(RenderPass pass)
    {
        return (pass == RenderPass::Shadow) ? kViewShadow : kViewMain;
    }

    struct DiagnosticResources
    {
        struct BufferEntry
        {
            GpuBuffer* buffer = nullptr;
            D3D12_RESOURCE_STATES restoreState = D3D12_RESOURCE_STATE_GENERIC_READ;
            bool requiresTransition = false;
        };

        MeshletSubmission* mesh = nullptr;
        BufferEntry meshGroups;
        BufferEntry objects;
        BufferEntry groups;
        uint32_t objectCount = 0;
        uint32_t groupCount = 0;

        struct ViewBuffers
        {
            BufferEntry visibleIDs;
            BufferEntry objectIDs;
            BufferEntry instanceCounts;
        } views[kViewCount] = {};

        struct PassBuffers
        {
            BufferEntry drawItems;
            BufferEntry binRanges;
            BufferEntry templates;
            BufferEntry args;
            BufferEntry commandCounts;
            BufferEntry records;
            uint32_t templateCount = 0;
            const PipelineBatch* batches = nullptr;
            uint32_t batchCount = 0;
        } passes[kIndirectPasses.size()] = {};
    };

    GpuDrivenRenderer();
    ~GpuDrivenRenderer();

    GpuDrivenRenderer(const GpuDrivenRenderer&) = delete;
    GpuDrivenRenderer& operator=(const GpuDrivenRenderer&) = delete;

    static bool QuerySupport(std::wstring& reason);
    GpuInitResult Initialize(const RenderScene& data, const IndexedGeometryResources* indexed,
        const MeshletGeometryResources* meshlets, const std::vector<uint32_t>& candidates, std::wstring& reason);
    void Prepare(GraphicsContext& context, const RenderScene& data, const RenderView& view, const FrameOptions& options, bool verify);
    void Draw(GraphicsContext& context, const RenderScene& data, const RenderView& view, RenderPass pass, bool verify);
    void Shutdown();
    static void ShutdownDeviceResources();

    bool BeginVerification(const FrameOptions& options);
    DiagnosticResources GetDiagnosticResources();

private:
    struct ViewBuffers
    {
        CullConstants constants = {};
        ByteAddressBuffer visibleIDs;
        ByteAddressBuffer instanceCounts;

        void Destroy()
        {
            visibleIDs.Destroy();
            instanceCounts.Destroy();
        }
    };

    struct PassBuffers
    {
        ByteAddressBuffer drawItemsBuffer;
        ByteAddressBuffer binRangesBuffer;
        ByteAddressBuffer templatesBuffer;
        IndirectArgsBuffer argsBuffer;
        ByteAddressBuffer commandCountsBuffer;
        std::vector<PipelineBatch> batches;
        uint32_t templateCount = 0;

        void Destroy()
        {
            drawItemsBuffer.Destroy();
            binRangesBuffer.Destroy();
            templatesBuffer.Destroy();
            argsBuffer.Destroy();
            commandCountsBuffer.Destroy();
            batches.clear();
            templateCount = 0;
        }
    };

    struct PassBuildData
    {
        std::vector<DrawItem> drawItems;
        std::vector<BinRange> binRanges;
        std::vector<IndirectDrawCommand> templates;
        std::vector<PipelineBatch> batches;
    };

    void DispatchCull(GraphicsContext& gfxContext, View view, const Math::BaseCamera& camera,
        const SceneTransforms& transforms, bool needColor, bool verify);
    void DispatchBuild(GraphicsContext& gfxContext, RenderPass pass, View view);
    void CreateGpuResources(
        const std::vector<GpuObject>& objects,
        const std::vector<InstanceGroup>& groups,
        PassBuildData passData[kIndirectPasses.size()]);

    friend struct MeshletSubmission;
    static void CreateStaticBuffer(ByteAddressBuffer& dest, const std::wstring& name,
        uint32_t elementCount, uint32_t elementSize, const void* initialData);
    std::unique_ptr<MeshletSubmission> m_Mesh;
    bool m_Available = false;

    ByteAddressBuffer m_ObjectsBuffer;
    ByteAddressBuffer m_GroupsBuffer;
    uint32_t m_ObjectCount = 0;
    uint32_t m_GroupCount = 0;

    ViewBuffers m_Views[kViewCount];
    PassBuffers m_Passes[kIndirectPasses.size()];
};
