#include "ModelCache.h"
#include "TextureConvert.h"
#include "../Core/Utility.h"
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <fstream>
#include <map>

#pragma comment(lib, "bcrypt.lib")

using namespace ModelConversion;

namespace
{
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

    struct IndexedRecord
    {
        uint32_t vbOffset, vbSize, vbDepthOffset, vbDepthSize, ibOffset, ibSize;
        uint32_t vbStride, depthStride, ibFormat, drawCount;
    };
    static_assert(sizeof(IndexedRecord) == 40 && sizeof(GraphNode) == 96 && sizeof(AnimationCurve) == 20);

    template<typename T>
    void Append(std::vector<byte>& dest, const T* src, size_t count = 1)
    {
        if (!count)
            return;
        const auto* p = reinterpret_cast<const byte*>(src);
        dest.insert(dest.end(), p, p + count * sizeof(T));
    }

    template<typename T>
    void Append(std::vector<byte>& dest, const std::vector<T>& v)
    {
        Append(dest, v.data(), v.size());
    }

    // Explicit words preserve the legacy layout without serializing compiler bit fields or padding.
    void CommonBlocks(const ModelData& m, std::vector<byte>& nodes, std::vector<byte>& records, std::vector<byte>& tail)
    {
        for (const GraphNode& node : m.m_SceneGraph)
        {
            Append(nodes, &node.xform);
            Append(nodes, &node.rotation);
            Append(nodes, &node.scale);
            const uint32_t flags = node.matrixIdx | (uint32_t(node.hasSibling) << 28) |
                (uint32_t(node.hasChildren) << 29) | (uint32_t(node.staleMatrix) << 30) | (uint32_t(node.skeletonRoot) << 31);
            Append(nodes, &flags);
        }
        Append(records, m.geometries);
        Append(records, m.meshes);
        Append(tail, m.m_MaterialConstants);
        for (const auto& material : m.m_MaterialTextures)
        {
            Append(tail, material.stringIdx, kNumTextures);
            const uint16_t padding = 0;
            Append(tail, &padding);
            Append(tail, &material.addressModes);
        }
        for (const auto& name : m.m_TextureNames)
            Append(tail, name.c_str(), name.size() + 1);
        Append(tail, m.m_TextureOptions);
        Append(tail, m.m_AnimationKeyFrameData);
        for (const auto& curve : m.m_AnimationCurves)
        {
            const uint32_t words[] = {
                curve.targetNode | (uint32_t(curve.targetPath) << 28) | (uint32_t(curve.interpolation) << 30),
                curve.keyFrameOffset | (uint32_t(curve.keyFrameFormat) << 26) | (uint32_t(curve.keyFrameStride) << 29)};
            Append(tail, words, 2);
            Append(tail, &curve.numSegments);
            Append(tail, &curve.startTime);
            Append(tail, &curve.rangeScale);
        }
        Append(tail, m.m_Animations);
        Append(tail, m.m_JointIndices);
        Append(tail, m.m_JointIBMs);
    }

    uint64_t TailSize(const FileHeader& h)
    {
        return uint64_t(h.numMaterials) * (sizeof(MaterialConstantData) + sizeof(MaterialTextureData)) +
            h.stringTableSize + h.numTextures + h.keyFrameDataSize + uint64_t(h.numAnimationCurves) * sizeof(AnimationCurve) +
            uint64_t(h.numAnimations) * sizeof(AnimationSet) + uint64_t(h.numJoints) * (sizeof(uint16_t) + sizeof(Matrix4));
    }
}

bool ModelConversion::FinalizeSourceKey(ModelData& m)
{
    std::vector<byte> nodes, records, tail;
    CommonBlocks(m, nodes, records, tail);
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        return false;
    const auto add = [&](std::vector<byte>& bytes, bool prefix)
    {
        uint64_t size = bytes.size();
        if (prefix && BCryptHashData(hash, reinterpret_cast<byte*>(&size), sizeof(size), 0) < 0)
            return false;
        for (size_t offset = 0; offset < size; )
        {
            const ULONG n = ULONG(std::min<uint64_t>(size - offset, ULONG_MAX));
            if (BCryptHashData(hash, bytes.data() + offset, n, 0) < 0)
                return false;
            offset += n;
        }
        return true;
    };
    const bool ok = BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0 &&
        add(nodes, true) && add(records, true) && add(tail, true) && add(m.sourceRanges, false) &&
        BCryptFinishHash(hash, m.sourceKey, sizeof(m.sourceKey), 0) >= 0;
    if (hash)
        BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(algorithm, 0);
    std::vector<byte>().swap(m.sourceRanges);
    return ok;
}

