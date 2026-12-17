#pragma once

#include "Renderer.h"
#include "../Core/CommandSignature.h"
#include "../Core/GpuBuffer.h"
#include "../Model/ConstantBuffers.h"
#include "../Model/Model.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

class GraphicsContext;
class Scene;

namespace Math
{
    class BaseCamera;
}

enum class DrawingMode : uint32_t
{
    CPU = 0,
    IndirectAll = 1,
    GpuCull = 2
};

struct SceneTransforms
{
    ByteAddressBuffer gpuBuffer;
    std::vector<uint32_t> transformBase; // First node transform index per Scene instance
    uint32_t totalNodeCount = 0;

    void Destroy()
    {
        gpuBuffer.Destroy();
        transformBase.clear();
        totalNodeCount = 0;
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

// 56-byte indirect draw command ABI:
//   [0]      visibleBase (root constant b0)
//   [1..4]   D3D12_VERTEX_BUFFER_VIEW (16B)
//   [5..8]   D3D12_INDEX_BUFFER_VIEW (16B)
//   [9..13]  D3D12_DRAW_INDEXED_ARGUMENTS (20B, word 10 = InstanceCount)
struct IndirectDrawCommand
{
    uint32_t words[14];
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
static_assert(sizeof(IndirectDrawCommand) == 56, "IndirectDrawCommand must be 56 bytes");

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
    enum View : uint32_t
    {
        kViewMain = 0,
        kViewShadow = 1,
        kViewCount = 2
    };

    struct DiagnosticResources
    {
        const ByteAddressBuffer* objectsBuffer = nullptr;
        const ByteAddressBuffer* groupsBuffer = nullptr;
        uint32_t objectCount = 0;
        uint32_t groupCount = 0;

        struct ViewBuffers
        {
            ByteAddressBuffer* visibleIDs = nullptr;
            ByteAddressBuffer* instanceCounts = nullptr;
        } views[kViewCount] = {};

        struct PassBuffers
        {
            const ByteAddressBuffer* drawItemsBuffer = nullptr;
            const ByteAddressBuffer* binRangesBuffer = nullptr;
            const ByteAddressBuffer* templatesBuffer = nullptr;
            IndirectArgsBuffer* argsBuffer = nullptr;
            ByteAddressBuffer* commandCountsBuffer = nullptr;
            uint32_t templateCount = 0;
            const PipelineBatch* batches = nullptr;
            uint32_t batchCount = 0;
        } passes[static_cast<uint32_t>(Renderer::Pass::Count)] = {};
    };

    GpuDrivenRenderer() = default;
    ~GpuDrivenRenderer() { Shutdown(); }

    GpuDrivenRenderer(const GpuDrivenRenderer&) = delete;
    GpuDrivenRenderer& operator=(const GpuDrivenRenderer&) = delete;

    bool Initialize(const Scene& scene, const SceneTransforms& transforms, std::wstring& errorOut);
    void Shutdown();

    DrawingMode ResolveMode(DrawingMode requested, bool separateZPass, std::wstring* reasonOut = nullptr) const;
    bool IsAvailable() const { return m_Available; }

    void SubmitCpuSubset(Renderer::MeshSorter& sorter, const Scene& scene,
        const SceneTransforms& transforms, bool shadow) const;

    void PrepareMain(GraphicsContext& gfxContext, const Math::BaseCamera& camera,
        const SceneTransforms& transforms, DrawingMode mode, bool needColor);
    void PrepareShadow(GraphicsContext& gfxContext, const Math::BaseCamera& shadowCamera,
        const SceneTransforms& transforms, DrawingMode mode);

    void Draw(GraphicsContext& gfxContext, Renderer::Pass pass, const Math::BaseCamera& camera,
        const SceneTransforms& transforms, const GlobalConstants& globals);

    DiagnosticResources GetDiagnosticResources();

private:
    struct CpuSubsetEntry
    {
        uint32_t instanceIndex = 0;
        const Mesh* mesh = nullptr;
    };

    struct ViewBuffers
    {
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

    void DispatchCull(GraphicsContext& gfxContext, View view, const Math::BaseCamera& camera,
        const SceneTransforms& transforms, bool forceAll);
    void DispatchBuild(GraphicsContext& gfxContext, Renderer::Pass pass, View view);

    bool m_Available = false;
    std::wstring m_UnavailableReason;

    ByteAddressBuffer m_ObjectsBuffer;
    ByteAddressBuffer m_GroupsBuffer;
    ByteAddressBuffer m_MaterialsBuffer;
    uint32_t m_ObjectCount = 0;
    uint32_t m_GroupCount = 0;
    uint32_t m_MaterialCount = 0;

    ViewBuffers m_Views[kViewCount];
    PassBuffers m_Passes[static_cast<uint32_t>(Renderer::Pass::Count)];
    std::vector<CpuSubsetEntry> m_CpuSubset;
    std::unique_ptr<CommandSignature> m_CommandSignature;
};
