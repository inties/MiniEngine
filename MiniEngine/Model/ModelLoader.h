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

#include "Model.h"
#include "Animation.h"
#include "../Core/UploadBuffer.h"
#include "../Core/Math/BoundingSphere.h"
#include "../Core/Math/BoundingBox.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace glTF { class Asset; struct Mesh; }

constexpr uint32_t kMiniFileVersion = 14;

struct IndexedDraw
{
    uint32_t primCount, startIndex, baseVertex;
};

struct IndexedDescriptor
{
    uint32_t vbOffset, vbSize, vbDepthOffset, vbDepthSize, ibOffset, ibSize;
    uint32_t vbStride, depthStride, ibFormat;
    std::vector<IndexedDraw> draws;
};

struct IndexedUpload
{
    std::vector<IndexedDescriptor> descriptors;
    uint32_t bytes = 0;
    std::unique_ptr<UploadBuffer> buffer;
};

// v14 variable-length disk record.
struct Mesh
{
    float bounds[4];
    uint32_t vbOffset, vbSize;
    uint32_t vbDepthOffset, vbDepthSize;
    uint32_t ibOffset, ibSize;
    uint8_t vbStride, ibFormat, depthStride, vertexFlags;
    uint16_t transformIndex, materialIndex;
    uint16_t numJoints, startJoint;
    uint16_t numDraws;

    using Draw = IndexedDraw;
    Draw draw[1];

    static constexpr size_t RecordSize(uint16_t drawCount);
};

constexpr size_t Mesh::RecordSize(uint16_t drawCount)
{
    return offsetof(Mesh, draw) + drawCount * sizeof(Draw);
}

static_assert(offsetof(Mesh, draw) == 56);
static_assert(sizeof(Mesh::Draw) == 12);

namespace ModelConversion
{
    using namespace Math;

    // All of the information that needs to be written to a .mini data file
    struct ModelData
    {
        BoundingSphere m_BoundingSphere;
        AxisAlignedBox m_BoundingBox;
        std::vector<byte> m_GeometryData;
        std::vector<byte> m_AnimationKeyFrameData;
        std::vector<AnimationCurve> m_AnimationCurves;
        std::vector<AnimationSet> m_Animations;
        std::vector<uint16_t> m_JointIndices;
        std::vector<Matrix4> m_JointIBMs;
        std::vector<MaterialTextureData> m_MaterialTextures;
        std::vector<MaterialConstantData> m_MaterialConstants;
        std::vector<Mesh*> m_Meshes;
        std::vector<GraphNode> m_SceneGraph;
        std::vector<std::string> m_TextureNames;
        std::vector<uint8_t> m_TextureOptions;
    };

    struct FileHeader
    {
        char     id[4];   // "MINI"
        uint32_t version; // kMiniFileVersion
        uint32_t numNodes;
        uint32_t numMeshes;
        uint32_t numMaterials;
        uint32_t meshDataSize;
        uint32_t numTextures;
        uint32_t stringTableSize;
        uint32_t geometrySize;
        uint32_t keyFrameDataSize;      // Animation data
        uint32_t numAnimationCurves;
        uint32_t numAnimations;
        uint32_t numJoints;     // All joints for all skins
        float    boundingSphere[4];
        float    minPos[3];
        float    maxPos[3];
    };

    bool CompileMesh(
        std::vector<Mesh*>& meshList,
        std::vector<byte>& bufferMemory,
        glTF::Mesh& srcMesh,
        uint32_t matrixIdx,
        int32_t skinIndex,
        const Matrix4& localToObject,
        Math::BoundingSphere& boundingSphere,
        Math::AxisAlignedBox& boundingBox
    );

    bool BuildModel( ModelData& model, const glTF::Asset& asset, int sceneIdx = -1 );
    bool SaveModel( const std::wstring& filePath, const ModelData& model );
}

struct GeometryUpload
{
    std::unique_ptr<IndexedUpload> indexed;
};
using GeometryUploads = std::unordered_map<const Model*, GeometryUpload>;

class ModelLoader
{
public:
    explicit ModelLoader(bool forceRebuild = false) : m_ForceRebuild(forceRebuild) {}

    std::shared_ptr<const Model> Load(const std::wstring& filePath, std::wstring* errorOut = nullptr);

    size_t GetCachedModelCount() const { return m_Cache.size(); }
    GeometryUploads TakeGeometryUploads();
    void ClearCache();

private:
    static std::wstring NormalizeCacheKey(const std::wstring& filePath);

    GeometryUploads m_Pending;
    bool m_ForceRebuild = false;
    std::unordered_map<std::wstring, std::shared_ptr<const Model>> m_Cache;
};