bool ModelConversion::SaveModel(const std::wstring& filePath, const ModelData& m, GeometryKind kind)
{
    const bool indexed = kind == GeometryKind::Indexed;
    const auto& bytes = indexed ? m.indexedBytes : m.meshletBytes;
    if ((indexed ? m.indexed.size() : m.meshlets.size()) != m.geometries.size() ||
        m.geometries.size() + m.meshes.size() > UINT32_MAX / 20 || bytes.size() > UINT32_MAX ||
        m.m_SceneGraph.size() > UINT32_MAX || m.m_MaterialConstants.size() > UINT32_MAX ||
        m.m_MaterialConstants.size() != m.m_MaterialTextures.size() ||
        m.m_TextureNames.size() != m.m_TextureOptions.size() || m.m_TextureNames.size() > kMissingTexture ||
        m.m_AnimationKeyFrameData.size() > UINT32_MAX || m.m_AnimationCurves.size() > UINT32_MAX ||
        m.m_Animations.size() > UINT32_MAX || m.m_JointIndices.size() > UINT32_MAX ||
        m.m_JointIndices.size() != m.m_JointIBMs.size())
        return false;
    std::vector<byte> nodes, records, tail, descriptors;
    CommonBlocks(m, nodes, records, tail);
    if (indexed)
    {
        for (const auto& d : m.indexed)
        {
            if (d.draws.size() > UINT32_MAX || d.draws.empty())
                return false;
            const IndexedRecord r = {d.vbOffset, d.vbSize, d.vbDepthOffset, d.vbDepthSize, d.ibOffset, d.ibSize,
                d.vbStride, d.depthStride, d.ibFormat, uint32_t(d.draws.size())};
            Append(descriptors, &r);
            Append(descriptors, d.draws);
        }
    }
    else
        Append(descriptors, m.meshlets);

    uint64_t strings = 0;
    for (const auto& name : m.m_TextureNames)
        strings += name.size() + 1;
    if (strings > UINT32_MAX || descriptors.size() > UINT32_MAX)
        return false;

    CacheHeader header = {};
    auto& h = header.common;
    std::memcpy(h.id, "MINI", 4);
    h.version = kMiniFileVersion;
    h.numNodes = uint32_t(m.m_SceneGraph.size());
    h.numMeshes = uint32_t(m.meshes.size());
    h.numMaterials = uint32_t(m.m_MaterialConstants.size());
    h.meshDataSize = uint32_t(records.size());
    h.numTextures = uint32_t(m.m_TextureNames.size());
    h.stringTableSize = uint32_t(strings);
    h.geometrySize = uint32_t(bytes.size());
    h.keyFrameDataSize = uint32_t(m.m_AnimationKeyFrameData.size());
    h.numAnimationCurves = uint32_t(m.m_AnimationCurves.size());
    h.numAnimations = uint32_t(m.m_Animations.size());
    h.numJoints = uint32_t(m.m_JointIndices.size());
    const Vector4 sphere = static_cast<Vector4>(m.m_BoundingSphere);
    const Vector3 lo = m.m_BoundingBox.GetMin(), hi = m.m_BoundingBox.GetMax();
    std::memcpy(h.boundingSphere, &sphere, 16);
    std::memcpy(h.minPos, &lo, 12);
    std::memcpy(h.maxPos, &hi, 12);
    header.kind = kind;
    header.encodingVersion = indexed ? 1 : kMeshletEncodingVersion;
    header.geometryCount = uint32_t(m.geometries.size());
    header.descriptorBytes = uint32_t(descriptors.size());
    std::memcpy(header.sourceKey, m.sourceKey, sizeof(header.sourceKey));
    if (tail.size() != TailSize(h))
        return false;

    static std::atomic<uint32_t> saveSequence{0};
    const std::wstring tempPath = filePath + L".tmp." + std::to_wstring(GetCurrentProcessId()) +
        L"." + std::to_wstring(saveSequence.fetch_add(1, std::memory_order_relaxed));
    std::ofstream out(tempPath, std::ios::binary);
    if (!out)
        return false;
    out.write(reinterpret_cast<const char*>(&header), sizeof(header));
    const std::vector<byte>* blocks[] = {&nodes, &records, &descriptors, &bytes, &tail};
    for (const auto* block : blocks)
        if (!block->empty())
            out.write(reinterpret_cast<const char*>(block->data()), block->size());
    out.close();
    if (out && MoveFileExW(tempPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING))
        return true;
    DeleteFileW(tempPath.c_str());
    return false;
}

