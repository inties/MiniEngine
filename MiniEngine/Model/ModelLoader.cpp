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
// Author(s):  James Stanard
//             Chuck Walbourn (ATG)
//
// This code depends on DirectXTex
//

#include "ModelLoader.h"
#include "Model.h"
#include "glTF.h"
#include "ModelH3D.h"
#include "TextureConvert.h"
#include "../Core/Utility.h"

#include <algorithm>
#include <array>
#include <map>
#include <cmath>
#include <cstring>
#include <exception>
#include <fstream>
#include <sys/stat.h>
#include <utility>

using namespace Math;
using namespace ModelConversion;

namespace
{
    void SetLoadError(std::wstring* errorOut, const std::wstring& message)
    {
        if (errorOut)
            *errorOut = message;
        Utility::Printf(L"%ws\n", message.c_str());
    }
}

GeometryUploads ModelLoader::TakeGeometryUploads()
{
    return std::exchange(m_Pending, GeometryUploads{});
}

void ModelLoader::ClearCache()
{
    m_Pending.clear();
    m_Cache.clear();
}

std::wstring ModelLoader::NormalizeCacheKey(const std::wstring& filePath)
{
    std::wstring normalized = filePath;
    DWORD needed = GetFullPathNameW(filePath.c_str(), 0, nullptr, nullptr);
    if (needed > 0)
    {
        std::wstring fullPath(needed, L'\0');
        DWORD written = GetFullPathNameW(filePath.c_str(), needed, &fullPath[0], nullptr);
        if (written > 0 && written < needed)
        {
            fullPath.resize(written);
            normalized = std::move(fullPath);
        }
    }

    DWORD longNeeded = GetLongPathNameW(normalized.c_str(), nullptr, 0);
    if (longNeeded > 0)
    {
        std::wstring longPath(longNeeded, L'\0');
        DWORD longWritten = GetLongPathNameW(normalized.c_str(), &longPath[0], longNeeded);
        if (longWritten > 0 && longWritten < longNeeded)
        {
            longPath.resize(longWritten);
            normalized = std::move(longPath);
        }
    }

    std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
    return Utility::ToLower(normalized);
}

static std::shared_ptr<const Model> ReadV14(std::ifstream& inFile, const FileHeader& header,
    const std::wstring& filePath, GeometryUpload& upload, std::wstring* errorOut);

