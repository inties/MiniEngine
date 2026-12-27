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

#include "ModelCache.h"
#include "Model.h"
#include "glTF.h"
#include "ModelH3D.h"
#include "../Core/Utility.h"

#include <algorithm>
#include <cstring>
#include <exception>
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

bool ModelConversion::ConvertModel(const std::wstring& filePath, ModelData& model, std::wstring& error)
{
    const auto ext = Utility::ToLower(Utility::GetFileExtension(filePath));
    error = L"Failed to convert model " + filePath;
    if (ext == L"gltf" || ext == L"glb")
    {
        try
        {
            glTF::Asset asset(filePath);
            if (!BuildModel(model, asset))
                return false;
        }
        catch (const std::exception& ex)
        {
            error += L": " + Utility::UTF8ToWideString(ex.what());
            return false;
        }
    }
    else if (ext == L"h3d")
    {
        ModelH3D source;
        if (!source.Load(filePath) || !source.BuildModel(model, Utility::GetBasePath(filePath)))
            return false;
    }
    else
    {
        error = L"Unsupported model file extension: " + filePath;
        return false;
    }
    if (!FinalizeSourceKey(model))
    {
        error = L"Could not compute source key for " + filePath;
        return false;
    }
    error.clear();
    return true;
}

namespace
{
    struct CacheFile
    {
        std::wstring path;
        std::unique_ptr<Cache> data;
        std::wstring issue;

        void Read(int64_t sourceTime)
        {
            struct _stat64 info = {};
            data.reset();
            if (_wstat64(path.c_str(), &info) != 0)
                return;
            if (sourceTime > info.st_mtime)
            {
                issue = path + L": out of date";
                return;
            }
            auto candidate = std::make_unique<Cache>();
            if (!ReadCache(path, *candidate, issue))
            {
                issue = path + L": " + issue;
                Utility::Printf(L"[Model] %ls\n", issue.c_str());
                return;
            }
            data = std::move(candidate);
        }
    };

    bool PrepareIndexedUpload(std::unique_ptr<IndexedUpload>& output, Cache& cache)
    {
        output = std::make_unique<IndexedUpload>();
        output->descriptors = std::move(cache.indexed);
        output->bytes = uint32_t(cache.bytes.size());
        output->buffer = std::make_unique<UploadBuffer>();
        output->buffer->Create(L"Model Data Upload", output->bytes);
        if (!output->buffer->GetResource())
            return false;
        void* dest = output->buffer->Map();
        if (!dest)
            return false;
        std::memcpy(dest, cache.bytes.data(), output->bytes);
        output->buffer->Unmap();
        return true;
    }
}

std::shared_ptr<const Model> ModelLoader::Load(const std::wstring& filePath, std::wstring* errorOut)
{
    const auto fail = [&](const std::wstring& message) -> std::shared_ptr<const Model>
    {
        SetLoadError(errorOut, message);
        return nullptr;
    };
    if (filePath.empty())
        return fail(L"Model path is empty.");
    const std::wstring cacheKey = NormalizeCacheKey(filePath);
    auto cached = m_Cache.find(cacheKey);
    if (cached != m_Cache.end())
        return cached->second;

    auto stem = Utility::RemoveExtension(filePath);
    const bool mini = Utility::ToLower(Utility::GetFileExtension(filePath)) == L"mini";
    const auto suffix = Utility::ToLower(Utility::GetFileExtension(stem));
    if (mini && (suffix == L"indexed" || suffix == L"meshlet"))
        stem = Utility::RemoveExtension(stem);

    struct _stat64 source = {};
    const bool hasSource = !mini && _wstat64(filePath.c_str(), &source) == 0;
    const int64_t stamp = hasSource ? source.st_mtime : 0;
    CacheFile indexed{stem + L".indexed.mini"}, meshlet{stem + L".meshlet.mini"}, plain{stem + L".mini"};
    if (!hasSource || !m_ForceRebuild)
    {
        indexed.Read(stamp);
        meshlet.Read(stamp);
        if (!indexed.data || !meshlet.data)
        {
            plain.Read(stamp);
            if (plain.data && plain.data->header.common.version == kMiniFileVersion)
            {
                auto& slot = plain.data->header.kind == GeometryKind::Indexed ? indexed : meshlet;
                if (!slot.data)
                    slot.data = std::move(plain.data);
            }
        }
    }

    const bool mismatch = indexed.data && meshlet.data && !Matches(*indexed.data, *meshlet.data);
    if (hasSource && (!indexed.data || !meshlet.data || mismatch))
    {
        ModelData model;
        model.buildIndexed = !indexed.data || mismatch;
        model.buildMeshlets = !meshlet.data || mismatch;
        std::wstring error;
        if (!ConvertModel(filePath, model, error))
            return fail(error);
        const auto update = [&](CacheFile& file, GeometryKind kind)
        {
            if (file.data && MatchesSource(*file.data, model))
                return true;
            if (!SaveModel(file.path, model, kind))
            {
                file.issue = L"Failed to write " + file.path;
                return false;
            }
            file.Read(0);
            return file.data != nullptr;
        };
        if ((model.buildIndexed && !update(indexed, GeometryKind::Indexed)) ||
            (model.buildMeshlets && !update(meshlet, GeometryKind::Meshlet)))
            return fail(L"Failed to publish geometry caches for " + filePath + L" " + indexed.issue + L" " + meshlet.issue);
        if (!Matches(*indexed.data, *meshlet.data))
        {
            // A single missing encoding can expose stale input in the surviving file.
            ModelData other;
            other.buildIndexed = !model.buildIndexed;
            other.buildMeshlets = !model.buildMeshlets;
            if ((!other.buildIndexed && !other.buildMeshlets) || !ConvertModel(filePath, other, error))
                return fail(L"Geometry source mismatch for " + filePath + L" " + error);
            auto& file = other.buildIndexed ? indexed : meshlet;
            if (!SaveModel(file.path, other, other.buildIndexed ? GeometryKind::Indexed : GeometryKind::Meshlet))
                return fail(L"Failed to publish " + file.path);
            file.Read(0);
            if (!file.data || !Matches(*indexed.data, *meshlet.data))
                return fail(L"Geometry source mismatch after rebuilding " + file.path);
        }
    }
    else if (!hasSource)
    {
        if (mismatch)
        {
            Utility::Printf(L"[Model] %ls: source mismatch with %ls, disabling Meshlet.\n",
                meshlet.path.c_str(), indexed.path.c_str());
            meshlet.data.reset();
        }
        if (!indexed.data && !meshlet.data && plain.data && plain.data->header.common.version == 14)
            indexed.data = std::move(plain.data);
    }

    if (!indexed.data && !meshlet.data)
        return fail(L"No valid model cache for " + filePath + L" " + indexed.issue + L" " + meshlet.issue + L" " + plain.issue);
    const Cache& common = indexed.data ? *indexed.data : *meshlet.data;
    auto model = std::make_shared<Model>();
    RestoreModel(common, Utility::GetBasePath(filePath), *model);
    if (!model->geometries.empty())
    {
        GeometryUpload upload;
        if (indexed.data && !PrepareIndexedUpload(upload.indexed, *indexed.data))
            return fail(L"Could not create geometry upload for " + filePath);
        if (meshlet.data)
        {
            upload.meshlet = std::make_unique<MeshletUpload>();
            upload.meshlet->descriptors = std::move(meshlet.data->meshlets);
            upload.meshlet->bytes = std::move(meshlet.data->bytes);
        }
        m_Pending.emplace(model.get(), std::move(upload));
    }
    m_Cache.emplace(cacheKey, model);
    return model;
}