namespace
{
    template<typename T>
    T Load(const byte* src)
    {
        T value;
        std::memcpy(&value, src, sizeof(value));
        return value;
    }

    bool ReadV14(Cache& cache, const std::vector<byte>& records, std::wstring& error)
    {
        std::map<std::array<uint32_t, 10>, std::vector<uint32_t>> geometryMap;
        std::vector<GeometryMetadata> metadata;
        std::vector<MeshInstance> instances;
        size_t offset = 0;
        for (uint32_t i = 0; i < cache.header.common.numMeshes; ++i)
        {
            error = L"v14 mesh " + std::to_wstring(i) + L": invalid record length or draw count";
            const size_t remaining = records.size() - offset;
            if (remaining < sizeof(Mesh))
                return false;
            const auto& m = *reinterpret_cast<const Mesh*>(records.data() + offset);
            if (!m.numDraws || Mesh::RecordSize(m.numDraws) > remaining)
                return false;
            auto& matches = geometryMap[{m.vbOffset, m.vbSize, m.vbDepthOffset, m.vbDepthSize,
                m.ibOffset, m.ibSize, m.vbStride, m.depthStride, m.ibFormat, m.vertexFlags}];
            uint32_t id = uint32_t(metadata.size());
            for (uint32_t index : matches)
            {
                const auto& draws = cache.indexed[index].draws;
                if (draws.size() != m.numDraws ||
                    std::memcmp(draws.data(), m.draw, draws.size() * sizeof(IndexedDraw)) != 0)
                    continue;
                if (std::memcmp(&metadata[index].localSphere, m.bounds, sizeof(m.bounds)) != 0)
                {
                    error = L"v14 mesh " + std::to_wstring(i) + L": conflicting bounds for shared geometry";
                    return false;
                }
                id = index;
                break;
            }
            if (id == metadata.size())
            {
                matches.push_back(id);
                metadata.push_back({XMFLOAT4(m.bounds), m.vertexFlags});
                cache.indexed.push_back({m.vbOffset, m.vbSize, m.vbDepthOffset, m.vbDepthSize,
                    m.ibOffset, m.ibSize, m.vbStride, m.depthStride, m.ibFormat,
                    std::vector<IndexedDraw>(m.draw, m.draw + m.numDraws)});
            }
            instances.push_back({id, m.transformIndex, m.materialIndex, m.startJoint, m.numJoints});
            offset += Mesh::RecordSize(m.numDraws);
        }
        if (offset != records.size())
        {
            error = L"v14 mesh records have trailing bytes";
            return false;
        }
        cache.header.geometryCount = uint32_t(metadata.size());
        Append(cache.records, metadata);
        Append(cache.records, instances);
        return true;
    }