std::shared_ptr<const Model> ModelLoader::Load(const std::wstring& filePath, std::wstring* errorOut)
{
    if (filePath.empty())
    {
        SetLoadError(errorOut, L"Model path is empty.");
        return nullptr;
    }

    const std::wstring cacheKey = NormalizeCacheKey(filePath);
    auto cached = m_Cache.find(cacheKey);
    if (cached != m_Cache.end())
        return cached->second;

    const std::wstring miniFileName = Utility::RemoveExtension(filePath) + L".mini";
    const std::wstring fileName = Utility::RemoveBasePath(filePath);

    struct _stat64 sourceFileStat = {};
    struct _stat64 miniFileStat = {};
    std::ifstream inFile;
    FileHeader header = {};

    const bool sourceFileMissing = _wstat64(filePath.c_str(), &sourceFileStat) == -1;
    const bool miniFileMissing = _wstat64(miniFileName.c_str(), &miniFileStat) == -1;

    bool forceRebuild = m_ForceRebuild;
    if (sourceFileMissing)
        forceRebuild = false;

    if (sourceFileMissing && miniFileMissing)
    {
        SetLoadError(errorOut, L"Could not find model file: " + filePath);
        return nullptr;
    }

    bool needBuild = forceRebuild;

    // Check if .mini file exists and is newer than source file.
    if (miniFileMissing || (!sourceFileMissing && sourceFileStat.st_mtime > miniFileStat.st_mtime))
        needBuild = true;

    // Check if it's an older version of .mini.
    if (!needBuild)
    {
        inFile = std::ifstream(miniFileName, std::ios::in | std::ios::binary);
        inFile.read(reinterpret_cast<char*>(&header), sizeof(FileHeader));
        if (!inFile || std::strncmp(header.id, "MINI", 4) != 0 || header.version != kMiniFileVersion)
        {
            Utility::Printf("Model version deprecated.  Rebuilding %ws...\n", fileName.c_str());
            needBuild = true;
            inFile.close();
        }
    }

    if (needBuild)
    {
        if (sourceFileMissing)
        {
            SetLoadError(errorOut, L"Could not find model source file to rebuild: " + filePath);
            return nullptr;
        }

        ModelData modelData;
        struct ScopedMeshListGuard
        {
            std::vector<Mesh*>& meshes;
            ~ScopedMeshListGuard()
            {
                for (Mesh* mesh : meshes)
                    std::free(mesh);
                meshes.clear();
            }
        } meshGuard{ modelData.m_Meshes };

        const std::wstring fileExt = Utility::ToLower(Utility::GetFileExtension(filePath));

        if (fileExt == L"gltf" || fileExt == L"glb")
        {
            try
            {
                glTF::Asset asset(filePath);
                if (!BuildModel(modelData, asset))
                {
                    SetLoadError(errorOut, L"Failed to build model from glTF: " + filePath);
                    return nullptr;
                }
            }
            catch (const std::exception& ex)
            {
                SetLoadError(errorOut, L"Failed to parse glTF '" + filePath + L"': " +
                    Utility::UTF8ToWideString(ex.what()));
                return nullptr;
            }
            catch (...)
            {
                SetLoadError(errorOut, L"Failed to parse glTF '" + filePath + L"': unknown exception.");
                return nullptr;
            }
        }
        else if (fileExt == L"h3d")
        {
            ModelH3D modelh3d;
            const std::wstring basePath = Utility::GetBasePath(filePath);
            if (!modelh3d.Load(filePath) || !modelh3d.BuildModel(modelData, basePath))
            {
                SetLoadError(errorOut, L"Failed to build model from H3D: " + filePath);
                return nullptr;
            }
        }
        else
        {
            SetLoadError(errorOut, L"Unsupported model file extension (" + fileExt + L"): " + filePath);
            return nullptr;
        }

        const bool saved = SaveModel(miniFileName, modelData);

        if (!saved)
        {
            SetLoadError(errorOut, L"Failed to save .mini cache for: " + filePath);
            return nullptr;
        }

        inFile = std::ifstream(miniFileName, std::ios::in | std::ios::binary);
        inFile.read(reinterpret_cast<char*>(&header), sizeof(FileHeader));
    }

    if (!inFile || std::strncmp(header.id, "MINI", 4) != 0 || header.version != kMiniFileVersion)
    {
        SetLoadError(errorOut, L"Invalid .mini file header for: " + filePath);
        return nullptr;
    }

    GeometryUpload upload;
    auto readyModel = ReadV14(inFile, header, miniFileName, upload, errorOut);
    if (!readyModel)
        return nullptr;
    if (upload.indexed)
        m_Pending.emplace(readyModel.get(), std::move(upload));
    m_Cache.emplace(cacheKey, readyModel);
    return readyModel;
}

