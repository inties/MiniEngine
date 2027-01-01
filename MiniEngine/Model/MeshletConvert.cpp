#include "MeshConvert.h"
#include "ModelLoader.h"
#include <DirectXMesh.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

using namespace ModelConversion;

namespace
{
    constexpr uint32_t MaxVertices = 64, MaxTriangles = 126;

    // A new range always starts a new meshlet, even when the preceding one still has room.
    void AppendOrdered(const Primitive& p, uint32_t base, std::vector<MeshletDesc>& descs,
        std::vector<uint32_t>& vertices, std::vector<uint32_t>& triangles)
    {
        size_t i = 0;
        while (i < p.indices.size())
        {
            MeshletDesc d = {uint32_t(vertices.size()), 0, uint32_t(triangles.size()), 0};
            while (i < p.indices.size() && d.triangleCount < MaxTriangles)
            {
                const size_t before = vertices.size();
                uint32_t packed = 0;
                for (uint32_t j = 0; j < 3; ++j)
                {
                    const uint32_t v = base + p.indices[i + j];
                    const auto first = vertices.begin() + d.vertexFirst;
                    const uint32_t local = uint32_t(std::find(first, vertices.end(), v) - first);
                    if (local == d.vertexCount)
                    {
                        vertices.push_back(v);
                        ++d.vertexCount;
                    }
                    packed |= local << (10 * j);
                }
                if (d.vertexCount > MaxVertices)
                {
                    vertices.resize(before);
                    d.vertexCount = uint32_t(before) - d.vertexFirst;
                    break;
                }
                triangles.push_back(packed);
                ++d.triangleCount;
                i += 3;
            }
            descs.push_back(d);
        }
    }

    MeshletBounds ComputeBounds(const Primitive& p, const uint32_t* vertices, uint32_t count, uint32_t base)
    {
        using namespace DirectX;
        auto position = [&](uint32_t i) { return XMLoadFloat3(&p.position[vertices[i] - base]); };
        XMVECTOR lo = position(0), hi = lo;
        for (uint32_t i = 1; i < count; ++i)
        {
            lo = XMVectorMin(lo, position(i));
            hi = XMVectorMax(hi, position(i));
        }
        MeshletBounds bounds;
        XMStoreFloat3(&bounds.center, XMVectorScale(XMVectorAdd(lo, hi), 0.5f));
        double radius2 = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& v = p.position[vertices[i] - base];
            const double x = double(v.x) - bounds.center.x;
            const double y = double(v.y) - bounds.center.y;
            const double z = double(v.z) - bounds.center.z;
            radius2 = std::max(radius2, x * x + y * y + z * z);
        }
        bounds.radius = std::nextafter(float(std::sqrt(radius2)), std::numeric_limits<float>::infinity());
        return bounds;
    }
}

bool ModelConversion::EncodeMeshlets(ModelData& model, const std::vector<const Primitive*>& ranges, bool transparent)
{
    std::vector<MeshletDesc> descs;
    std::vector<uint32_t> vertices, triangles;
    std::vector<MeshletBounds> bounds;
    auto& bytes = model.meshletBytes;
    MeshletDescriptor geometry = {};
    const uint32_t stride = ranges.front()->vertexStride;
    std::vector<byte> packed;
    geometry.attributeFlags = ranges.front()->vertexFlags;
    for (const Primitive* p : ranges)
    {
        const uint64_t size = uint64_t(p->vertexCount) * p->vertexStride;
        if (packed.size() + size > UINT32_MAX || vertices.size() + p->indices.size() > UINT32_MAX ||
            (triangles.size() + p->indices.size() / 3) * 4 > UINT32_MAX)
            return false;
        const uint32_t base = uint32_t(packed.size() / stride);
        packed.resize(packed.size() + size);
        if (!WriteVertices(*p, packed.data() + packed.size() - size))
            return false;

        std::vector<DirectX::Meshlet> groups;
        std::vector<uint8_t> unique;
        std::vector<DirectX::MeshletTriangle> faces;
        if (!transparent && FAILED(DirectX::ComputeMeshlets(p->indices.data(), p->indices.size() / 3,
            p->position.get(), p->vertexCount, nullptr, groups, unique, faces, MaxVertices, MaxTriangles)))
            return false;
        // DirectXMesh can omit degenerate triangles. Preserve them and their multiplicity.
        if (transparent || faces.size() != p->indices.size() / 3)
            AppendOrdered(*p, base, descs, vertices, triangles);
        else
        {
            for (const auto& g : groups)
                descs.push_back({uint32_t(vertices.size()) + g.VertOffset, g.VertCount,
                    uint32_t(triangles.size()) + g.PrimOffset, g.PrimCount});
            for (size_t j = 0; j < unique.size(); j += sizeof(uint32_t))
            {
                uint32_t index;
                std::memcpy(&index, unique.data() + j, sizeof(index));
                vertices.push_back(base + index);
            }
            for (const auto& face : faces)
                triangles.push_back(face.i0 | (face.i1 << 10) | (face.i2 << 20));
        }
        while (bounds.size() < descs.size())
        {
            const auto& d = descs[bounds.size()];
            bounds.push_back(ComputeBounds(*p, vertices.data() + d.vertexFirst, d.vertexCount, base));
        }
    }

    const uint64_t vertexBytes = uint64_t(vertices.size()) * stride;
    if (bytes.size() + vertexBytes + descs.size() * 32 + triangles.size() * 4 > UINT32_MAX)
        return false;
    geometry.positionOffset = uint32_t(bytes.size());
    geometry.attributeOffset = geometry.positionOffset + uint32_t(vertices.size()) * 12;
    geometry.vertexCount = uint32_t(vertices.size());
    bytes.resize(bytes.size() + vertexBytes);
    for (size_t i = 0; i < vertices.size(); ++i)
    {
        const byte* src = packed.data() + size_t(vertices[i]) * stride;
        std::memcpy(bytes.data() + geometry.positionOffset + 12 * i, src, 12);
        std::memcpy(bytes.data() + geometry.attributeOffset + (stride - 12) * i, src + 12, stride - 12);
    }

    const auto append = [&](const auto& stream)
    {
        const auto start = uint32_t(bytes.size());
        const auto* data = reinterpret_cast<const byte*>(stream.data());
        bytes.insert(bytes.end(), data, data + stream.size() * sizeof(stream[0]));
        return start;
    };
    geometry.meshletOffset = append(descs);
    geometry.meshletCount = uint32_t(descs.size());
    geometry.meshletTriangleOffset = append(triangles);
    geometry.triangleCount = uint32_t(triangles.size());
    geometry.meshletBoundsOffset = append(bounds);
    model.meshlets.push_back(geometry);
    return true;
}