    bool ReadDescriptors(Cache& cache, const std::vector<byte>& bytes, std::wstring& error)
    {
        const auto& header = cache.header;
        if (header.kind == GeometryKind::Meshlet)
        {
            if (uint64_t(header.geometryCount) * sizeof(MeshletDescriptor) != bytes.size())
            {
                error = L"Meshlet descriptor length mismatch";
                return false;
            }
            cache.meshlets.resize(header.geometryCount);
            if (!bytes.empty())
                std::memcpy(cache.meshlets.data(), bytes.data(), bytes.size());
            return true;
        }

        size_t offset = 0;
        for (uint32_t i = 0; i < header.geometryCount; ++i)
        {
            error = L"Indexed descriptor " + std::to_wstring(i) + L": invalid record length or draw count";
            if (bytes.size() - offset < sizeof(IndexedRecord))
                return false;
            const auto d = Load<IndexedRecord>(bytes.data() + offset);
            offset += sizeof(d);
            const uint64_t size = uint64_t(d.drawCount) * sizeof(IndexedDraw);
            if (!d.drawCount || size > bytes.size() - offset)
                return false;
            cache.indexed.push_back({d.vbOffset, d.vbSize, d.vbDepthOffset, d.vbDepthSize,
                d.ibOffset, d.ibSize, d.vbStride, d.depthStride, d.ibFormat, std::vector<IndexedDraw>(d.drawCount)});
            std::memcpy(cache.indexed.back().draws.data(), bytes.data() + offset, size);
            offset += size;
        }
        error = L"Indexed descriptors have trailing bytes";
        return offset == bytes.size();
    }

    bool ValidIndexed(const IndexedDescriptor& d, const std::vector<byte>& bytes, uint32_t stride, uint32_t depth)
    {
        const uint32_t index = d.ibFormat == DXGI_FORMAT_R16_UINT ? 2 : d.ibFormat == DXGI_FORMAT_R32_UINT ? 4 : 0;
        const auto valid = [&](uint32_t offset, uint32_t size, uint32_t step)
        {
            return size && size % step == 0 && uint64_t(offset) + size <= bytes.size();
        };
        if (!index || d.vbStride != stride || d.depthStride != depth || d.vbOffset % 4 || d.vbDepthOffset % 4 ||
            d.ibOffset % index || !valid(d.vbOffset, d.vbSize, stride) || !valid(d.vbDepthOffset, d.vbDepthSize, depth) ||
            !valid(d.ibOffset, d.ibSize, index) || d.vbSize / stride != d.vbDepthSize / depth)
            return false;

        const uint32_t count = d.vbSize / stride;
        uint32_t next = 0;
        for (size_t j = 0; j < d.draws.size(); ++j)
        {
            const auto& draw = d.draws[j];
            const uint32_t end = j + 1 == d.draws.size() ? count : d.draws[j + 1].baseVertex;
            if (draw.startIndex != next || !draw.primCount || draw.primCount % 3 ||
                uint64_t(next) + draw.primCount > d.ibSize / index || draw.baseVertex > INT32_MAX ||
                draw.baseVertex >= end || end > count)
                return false;
            for (uint32_t n = 0; n < draw.primCount; ++n)
            {
                const byte* p = bytes.data() + d.ibOffset + (next + n) * index;
                if ((index == 2 ? Load<uint16_t>(p) : Load<uint32_t>(p)) >= end - draw.baseVertex)
                    return false;
            }
            next += draw.primCount;
        }
        return next == d.ibSize / index;
    }

    bool ValidMeshlets(const MeshletDescriptor& g, const std::vector<byte>& bytes, uint32_t stride,
        uint32_t flags, uint64_t& offset, std::wstring& reason)
    {
        reason = L"invalid stream offset, stride or length";
        const auto stream = [&](uint32_t start, uint32_t count, uint32_t size)
        {
            if (start != offset || !count)
                return false;
            offset += uint64_t(count) * size;
            return offset <= bytes.size();
        };
        if (g.attributeFlags != flags || !stream(g.positionOffset, g.vertexCount, 12) ||
            !stream(g.attributeOffset, g.vertexCount, stride - 12) || !stream(g.meshletOffset, g.meshletCount, 16) ||
            !stream(g.meshletTriangleOffset, g.triangleCount, 4) ||
            !stream(g.meshletBoundsOffset, g.meshletCount, 16))
            return false;
        uint64_t v = 0, t = 0;
        for (uint32_t m = 0; m < g.meshletCount; ++m)
        {
            const auto d = Load<MeshletDesc>(bytes.data() + g.meshletOffset + 16 * m);
            const auto b = Load<MeshletBounds>(bytes.data() + g.meshletBoundsOffset + 16 * m);
            if (v != d.vertexFirst || t != d.triangleFirst || !d.vertexCount || d.vertexCount > 64 ||
                !d.triangleCount || d.triangleCount > 126 || v + d.vertexCount > g.vertexCount ||
                t + d.triangleCount > g.triangleCount || !std::isfinite(b.radius) || b.radius < 0)
            {
                reason = L"invalid meshlet range or radius at " + std::to_wstring(m);
                return false;
            }
            for (uint32_t j = 0; j < d.vertexCount; ++j, ++v)
            {
                const auto p = Load<XMFLOAT3>(bytes.data() + g.positionOffset + 12 * v);
                const double x = double(p.x) - b.center.x, y = double(p.y) - b.center.y, z = double(p.z) - b.center.z;
                if (!(x*x + y*y + z*z <= double(b.radius) * b.radius))
                {
                    reason = L"invalid or non-enclosing sphere at " + std::to_wstring(m);
                    return false;
                }
            }
            for (uint32_t j = 0; j < d.triangleCount; ++j, ++t)
            {
                const uint32_t tri = Load<uint32_t>(bytes.data() + g.meshletTriangleOffset + 4 * t);
                if ((tri & 1023) >= d.vertexCount || ((tri >> 10) & 1023) >= d.vertexCount || (tri >> 20) >= d.vertexCount)
                {
                    reason = L"invalid triangle at " + std::to_wstring(t);
                    return false;
                }
            }
        }
        return v == g.vertexCount && t == g.triangleCount;
    }

