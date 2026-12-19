//
// Copyright (c) Microsoft. All rights reserved.
// This code is licensed under the MIT License (MIT).
// THIS CODE IS PROVIDED *AS IS* WITHOUT WARRANTY OF
// ANY KIND, EITHER EXPRESS OR IMPLIED, INCLUDING ANY
// IMPLIED WARRANTIES OF FITNESS FOR A PARTICULAR
// PURPOSE, MERCHANTABILITY, OR NON-INFRINGEMENT.
//
// Developed by Minigraph
//
// Author:   James Stanard
//

#pragma once

#include "../Core/GpuBuffer.h"
#include "../Core/VectorMath.h"
#include "../Core/Camera.h"
#include "../Core/CommandContext.h"
#include "../Core/TextureManager.h"
#include <cstdint>
#include <string>
#include <vector>

#include <d3d12.h>

class GraphicsPSO;
class ComputePSO;
class RootSignature;
class DescriptorHeap;
class Model;
class ModelInstance;
struct GlobalConstants;
struct MeshConstants;
struct Mesh;
struct Joint;
struct ModelRenderInitData;

namespace Renderer
{
    extern BoolVar SeparateZPass;

    using namespace Math;

    extern std::vector<GraphicsPSO> sm_PSOs;
    extern RootSignature m_RootSig;
    extern DescriptorHeap s_TextureHeap;
    extern DescriptorHeap s_SamplerHeap;
    extern DescriptorHandle m_CommonTextures;

    enum RootBindings
    {
        kMeshConstants,
        kMaterialConstants,
        kMaterialSRVs,
        kMaterialSamplers,
        kCommonSRVs,
        kCommonCBV,
        kSkinMatrices,

        kNumRootBindings
    };

    enum class Pass : uint32_t
    {
        Depth = 0,
        Opaque = 1,
        Shadow = 2,
        Count = 3
    };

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

    enum GpuCullRootBindings
    {
        kCullConstantsCBV = 0,
        kCullObjectsSRV = 1,
        kCullGroupsSRV = 2,
        kCullTransformsSRV = 3,
        kCullVisibleIDsUAV = 4,
        kCullInstanceCountsUAV = 5,

        kNumGpuCullRootBindings
    };

    enum GpuBuildRootBindings
    {
        kBuildConstantsCBV = 0,
        kBuildDrawItemsSRV = 1,
        kBuildBinRangesSRV = 2,
        kBuildTemplatesSRV = 3,
        kBuildInstanceCountsSRV = 4,
        kBuildArgsUAV = 5,
        kBuildCommandCountsUAV = 6,

        kNumGpuBuildRootBindings
    };

    void Initialize(void);
    void Shutdown(void);

    bool SupportsGpuDrawing(std::wstring* reasonOut = nullptr);
    uint32_t ResolveGpuPSO(Pass pass, const Mesh& mesh);
    const GraphicsPSO& GetGpuPSO(uint32_t psoID);
    const RootSignature& GetGpuGraphicsRoot(void);
    const ComputePSO& GetCullPSO(void);
    const ComputePSO& GetBuildPSO(void);
    void BindGpuGraphicsDescriptorTables(GraphicsContext& gfxContext);

    uint8_t GetPSO(uint16_t psoFlags);
    void SetIBLTextures(TextureRef diffuseIBL, TextureRef specularIBL);
    void SetIBLBias(float LODBias);
    void UpdateGlobalDescriptors(void);
    void DrawSkybox( GraphicsContext& gfxContext, const Camera& camera, const D3D12_VIEWPORT& viewport, const D3D12_RECT& scissor );

    // Synchronous model GPU resource initializer bound into ModelLoader at startup.
    bool InitializeModelResources(Model& model, const ModelRenderInitData& initData, std::wstring& errorOut);

    // Per-instance GPU transform buffer preparation and per-frame upload.
    void FillNodeConstants(const ModelInstance& instance, MeshConstants* dst);
    void InitializeInstanceBuffers(const ModelInstance& instance);
    void UploadModelInstance(GraphicsContext& gfxContext, const ModelInstance& instance);

    void FillViewConstants(GlobalConstants& globals, const Math::BaseCamera& camera);
    void BeginShadow(GraphicsContext& context, DepthBuffer& shadowBuffer, D3D12_VIEWPORT& viewport, D3D12_RECT& scissor);
    void EndShadow(GraphicsContext& context, DepthBuffer& shadowBuffer);

