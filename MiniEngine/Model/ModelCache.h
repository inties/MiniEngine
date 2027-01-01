#pragma once

#include "ModelLoader.h"

namespace ModelConversion
{
    struct CacheHeader
    {
        FileHeader common;
        GeometryKind kind;
        uint32_t encodingVersion, geometryCount, descriptorBytes;
        uint8_t sourceKey[32];
    };
    static_assert(sizeof(FileHeader) == 92 && sizeof(CacheHeader) == 140);

    struct Cache
    {
        CacheHeader header = {};
        std::vector<byte> nodes, records, tail, bytes;
        std::vector<IndexedDescriptor> indexed;
        std::vector<MeshletDescriptor> meshlets;
    };

    bool ReadCache(const std::wstring& path, Cache& cache, std::wstring& error);
    bool MatchesSource(const Cache& cache, const ModelData& source);
    bool Matches(const Cache& a, const Cache& b);
    void RestoreModel(const Cache& cache, const std::wstring& basePath, Model& model);
}