    bool ValidateGeometry(const Cache& cache, std::wstring& error)
    {
        const auto& h = cache.header.common;
        const uint32_t count = cache.header.geometryCount;
        std::vector<int> cutout(count, -1);
        for (uint32_t i = 0; i < h.numMeshes; ++i)
        {
            const auto mesh = Load<MeshInstance>(cache.records.data() + (size_t(count) + i) * sizeof(MeshInstance));
            if (mesh.geometryID >= count || mesh.nodeIndex >= h.numNodes || mesh.materialIndex >= h.numMaterials ||
                uint64_t(mesh.startJoint) + mesh.numJoints > h.numJoints)
            {
                error = L"invalid geometry, node, material or joint reference at mesh " + std::to_wstring(i);
                return false;
            }
            const auto meta = Load<GeometryMetadata>(cache.records.data() + mesh.geometryID * sizeof(GeometryMetadata));
            const auto material = Load<MaterialConstantData>(cache.tail.data() + mesh.materialIndex * sizeof(MaterialConstantData));
            const int mask = (material.flags & (kMaterialAlphaTest | kMaterialAlphaBlend)) == kMaterialAlphaTest;
            int& previous = cutout[mesh.geometryID];
            if (bool(meta.attributeFlags & kHasSkin) != bool(mesh.numJoints) || (previous != -1 && previous != mask))
            {
                error = L"inconsistent vertex attributes at mesh " + std::to_wstring(i);
                return false;
            }
            previous = mask;
        }
        uint64_t end = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto meta = Load<GeometryMetadata>(cache.records.data() + i * sizeof(GeometryMetadata));
            const auto& b = meta.localSphere;
            const uint32_t flags = meta.attributeFlags;
            const uint32_t skin = flags & kHasSkin ? 16 : 0;
            const uint32_t stride = 16 + (flags & kHasTangent ? 4 : 0) + (flags & kHasUV0 ? 4 : 0) +
                (flags & kHasUV1 ? 4 : 0) + skin;
            std::wstring reason;
            if (cutout[i] < 0 || (flags & ~63u) || (flags & 3) != 3 || !std::isfinite(b.x) ||
                !std::isfinite(b.y) || !std::isfinite(b.z) || !std::isfinite(b.w) || b.w < 0)
                reason = L"invalid flags, bounds or unused geometry";
            else if (cache.header.kind == GeometryKind::Indexed)
            {
                if (ValidIndexed(cache.indexed[i], cache.bytes, stride, 12 + 4 * cutout[i] + skin))
                    continue;
                reason = L"invalid Indexed stream, stride, draw range or index";
            }
            else if (ValidMeshlets(cache.meshlets[i], cache.bytes, stride, flags, end, reason))
                continue;
            error = L"geometry " + std::to_wstring(i) + L": " + reason;
            return false;
        }
        if ((cache.header.kind == GeometryKind::Meshlet && end != cache.bytes.size()) ||
            (count == 0 && !cache.bytes.empty()))
        {
            error = L"unexpected geometry bytes";
            return false;
        }
        return true;
    }
}