    class MeshSorter;

    bool IntersectMeshSphere(
        const float localBounds[4],
        const Math::AffineTransform& nodeWorld,
        const Math::AffineTransform& viewMat,
        const Math::Frustum& viewFrustum,
        float* outDistance = nullptr);

    void SubmitMesh(
        MeshSorter& sorter,
        const Model& model,
        const Mesh& mesh,
        D3D12_GPU_VIRTUAL_ADDRESS instanceMeshConstantsBase,
        const Math::AffineTransform* nodeWorlds,
        const Joint* skeleton);

    // Culls and submits visible meshes of a single model/instance into the active view sorter.
    void SubmitModel(
        MeshSorter& sorter,
        const Model& model,
        const GpuBuffer& meshConstants,
        const Math::AffineTransform sphereTransforms[],
        const Joint* skeleton);

    void SubmitModelInstance(MeshSorter& sorter, const ModelInstance& instance);

    class MeshSorter
    {
    public:
		enum BatchType { kDefault, kShadows };
        enum DrawPass { kZPass, kOpaque, kTransparent, kNumPasses };

		MeshSorter(BatchType type)
		{
			m_BatchType = type;
			m_Camera = nullptr;
			m_Viewport = {};
			m_Scissor = {};
			m_NumRTVs = 0;
			m_DSV = nullptr;
			m_SortObjects.clear();
			m_SortKeys.clear();
			std::memset(m_PassCounts, 0, sizeof(m_PassCounts));
			m_CurrentPass = kZPass;
			m_CurrentDraw = 0;
		}

		void SetCamera( const BaseCamera& camera ) { m_Camera = &camera; }
		void SetViewport( const D3D12_VIEWPORT& viewport ) { m_Viewport = viewport; }
		void SetScissor( const D3D12_RECT& scissor ) { m_Scissor = scissor; }
		void AddRenderTarget( ColorBuffer& RTV )
		{
			ASSERT(m_NumRTVs < 8);
			m_RTV[m_NumRTVs++] = &RTV;
		}
		void SetDepthStencilTarget( DepthBuffer& DSV ) { m_DSV = &DSV; }

        const Frustum& GetWorldFrustum() const { return m_Camera->GetWorldSpaceFrustum(); }
        const Frustum& GetViewFrustum() const { return m_Camera->GetViewSpaceFrustum(); }
        const Matrix4& GetViewMatrix() const { return m_Camera->GetViewMatrix(); }

        void AddMesh( const Mesh& mesh, float distance,
            D3D12_GPU_VIRTUAL_ADDRESS meshCBV,
            D3D12_GPU_VIRTUAL_ADDRESS materialCBV,
            D3D12_GPU_VIRTUAL_ADDRESS bufferPtr,
            const Joint* skeleton = nullptr);

        void Sort();

        void RenderPreparedMeshes(DrawPass pass, GraphicsContext& context, const GlobalConstants& globals);
        void RenderMeshes(DrawPass pass, GraphicsContext& context, GlobalConstants& globals);

    private:

        struct SortKey
        {
            union
            {
                uint64_t value;
                struct
                {
                    uint64_t objectIdx : 16;
                    uint64_t psoIdx : 12;
                    uint64_t key : 32;
                    uint64_t passID : 4;
                };
            };
        };

        struct SortObject
        {
            const Mesh* mesh;
            const Joint* skeleton;
            D3D12_GPU_VIRTUAL_ADDRESS meshCBV;
            D3D12_GPU_VIRTUAL_ADDRESS materialCBV;
            D3D12_GPU_VIRTUAL_ADDRESS bufferPtr;
        };

        std::vector<SortObject> m_SortObjects;
        std::vector<uint64_t> m_SortKeys;
		BatchType m_BatchType;
        uint32_t m_PassCounts[kNumPasses];
        DrawPass m_CurrentPass;
        uint32_t m_CurrentDraw;

		const BaseCamera* m_Camera;
		D3D12_VIEWPORT m_Viewport;
		D3D12_RECT m_Scissor;
		uint32_t m_NumRTVs;
		ColorBuffer* m_RTV[8];
		DepthBuffer* m_DSV;
	};

} // namespace Renderer