static std::shared_ptr<const Model> ReadV14(std::ifstream& inFile, const FileHeader& header,
    const std::wstring& filePath, GeometryUpload& upload, std::wstring* errorOut)
{
    // Use the encoded section sizes as bounds before allocating memory for them.
    const std::streampos payload = inFile.tellg();
    inFile.seekg(0, std::ios::end);
    const std::streamoff available = inFile.tellg() - payload;
    inFile.seekg(payload);
    const uint64_t required = uint64_t(header.geometrySize) + uint64_t(header.numNodes) * sizeof(GraphNode) +
        header.meshDataSize + uint64_t(header.numMaterials) * (sizeof(MaterialConstantData) + sizeof(MaterialTextureData)) +
        header.stringTableSize + header.numTextures + header.keyFrameDataSize +
        uint64_t(header.numAnimationCurves) * sizeof(AnimationCurve) + uint64_t(header.numAnimations) * sizeof(AnimationSet) +
        uint64_t(header.numJoints) * (sizeof(uint16_t) + sizeof(Matrix4));
    if (!inFile || available < 0 || uint64_t(available) < required)
    {
        const uint64_t meshEnd = uint64_t(header.geometrySize) +
            uint64_t(header.numNodes) * sizeof(GraphNode) + header.meshDataSize;
        SetLoadError(errorOut, (available >= 0 && uint64_t(available) < meshEnd ?
            L"Truncated geometry, node, or mesh records in .mini file for: " :
            L"Truncated .mini file for: ") + filePath);
        return nullptr;
    }

    auto model = std::make_shared<Model>();
    model->m_NumNodes = header.numNodes;
    model->m_NumAnimations = header.numAnimations;
    model->m_NumJoints = header.numJoints;
    model->hasSkin = header.numJoints != 0;

    auto indexed = std::make_unique<IndexedUpload>();
    indexed->bytes = header.geometrySize;
    auto& geometryUpload = indexed->buffer;
    if (header.geometrySize > 0)
    {
        geometryUpload = std::make_unique<UploadBuffer>();
        geometryUpload->Create(L"Model Data Upload", header.geometrySize);
        inFile.read(reinterpret_cast<char*>(geometryUpload->Map()), header.geometrySize);
        geometryUpload->Unmap();
    }

    if (header.numNodes > 0)
    {
        model->m_SceneGraph = std::make_unique<GraphNode[]>(header.numNodes);
        inFile.read(reinterpret_cast<char*>(model->m_SceneGraph.get()), uint64_t(header.numNodes) * sizeof(GraphNode));
        uint32_t savedParents = 0;
        for (uint32_t i = 0; i < header.numNodes; ++i)
        {
            const GraphNode& node = model->m_SceneGraph[i];
            const bool last = i + 1 == header.numNodes;
            const bool endOfTree = !node.hasChildren && !node.hasSibling && savedParents == 0;
            if (node.matrixIdx >= header.numNodes || last != endOfTree ||
                (node.hasChildren && node.hasSibling && savedParents == kMaxModelGraphStackDepth))
            {
                SetLoadError(errorOut, L"Node " + std::to_wstring(i) + L" has an invalid transform index or hierarchy in: " + filePath);
                return nullptr;
            }
            if (node.hasChildren && node.hasSibling)
                ++savedParents;
            else if (!node.hasChildren && !node.hasSibling && savedParents != 0)
                --savedParents;
        }
    }

    std::vector<uint8_t> meshData(header.meshDataSize);
    if (!meshData.empty())
        inFile.read(reinterpret_cast<char*>(meshData.data()), header.meshDataSize);

    model->materialConstants.resize(header.numMaterials);
    model->materialTextures.resize(header.numMaterials);
    if (header.numMaterials > 0)
    {
        inFile.read(reinterpret_cast<char*>(model->materialConstants.data()), uint64_t(header.numMaterials) * sizeof(MaterialConstantData));
        inFile.read(reinterpret_cast<char*>(model->materialTextures.data()), uint64_t(header.numMaterials) * sizeof(MaterialTextureData));
    }

    std::map<std::array<uint32_t, 10>, std::vector<uint32_t>> geometryMap;
    uint32_t meshOffset = 0;
    for (uint32_t i = 0; i < header.numMeshes; ++i)
    {
        auto meshError = [&](const wchar_t* reason)
        {
            SetLoadError(errorOut, L"Mesh " + std::to_wstring(i) + L" in " + filePath + L": " + reason);
        };
        const size_t remaining = header.meshDataSize - meshOffset;
        if (remaining < Mesh::RecordSize(0))
        {
            meshError(L"truncated record");
            return nullptr;
        }
        const auto& mesh = *reinterpret_cast<const Mesh*>(meshData.data() + meshOffset);
        const size_t recordBytes = Mesh::RecordSize(mesh.numDraws);
        if (mesh.numDraws == 0 || recordBytes > remaining)
        {
            meshError(L"invalid draw count or truncated draw ranges");
            return nullptr;
        }

        const bool skinned = (mesh.vertexFlags & kHasSkin) != 0;
        if (mesh.transformIndex >= header.numNodes || mesh.materialIndex >= header.numMaterials ||
            skinned != (mesh.numJoints != 0) || (mesh.numJoints != 0 &&
                uint32_t(mesh.startJoint) + mesh.numJoints > header.numJoints))
        {
            meshError(L"invalid node, material, or joint reference");
            return nullptr;
        }

        constexpr uint8_t knownFlags = kHasPosition | kHasNormal | kHasTangent | kHasUV0 | kHasUV1 | kHasSkin;
        constexpr uint8_t requiredFlags = kHasPosition | kHasNormal;
        const auto flags = mesh.vertexFlags;
        const uint32_t materialFlags = model->materialConstants[mesh.materialIndex].flags;
        const bool cutout = (materialFlags & (kMaterialAlphaTest | kMaterialAlphaBlend)) == kMaterialAlphaTest;
        const uint32_t colorStride = 16u + (flags & kHasTangent ? 4u : 0u) +
            (flags & kHasUV0 ? 4u : 0u) + (flags & kHasUV1 ? 4u : 0u) + (skinned ? 16u : 0u);
        const uint32_t depthStride = 12u + (cutout ? 4u : 0u) + (skinned ? 16u : 0u);
        if ((flags & ~knownFlags) != 0 || (flags & requiredFlags) != requiredFlags ||
            mesh.vbStride != colorStride || mesh.depthStride != depthStride)
        {
            meshError(L"invalid vertex format or stride");
            return nullptr;
        }
        const uint32_t indexStride = mesh.ibFormat == DXGI_FORMAT_R16_UINT ? 2u :
            mesh.ibFormat == DXGI_FORMAT_R32_UINT ? 4u : 0u;
        const auto validRange = [&](uint32_t offset, uint32_t size, uint32_t stride)
        {
            return size != 0 && stride != 0 && size % stride == 0 &&
                uint64_t(offset) + size <= header.geometrySize;
        };
        if (mesh.vbOffset % 4u != 0 || mesh.vbDepthOffset % 4u != 0 ||
            indexStride == 0 || mesh.ibOffset % indexStride != 0 ||
            !validRange(mesh.vbOffset, mesh.vbSize, mesh.vbStride) ||
            !validRange(mesh.vbDepthOffset, mesh.vbDepthSize, mesh.depthStride) ||
            !validRange(mesh.ibOffset, mesh.ibSize, indexStride) ||
            mesh.vbSize / mesh.vbStride != mesh.vbDepthSize / mesh.depthStride)
        {
            meshError(L"invalid geometry range or vertex stride");
            return nullptr;
        }
        for (uint32_t drawIndex = 0; drawIndex < mesh.numDraws; ++drawIndex)
        {
            const auto& draw = mesh.draw[drawIndex];
            if (draw.primCount == 0 || uint64_t(draw.startIndex) + draw.primCount > mesh.ibSize / indexStride ||
                draw.baseVertex >= mesh.vbSize / mesh.vbStride || draw.baseVertex > INT32_MAX)
            {
                meshError(L"invalid draw range");
                return nullptr;
            }
        }
        auto& matches = geometryMap[{mesh.vbOffset, mesh.vbSize, mesh.vbDepthOffset, mesh.vbDepthSize,
            mesh.ibOffset, mesh.ibSize, mesh.vbStride, mesh.depthStride, mesh.ibFormat, mesh.vertexFlags}];
        uint32_t id = static_cast<uint32_t>(model->geometries.size());
        for (uint32_t index : matches)
        {
            const auto& draws = indexed->descriptors[index].draws;
            if (draws.size() != mesh.numDraws ||
                std::memcmp(draws.data(), mesh.draw, draws.size() * sizeof(IndexedDraw)) != 0)
                continue;
            if (std::memcmp(&model->geometries[index].localSphere, mesh.bounds, sizeof(mesh.bounds)) != 0)
            {
                meshError(L"conflicting bounds for shared geometry");
                return nullptr;
            }
            id = index;
            break;
        }
        if (id == model->geometries.size())
        {
            matches.push_back(id);
            model->geometries.push_back({XMFLOAT4(mesh.bounds), mesh.vertexFlags});
            indexed->descriptors.push_back({mesh.vbOffset, mesh.vbSize, mesh.vbDepthOffset, mesh.vbDepthSize,
                mesh.ibOffset, mesh.ibSize, mesh.vbStride, mesh.depthStride, mesh.ibFormat,
                std::vector<IndexedDraw>(mesh.draw, mesh.draw + mesh.numDraws)});
        }
        model->meshes.push_back({id, mesh.transformIndex, mesh.materialIndex, mesh.startJoint, mesh.numJoints});
        model->hasSkin |= skinned;
        meshOffset += static_cast<uint32_t>(recordBytes);
    }
    if (meshOffset != header.meshDataSize)
    {
        SetLoadError(errorOut, L"Unexpected bytes at the end of mesh records in: " + filePath);
        return nullptr;
    }

    std::vector<char> strings(header.stringTableSize);
    if (!strings.empty())
        inFile.read(strings.data(), strings.size());
    std::vector<uint8_t> textureOptions(header.numTextures);
    if (!textureOptions.empty())
        inFile.read(reinterpret_cast<char*>(textureOptions.data()), textureOptions.size());

    std::vector<bool> referencedTextures(header.numTextures);
    for (uint32_t i = 0; i < header.numMaterials; ++i)
    {
        for (uint16_t index : model->materialTextures[i].stringIdx)
        {
            if (index == kMissingTexture)
                continue;
            if (index >= header.numTextures)
            {
                SetLoadError(errorOut, L"Material " + std::to_wstring(i) + L" has an invalid texture index in: " + filePath);
                return nullptr;
            }
            referencedTextures[index] = true;
        }
    }

    if (header.numAnimations > 0)
    {
        if (header.keyFrameDataSize == 0 || header.numAnimationCurves == 0)
        {
            SetLoadError(errorOut, L"Corrupt animation data in model: " + filePath);
            return nullptr;
        }
        model->m_KeyFrameData = std::make_unique<uint8_t[]>(header.keyFrameDataSize);
        model->m_CurveData = std::make_unique<AnimationCurve[]>(header.numAnimationCurves);
        model->m_Animations = std::make_unique<AnimationSet[]>(header.numAnimations);
        inFile.read(reinterpret_cast<char*>(model->m_KeyFrameData.get()), header.keyFrameDataSize);
        inFile.read(reinterpret_cast<char*>(model->m_CurveData.get()), uint64_t(header.numAnimationCurves) * sizeof(AnimationCurve));
        inFile.read(reinterpret_cast<char*>(model->m_Animations.get()), uint64_t(header.numAnimations) * sizeof(AnimationSet));
        for (uint32_t i = 0; i < header.numAnimations; ++i)
        {
            const AnimationSet& animation = model->m_Animations[i];
            if (!std::isfinite(animation.duration) || animation.duration < 0.0f ||
                uint64_t(animation.firstCurve) + animation.numCurves > header.numAnimationCurves)
            {
                SetLoadError(errorOut, L"Animation " + std::to_wstring(i) + L" has an invalid curve range in: " + filePath);
                return nullptr;
            }
        }
        for (uint32_t i = 0; i < header.numAnimationCurves; ++i)
        {
            const AnimationCurve& curve = model->m_CurveData[i];
            const uint32_t stride = curve.keyFrameStride * 4u;
            const uint32_t minStride = curve.targetPath == AnimationCurve::kRotation ?
                (curve.keyFrameFormat == AnimationCurve::kFloat ? 16u :
                    curve.keyFrameFormat >= AnimationCurve::kSNorm16 ? 8u : 4u) : 12u;
            const double lastKey = double(curve.keyFrameOffset) + (double(curve.numSegments) + 1.0) * stride;
            if (curve.targetNode >= header.numNodes || !std::isfinite(curve.numSegments) ||
                curve.numSegments < 0.0f || !std::isfinite(curve.startTime) ||
                !std::isfinite(curve.rangeScale) || stride < minStride || lastKey > header.keyFrameDataSize ||
                curve.keyFrameFormat > AnimationCurve::kFloat ||
                (curve.targetPath != AnimationCurve::kRotation && curve.keyFrameFormat != AnimationCurve::kFloat))
            {
                SetLoadError(errorOut, L"Animation curve " + std::to_wstring(i) + L" has an invalid reference in: " + filePath);
                return nullptr;
            }
        }
    }

    if (header.numJoints > 0)
    {
        model->m_JointIndices = std::make_unique<uint16_t[]>(header.numJoints);
        model->m_JointIBMs = std::make_unique<Matrix4[]>(header.numJoints);
        inFile.read(reinterpret_cast<char*>(model->m_JointIndices.get()), uint64_t(header.numJoints) * sizeof(uint16_t));
        inFile.read(reinterpret_cast<char*>(model->m_JointIBMs.get()), uint64_t(header.numJoints) * sizeof(Matrix4));
        for (uint32_t i = 0; i < header.numJoints; ++i)
        {
            if (model->m_JointIndices[i] >= header.numNodes)
            {
                SetLoadError(errorOut, L"Joint " + std::to_wstring(i) + L" has an invalid node index in: " + filePath);
                return nullptr;
            }
        }
    }

    if (!inFile)
    {
        SetLoadError(errorOut, L"Truncated or unreadable .mini file for: " + filePath);
        return nullptr;
    }

    model->m_BoundingSphere = BoundingSphere(XMFLOAT4(header.boundingSphere));
    model->m_BoundingBox = AxisAlignedBox(Vector3(XMFLOAT3(header.minPos)), Vector3(XMFLOAT3(header.maxPos)));

    const std::wstring basePath = Utility::GetBasePath(filePath);
    size_t stringOffset = 0;
    model->textures.reserve(header.numTextures);
    for (uint32_t i = 0; i < header.numTextures; ++i)
    {
        const char* begin = stringOffset < strings.size() ? strings.data() + stringOffset : nullptr;
        const char* end = begin == nullptr ? nullptr :
            static_cast<const char*>(std::memchr(begin, 0, strings.size() - stringOffset));
        if (end == nullptr)
        {
            SetLoadError(errorOut, L"Texture " + std::to_wstring(i) + L" has an invalid name in: " + filePath);
            return nullptr;
        }
        stringOffset += end - begin + 1;
        if (!referencedTextures[i])
        {
            model->textures.emplace_back();
            continue;
        }

        const std::wstring sourceTexture = basePath + Utility::UTF8ToWideString(std::string(begin, end));
        CompileTextureOnDemand(sourceTexture, textureOptions[i]);
        const std::wstring ddsPath = Utility::RemoveExtension(sourceTexture) + L".dds";
        TextureRef texture = TextureManager::LoadDDSFromFile(ddsPath);
        model->textures.push_back(texture);
    }

    if (stringOffset != strings.size())
    {
        SetLoadError(errorOut, L"Unexpected bytes at the end of the texture name table for: " + filePath);
        return nullptr;
    }

    if (geometryUpload)
        upload.indexed = std::move(indexed);
    return model;
}