namespace
{
    bool ValidateCommon(const Cache& c, std::wstring& error)
    {
        const auto& h = c.header.common;
        uint32_t parents = 0;
        for (uint32_t i = 0; i < h.numNodes; ++i)
        {
            const auto node = Load<GraphNode>(c.nodes.data() + size_t(i) * sizeof(GraphNode));
            const bool end = !node.hasChildren && !node.hasSibling && parents == 0;
            if (node.matrixIdx >= h.numNodes || (i + 1 == h.numNodes) != end ||
                (node.hasChildren && node.hasSibling && parents == kMaxModelGraphStackDepth))
            {
                error = L"invalid transform or hierarchy at node " + std::to_wstring(i);
                return false;
            }
            if (node.hasChildren && node.hasSibling)
                ++parents;
            else if (!node.hasChildren && !node.hasSibling && parents)
                --parents;
        }

        size_t offset = size_t(h.numMaterials) * sizeof(MaterialConstantData);
        for (uint32_t i = 0; i < h.numMaterials; ++i, offset += sizeof(MaterialTextureData))
        {
            const auto mat = Load<MaterialTextureData>(c.tail.data() + offset);
            for (const auto index : mat.stringIdx)
            {
                if (index != kMissingTexture && index >= h.numTextures)
                {
                    error = L"invalid texture index at material " + std::to_wstring(i);
                    return false;
                }
            }
        }
        const size_t end = offset + h.stringTableSize;
        for (uint32_t i = 0; i < h.numTextures; ++i)
        {
            const auto* zero = offset == end ? nullptr :
                static_cast<const byte*>(std::memchr(c.tail.data() + offset, 0, end - offset));
            if (!zero)
            {
                error = L"unterminated texture name " + std::to_wstring(i);
                return false;
            }
            offset = zero - c.tail.data() + 1;
        }
        if (offset != end || bool(h.numAnimations) != bool(h.numAnimationCurves) ||
            bool(h.numAnimations) != bool(h.keyFrameDataSize))
        {
            error = L"invalid string table or animation lengths";
            return false;
        }
        offset += size_t(h.numTextures) + h.keyFrameDataSize;
        for (uint32_t i = 0; i < h.numAnimationCurves; ++i, offset += sizeof(AnimationCurve))
        {
            const auto curve = Load<AnimationCurve>(c.tail.data() + offset);
            const uint32_t stride = curve.keyFrameStride * 4u;
            const uint32_t minStride = curve.targetPath == AnimationCurve::kRotation ?
                (curve.keyFrameFormat == AnimationCurve::kFloat ? 16u :
                    curve.keyFrameFormat >= AnimationCurve::kSNorm16 ? 8u : 4u) : 12u;
            const double lastKey = double(curve.keyFrameOffset) + (double(curve.numSegments) + 1.0) * stride;
            if (curve.targetNode >= h.numNodes || !std::isfinite(curve.numSegments) ||
                curve.numSegments < 0 || !std::isfinite(curve.startTime) || !std::isfinite(curve.rangeScale) ||
                stride < minStride || lastKey > h.keyFrameDataSize || curve.keyFrameFormat > AnimationCurve::kFloat ||
                (curve.targetPath != AnimationCurve::kRotation && curve.keyFrameFormat != AnimationCurve::kFloat))
            {
                error = L"invalid animation curve " + std::to_wstring(i);
                return false;
            }
        }
        for (uint32_t i = 0; i < h.numAnimations; ++i, offset += sizeof(AnimationSet))
        {
            const auto anim = Load<AnimationSet>(c.tail.data() + offset);
            if (!std::isfinite(anim.duration) || anim.duration < 0 ||
                uint64_t(anim.firstCurve) + anim.numCurves > h.numAnimationCurves)
            {
                error = L"invalid animation " + std::to_wstring(i);
                return false;
            }
        }
        for (uint32_t i = 0; i < h.numJoints; ++i, offset += sizeof(uint16_t))
        {
            if (Load<uint16_t>(c.tail.data() + offset) >= h.numNodes)
            {
                error = L"invalid node for joint " + std::to_wstring(i);
                return false;
            }
        }
        return true;
    }
}

