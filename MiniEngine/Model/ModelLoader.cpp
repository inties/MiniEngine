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
#include "../Core/Utility.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <fstream>
#include <sys/stat.h>

using namespace Math;
using namespace Renderer;

namespace
{
    void SetLoadError(std::wstring* errorOut, const std::wstring& message)
    {
        if (errorOut)
            *errorOut = message;
        Utility::Printf(L"%ws\n", message.c_str());
    }
}

ModelLoader::ModelLoader(ModelResourceInitFunc resourceInitializer, bool forceRebuild)
    : m_ResourceInitializer(std::move(resourceInitializer))
    , m_ForceRebuild(forceRebuild)
{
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

std::shared_ptr<const Model> ModelLoader::Load(const std::wstring& filePath, std::wstring* errorOut)
{
    if (filePath.empty())
    {
        SetLoadError(errorOut, L"Model path is empty.");
        return nullptr;
    }

    if (!m_ResourceInitializer)
    {
        SetLoadError(errorOut, L"Model resource initializer is not configured for: " + filePath);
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
        if (!inFile || std::strncmp(header.id, "MINI", 4) != 0 || header.version != CURRENT_MINI_FILE_VERSION)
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
        auto freeModelMeshes = [&]()
        {
            for (Mesh* mesh : modelData.m_Meshes)
                std::free(mesh);
            modelData.m_Meshes.clear();
        };

        const std::wstring fileExt = Utility::ToLower(Utility::GetFileExtension(filePath));

        if (fileExt == L"gltf" || fileExt == L"glb")
        {
            try
            {
                glTF::Asset asset(filePath);
                if (!BuildModel(modelData, asset))
                {
                    freeModelMeshes();
                    SetLoadError(errorOut, L"Failed to build model from glTF: " + filePath);
                    return nullptr;
                }
            }
            catch (const std::exception& ex)
            {
                freeModelMeshes();
                SetLoadError(errorOut, L"Failed to parse glTF '" + filePath + L"': " +
                    Utility::UTF8ToWideString(ex.what()));
                return nullptr;
            }
            catch (...)
            {
                freeModelMeshes();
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
                freeModelMeshes();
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
        freeModelMeshes();

        if (!saved)
        {
            SetLoadError(errorOut, L"Failed to save .mini cache for: " + filePath);
            return nullptr;
        }

        inFile = std::ifstream(miniFileName, std::ios::in | std::ios::binary);
        inFile.read(reinterpret_cast<char*>(&header), sizeof(FileHeader));
    }

    if (!inFile || std::strncmp(header.id, "MINI", 4) != 0 || header.version != CURRENT_MINI_FILE_VERSION)
    {
        SetLoadError(errorOut, L"Invalid .mini file header for: " + filePath);
        return nullptr;
    }

    std::shared_ptr<Model> model = std::make_shared<Model>();

    model->m_NumNodes = header.numNodes;
    if (header.numNodes > 0)
        model->m_SceneGraph.reset(new GraphNode[header.numNodes]);
    model->m_NumMeshes = header.numMeshes;
    if (header.meshDataSize > 0)
        model->m_MeshData.reset(new uint8_t[header.meshDataSize]);

    UploadBuffer geometryUpload;
    if (header.geometrySize > 0)
    {
        geometryUpload.Create(L"Model Data Upload", header.geometrySize);
        inFile.read(reinterpret_cast<char*>(geometryUpload.Map()), header.geometrySize);
        geometryUpload.Unmap();
        if (!inFile)
        {
            SetLoadError(errorOut, L"Truncated or unreadable geometry data in .mini file for: " + filePath);
            return nullptr;
        }
    }

    if (header.numNodes > 0)
        inFile.read(reinterpret_cast<char*>(model->m_SceneGraph.get()), header.numNodes * sizeof(GraphNode));
    if (header.meshDataSize > 0)
        inFile.read(reinterpret_cast<char*>(model->m_MeshData.get()), header.meshDataSize);

    std::vector<MaterialConstantData> materialConstants(header.numMaterials);
    if (header.numMaterials > 0)
        inFile.read(reinterpret_cast<char*>(materialConstants.data()), header.numMaterials * sizeof(MaterialConstantData));

    std::vector<MaterialTextureData> materialTextures(header.numMaterials);
    if (header.numMaterials > 0)
        inFile.read(reinterpret_cast<char*>(materialTextures.data()), header.numMaterials * sizeof(MaterialTextureData));

    std::vector<std::wstring> textureNames(header.numTextures);
    for (uint32_t i = 0; i < header.numTextures; ++i)
    {
        std::string utf8TextureName;
        std::getline(inFile, utf8TextureName, '\0');
        textureNames[i] = Utility::UTF8ToWideString(utf8TextureName);
    }

    std::vector<uint8_t> textureOptions(header.numTextures);
    if (header.numTextures > 0)
        inFile.read(reinterpret_cast<char*>(textureOptions.data()), header.numTextures * sizeof(uint8_t));

    model->m_BoundingSphere = BoundingSphere(*reinterpret_cast<XMFLOAT4*>(header.boundingSphere));
    model->m_BoundingBox = AxisAlignedBox(
        Vector3(*reinterpret_cast<XMFLOAT3*>(header.minPos)),
        Vector3(*reinterpret_cast<XMFLOAT3*>(header.maxPos)));

    model->m_NumAnimations = header.numAnimations;
    if (header.numAnimations > 0)
    {
        if (header.keyFrameDataSize == 0 || header.numAnimationCurves == 0)
        {
            SetLoadError(errorOut, L"Corrupt animation data in model: " + filePath);
            return nullptr;
        }
        model->m_KeyFrameData.reset(new uint8_t[header.keyFrameDataSize]);
        inFile.read(reinterpret_cast<char*>(model->m_KeyFrameData.get()), header.keyFrameDataSize);
        model->m_CurveData.reset(new AnimationCurve[header.numAnimationCurves]);
        inFile.read(reinterpret_cast<char*>(model->m_CurveData.get()), header.numAnimationCurves * sizeof(AnimationCurve));
        model->m_Animations.reset(new AnimationSet[header.numAnimations]);
        inFile.read(reinterpret_cast<char*>(model->m_Animations.get()), header.numAnimations * sizeof(AnimationSet));
    }

    model->m_NumJoints = header.numJoints;
    if (header.numJoints > 0)
    {
        model->m_JointIndices.reset(new uint16_t[header.numJoints]);
        inFile.read(reinterpret_cast<char*>(model->m_JointIndices.get()), header.numJoints * sizeof(uint16_t));
        model->m_JointIBMs.reset(new Matrix4[header.numJoints]);
        inFile.read(reinterpret_cast<char*>(model->m_JointIBMs.get()), header.numJoints * sizeof(Matrix4));
    }

    if (!inFile)
    {
        SetLoadError(errorOut, L"Truncated or unreadable .mini file for: " + filePath);
        return nullptr;
    }

    ModelRenderInitData initData;
    initData.geometryUpload = header.geometrySize > 0 ? &geometryUpload : nullptr;
    initData.geometrySize = header.geometrySize;
    initData.materialConstants = materialConstants.empty() ? nullptr : materialConstants.data();
    initData.numMaterials = header.numMaterials;
    initData.materialTextures = materialTextures.empty() ? nullptr : materialTextures.data();
    initData.textureNames = textureNames.empty() ? nullptr : textureNames.data();
    initData.textureOptions = textureOptions.empty() ? nullptr : textureOptions.data();
    initData.numTextures = header.numTextures;
    initData.basePath = Utility::GetBasePath(filePath);

    std::wstring initError;
    if (!m_ResourceInitializer(*model, initData, initError))
    {
        model->Destroy();
        SetLoadError(errorOut, L"Failed to initialize rendering resources for " + filePath +
            (initError.empty() ? L"." : (L": " + initError)));
        return nullptr;
    }

    std::shared_ptr<const Model> readyModel = std::move(model);
    m_Cache.emplace(cacheKey, readyModel);
    return readyModel;
}