bool ModelConversion::ReadCache(const std::wstring& path, Cache& c, std::wstring& error)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    const std::streamoff length = in.tellg();
    in.seekg(0);
    auto& header = c.header;
    auto& h = header.common;
    error = L"invalid or unsupported MINI header";
    if (!in.read(reinterpret_cast<char*>(&h), sizeof(h)) || std::memcmp(h.id, "MINI", 4))
        return false;
    const bool legacy = h.version == 14;
    if (legacy)
        header.kind = GeometryKind::Indexed;
    else if (h.version != kMiniFileVersion ||
        !in.read(reinterpret_cast<char*>(&header.kind), sizeof(header) - sizeof(h)) ||
        (header.kind != GeometryKind::Indexed && header.kind != GeometryKind::Meshlet) ||
        (uint64_t(header.geometryCount) + h.numMeshes) * 20 != h.meshDataSize)
        return false;

    if (!legacy)
    {
        const bool meshlet = header.kind == GeometryKind::Meshlet;
        const uint32_t required = meshlet ? kMeshletEncodingVersion : 1;
        if (header.encodingVersion != required)
        {
            error = std::wstring(meshlet ? L"Meshlet" : L"Indexed") + L" encoding " +
                std::to_wstring(header.encodingVersion) + L" is incompatible. Rebuild from source or provide encoding " +
                std::to_wstring(required) + L".";
            return false;
        }
    }

    const auto lower = Utility::ToLower(path);
    const auto ends = [&](const std::wstring& suffix)
    {
        return lower.size() >= suffix.size() && lower.compare(lower.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if ((ends(L".indexed.mini") && (legacy || header.kind != GeometryKind::Indexed)) ||
        (ends(L".meshlet.mini") && header.kind != GeometryKind::Meshlet))
    {
        error = L"encoding does not match filename";
        return false;
    }
    const uint64_t nodeSize = uint64_t(h.numNodes) * sizeof(GraphNode);
    const uint64_t expected = (legacy ? sizeof(h) : sizeof(header)) + nodeSize + h.meshDataSize +
        header.descriptorBytes + h.geometrySize + TailSize(h);
    error = L"truncated, oversized or misaligned cache sections";
    if (length < 0 || uint64_t(length) != expected || h.geometrySize % 4 || h.meshDataSize % 4 ||
        header.descriptorBytes % 4 || h.numTextures > kMissingTexture || h.numTextures > h.stringTableSize)
        return false;
    const auto read = [&](std::vector<byte>& dest, size_t size)
    {
        dest.resize(size);
        return size == 0 || bool(in.read(reinterpret_cast<char*>(dest.data()), size));
    };
    std::vector<byte> descriptors;
    if (legacy)
    {
        if (!read(c.bytes, h.geometrySize) || !read(c.nodes, nodeSize) || !read(descriptors, h.meshDataSize) ||
            !ReadV14(c, descriptors, error))
            return false;
    }
    else if (!read(c.nodes, nodeSize) || !read(c.records, h.meshDataSize) ||
        !read(descriptors, header.descriptorBytes) || !ReadDescriptors(c, descriptors, error) ||
        !read(c.bytes, h.geometrySize))
        return false;
    if (!read(c.tail, TailSize(h)) || !ValidateCommon(c, error) || !ValidateGeometry(c, error))
        return false;
    error.clear();
    return true;
}

bool ModelConversion::MatchesSource(const Cache& c, const ModelData& m)
{
    if (std::memcmp(c.header.sourceKey, m.sourceKey, 32) != 0)
        return false;
    std::vector<byte> nodes, records, tail;
    CommonBlocks(m, nodes, records, tail);
    const auto& h = c.header.common;
    const Vector4 sphere = static_cast<Vector4>(m.m_BoundingSphere);
    const Vector3 lo = m.m_BoundingBox.GetMin(), hi = m.m_BoundingBox.GetMax();
    return c.nodes == nodes && c.records == records && c.tail == tail &&
        h.numMeshes == m.meshes.size() && h.numMaterials == m.m_MaterialConstants.size() &&
        h.numTextures == m.m_TextureNames.size() && h.numAnimationCurves == m.m_AnimationCurves.size() &&
        h.numAnimations == m.m_Animations.size() && h.numJoints == m.m_JointIndices.size() &&
        !std::memcmp(h.boundingSphere, &sphere, 16) && !std::memcmp(h.minPos, &lo, 12) && !std::memcmp(h.maxPos, &hi, 12);
}

bool ModelConversion::Matches(const Cache& a, const Cache& b)
{
    FileHeader x = a.header.common, y = b.header.common;
    x.geometrySize = y.geometrySize = 0;
    return x.version == kMiniFileVersion && std::memcmp(&x, &y, sizeof(x)) == 0 &&
        a.header.geometryCount == b.header.geometryCount &&
        std::memcmp(a.header.sourceKey, b.header.sourceKey, sizeof(a.header.sourceKey)) == 0 &&
        a.nodes == b.nodes && a.records == b.records && a.tail == b.tail;
}

void ModelConversion::RestoreModel(const Cache& c, const std::wstring& basePath, Model& m)
{
    const auto& h = c.header.common;
    m.m_BoundingSphere = BoundingSphere(XMFLOAT4(h.boundingSphere));
    m.m_BoundingBox = AxisAlignedBox(Vector3(XMFLOAT3(h.minPos)), Vector3(XMFLOAT3(h.maxPos)));
    m.m_NumNodes = h.numNodes;
    m.m_NumAnimations = h.numAnimations;
    m.m_NumJoints = h.numJoints;
    m.hasSkin = h.numJoints != 0;
    if (h.numNodes)
    {
        m.m_SceneGraph = std::make_unique<GraphNode[]>(h.numNodes);
        std::memcpy(m.m_SceneGraph.get(), c.nodes.data(), c.nodes.size());
    }
    m.geometries.resize(c.header.geometryCount);
    m.meshes.resize(h.numMeshes);
    if (!m.meshes.empty())
    {
        const size_t size = m.geometries.size() * sizeof(GeometryMetadata);
        std::memcpy(m.geometries.data(), c.records.data(), size);
        std::memcpy(m.meshes.data(), c.records.data() + size, m.meshes.size() * sizeof(MeshInstance));
    }

    size_t offset = 0;
    const auto read = [&](auto* dest, size_t count)
    {
        if (count)
            std::memcpy(dest, c.tail.data() + offset, count * sizeof(*dest));
        offset += count * sizeof(*dest);
    };
    m.materialConstants.resize(h.numMaterials);
    m.materialTextures.resize(h.numMaterials);
    read(m.materialConstants.data(), h.numMaterials);
    read(m.materialTextures.data(), h.numMaterials);
    std::vector<bool> referenced(h.numTextures);
    for (const auto& material : m.materialTextures)
        for (uint16_t index : material.stringIdx)
            if (index != kMissingTexture)
                referenced[index] = true;
    m.textures.resize(h.numTextures);
    const size_t options = offset + h.stringTableSize;
    for (uint32_t i = 0; i < h.numTextures; ++i)
    {
        const char* name = reinterpret_cast<const char*>(c.tail.data() + offset);
        offset += std::strlen(name) + 1;
        if (referenced[i])
        {
            const auto source = basePath + Utility::UTF8ToWideString(name);
            CompileTextureOnDemand(source, c.tail[options + i]);
            m.textures[i] = TextureManager::LoadDDSFromFile(Utility::RemoveExtension(source) + L".dds");
        }
    }
    offset += h.numTextures;
    if (h.numAnimations)
    {
        m.m_KeyFrameData = std::make_unique<uint8_t[]>(h.keyFrameDataSize);
        m.m_CurveData = std::make_unique<AnimationCurve[]>(h.numAnimationCurves);
        m.m_Animations = std::make_unique<AnimationSet[]>(h.numAnimations);
        read(m.m_KeyFrameData.get(), h.keyFrameDataSize);
        read(m.m_CurveData.get(), h.numAnimationCurves);
        read(m.m_Animations.get(), h.numAnimations);
    }
    if (h.numJoints)
    {
        m.m_JointIndices = std::make_unique<uint16_t[]>(h.numJoints);
        m.m_JointIBMs = std::make_unique<Matrix4[]>(h.numJoints);
        read(m.m_JointIndices.get(), h.numJoints);
        read(m.m_JointIBMs.get(), h.numJoints);
    }
}
