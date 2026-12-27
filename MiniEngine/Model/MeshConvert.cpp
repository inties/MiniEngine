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

#include "MeshConvert.h"
#include "TextureConvert.h"
#include "glTF.h"
#include "Model.h"
#include "IndexOptimizePostTransform.h"
#include "../Core/VectorMath.h"
#include "DirectXMesh.h"
#include <numeric>

using namespace DirectX;
using namespace glTF;
using namespace Math;

static DXGI_FORMAT JointIndexFormat(const Accessor& accessor)
{
    switch (accessor.componentType)
    {
    case Accessor::kUnsignedByte:  return DXGI_FORMAT_R8G8B8A8_UINT;
    case Accessor::kUnsignedShort: return DXGI_FORMAT_R16G16B16A16_UINT;
    default:
        ASSERT("Invalid joint index format");
        return DXGI_FORMAT_UNKNOWN;
    }
}

static DXGI_FORMAT AccessorFormat(const Accessor& accessor)
{
    switch (accessor.componentType)
    {
    case Accessor::kUnsignedByte:
        switch (accessor.type)
        {
        case Accessor::kScalar: return DXGI_FORMAT_R8_UNORM;
        case Accessor::kVec2:   return DXGI_FORMAT_R8G8_UNORM;
        default:                return DXGI_FORMAT_R8G8B8A8_UNORM;
        }
    case Accessor::kUnsignedShort:
        switch (accessor.type)
        {
        case Accessor::kScalar: return DXGI_FORMAT_R16_UNORM;
        case Accessor::kVec2:   return DXGI_FORMAT_R16G16_UNORM;
        default:                return DXGI_FORMAT_R16G16B16A16_UNORM;
        }
    case Accessor::kFloat:
        switch (accessor.type)
        {
        case Accessor::kScalar: return DXGI_FORMAT_R32_FLOAT;
        case Accessor::kVec2:   return DXGI_FORMAT_R32G32_FLOAT;
        case Accessor::kVec3:   return DXGI_FORMAT_R32G32B32_FLOAT;
        default:                return DXGI_FORMAT_R32G32B32A32_FLOAT;
        }
    default:
        ASSERT("Invalid accessor format");
        return DXGI_FORMAT_UNKNOWN;
    }
}

static void ComputePrimitiveBoundsFromPositions(
    const XMFLOAT3* positions,
    uint32_t vertexCount,
    const float minPos[3],
    const float maxPos[3],
    const Matrix4& localToObject,
    Math::BoundingSphere* outBoundsLS,
    AxisAlignedBox* outBBoxLS,
    Math::BoundingSphere& outBoundsOS,
    AxisAlignedBox& outBBoxOS)
{
    Vector3 sphereCenterLS = (Vector3(*(const XMFLOAT3*)minPos) + Vector3(*(const XMFLOAT3*)maxPos)) * 0.5f;
    Scalar maxRadiusLSSq(kZero);

    // Object space bounds
    Vector3 sphereCenterOS = Vector3(localToObject * Vector4(sphereCenterLS));
    Scalar maxRadiusOSSq(kZero);

    if (outBBoxLS != nullptr)
        *outBBoxLS = AxisAlignedBox(kZero);
    outBBoxOS = AxisAlignedBox(kZero);

    for (uint32_t v = 0; v < vertexCount; ++v)
    {
        Vector3 positionLS = Vector3(positions[v]);
        if (outBoundsLS != nullptr)
            maxRadiusLSSq = Max(maxRadiusLSSq, LengthSquare(sphereCenterLS - positionLS));
        if (outBBoxLS != nullptr)
            outBBoxLS->AddPoint(positionLS);

        Vector3 positionOS = Vector3(localToObject * Vector4(positionLS));
        maxRadiusOSSq = Max(maxRadiusOSSq, LengthSquare(sphereCenterOS - positionOS));
        outBBoxOS.AddPoint(positionOS);
    }

    if (outBoundsLS != nullptr)
        *outBoundsLS = Math::BoundingSphere(sphereCenterLS, Sqrt(maxRadiusLSSq));
    outBoundsOS = Math::BoundingSphere(sphereCenterOS, Sqrt(maxRadiusOSSq));
    ASSERT(outBoundsOS.GetRadius() > 0.0f);
}

void ModelConversion::ComputeMeshObjectBounds(
    const glTF::Mesh& srcMesh,
    const Matrix4& localToObject,
    Math::BoundingSphere& boundingSphere,
    AxisAlignedBox& boundingBox)
{
    Math::BoundingSphere sphereOS(kZero);
    AxisAlignedBox bboxOS(kZero);

    for (const glTF::Primitive& inPrim : srcMesh.primitives)
    {
        if (inPrim.indices != nullptr && inPrim.mode != 4)
            continue;

        const Accessor* posAttrib = inPrim.attributes[glTF::Primitive::kPosition];
        ASSERT(posAttrib != nullptr, "Must have POSITION");
        const uint32_t vertexCount = posAttrib->count;

        const D3D12_INPUT_ELEMENT_DESC posElement =
        {
            "POSITION", 0, AccessorFormat(*posAttrib), 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0
        };

        VBReader vbr;
        ASSERT_SUCCEEDED(vbr.Initialize({ &posElement, 1 }));
        ASSERT_SUCCEEDED(vbr.AddStream(posAttrib->dataPtr, vertexCount, 0, posAttrib->stride));

        std::unique_ptr<XMFLOAT3[]> positions(new XMFLOAT3[vertexCount]);
        ASSERT_SUCCEEDED(vbr.Read(positions.get(), "POSITION", 0, vertexCount));

        Math::BoundingSphere primSphereOS(kZero);
        AxisAlignedBox primBBoxOS(kZero);
        ComputePrimitiveBoundsFromPositions(
            positions.get(), vertexCount, inPrim.minPos, inPrim.maxPos,
            localToObject, nullptr, nullptr, primSphereOS, primBBoxOS);

        sphereOS = sphereOS.Union(primSphereOS);
        bboxOS.AddBoundingBox(primBBoxOS);
    }

    boundingSphere = sphereOS;
    boundingBox = bboxOS;
}

bool ModelConversion::ExtractPrimitive(Primitive& outPrim, const glTF::Primitive& inPrim,
    const Math::Matrix4& localToObject, bool skinned)
{
    const uint32_t vertexCount = inPrim.attributes[0]->count;
    const uint32_t indexCount = inPrim.indices ? inPrim.indices->count : vertexCount;
    if (inPrim.mode != 4 || !vertexCount || !indexCount || indexCount % 3 != 0)
        return false;

    outPrim.vertexCount = vertexCount;
    outPrim.indices.resize(indexCount);
    uint32_t* indices = outPrim.indices.data();
    if (!inPrim.indices)
        std::iota(indices, indices + indexCount, 0u);
    else if (inPrim.indices->componentType == Accessor::kUnsignedInt)
        OptimizeFaces(reinterpret_cast<const uint32_t*>(inPrim.indices->dataPtr), indexCount, indices, 64);
    else if (inPrim.indices->componentType == Accessor::kUnsignedShort)
    {
        std::vector<uint16_t> optimized(indexCount);
        OptimizeFaces(reinterpret_cast<const uint16_t*>(inPrim.indices->dataPtr), indexCount, optimized.data(), 64);
        std::copy(optimized.begin(), optimized.end(), indices);
    }
    else
        return false;

    const uint32_t maxIndex = *std::max_element(indices, indices + indexCount);
    if (maxIndex >= vertexCount)
        return false;
    outPrim.index32 = maxIndex > UINT16_MAX;

    const bool HasNormals = inPrim.attributes[glTF::Primitive::kNormal] != nullptr;
    const bool HasTangents = inPrim.attributes[glTF::Primitive::kTangent] != nullptr;
    const bool HasUV0 = inPrim.attributes[glTF::Primitive::kTexcoord0] != nullptr;
    const bool HasUV1 = inPrim.attributes[glTF::Primitive::kTexcoord1] != nullptr;
    const bool HasJoints = inPrim.attributes[glTF::Primitive::kJoints0] != nullptr;
    const bool HasWeights = inPrim.attributes[glTF::Primitive::kWeights0] != nullptr;
    const bool HasSkin = skinned && HasJoints && HasWeights;
    
    std::vector<D3D12_INPUT_ELEMENT_DESC> InputElements;
    InputElements.push_back({"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, glTF::Primitive::kPosition});
    if (HasNormals)
    {
        InputElements.push_back({"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, glTF::Primitive::kNormal });
    }
    if (HasTangents)
    {
        InputElements.push_back({"TANGENT", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,  glTF::Primitive::kTangent });
    }
    if (HasUV0)
    {
        InputElements.push_back({ "TEXCOORD", 0,
            AccessorFormat(*inPrim.attributes[glTF::Primitive::kTexcoord0]),
            glTF::Primitive::kTexcoord0 });
    }
    if (HasUV1)
    {
        InputElements.push_back({ "TEXCOORD", 1,
            AccessorFormat(*inPrim.attributes[glTF::Primitive::kTexcoord1]),
            glTF::Primitive::kTexcoord1 });
    }
    if (HasSkin)
    {
        InputElements.push_back({ "BLENDINDICES", 0,
            JointIndexFormat(*inPrim.attributes[glTF::Primitive::kJoints0]),
            glTF::Primitive::kJoints0 });
        InputElements.push_back({ "BLENDWEIGHT", 0,
            AccessorFormat(*inPrim.attributes[glTF::Primitive::kWeights0]), 
            glTF::Primitive::kWeights0 });
    }

    VBReader vbr;
    vbr.Initialize({InputElements.data(), (uint32_t)InputElements.size()});

    for (uint32_t i = 0; i < glTF::Primitive::kNumAttribs; ++i)
    {
        Accessor* attrib = inPrim.attributes[i];
        if (attrib)
            vbr.AddStream(attrib->dataPtr, vertexCount, i, attrib->stride);
    }

    const glTF::Material& material = *inPrim.material;

    auto& position = outPrim.position;
    auto& normal = outPrim.normal;
    auto& tangent = outPrim.tangent;
    auto& texcoord0 = outPrim.texcoord0;
    auto& texcoord1 = outPrim.texcoord1;
    auto& joints = outPrim.joints;
    auto& weights = outPrim.weights;
    position.reset(new XMFLOAT3[vertexCount]);
    normal.reset(new XMFLOAT3[vertexCount]);

    if (FAILED(vbr.Read(position.get(), "POSITION", 0, vertexCount))) return false;
    ComputePrimitiveBoundsFromPositions(
        position.get(), vertexCount, inPrim.minPos, inPrim.maxPos,
        localToObject, &outPrim.m_BoundsLS, &outPrim.m_BBoxLS,
        outPrim.m_BoundsOS, outPrim.m_BBoxOS);

    if (HasNormals)
    {
        if (FAILED(vbr.Read(normal.get(), "NORMAL", 0, vertexCount))) return false;
    }
    else
    {
        const size_t faceCount = indexCount / 3;

        if (FAILED(ComputeNormals(indices, faceCount, position.get(), vertexCount, CNORM_DEFAULT, normal.get())))
            return false;
    }

    if (HasUV0)
    {
        texcoord0.reset(new XMFLOAT2[vertexCount]);
        if (FAILED(vbr.Read(texcoord0.get(), "TEXCOORD", 0, vertexCount))) return false;
    }

    if (HasUV1)
    {
        texcoord1.reset(new XMFLOAT2[vertexCount]);
        if (FAILED(vbr.Read(texcoord1.get(), "TEXCOORD", 1, vertexCount))) return false;
    }

    if (HasTangents)
    {
        tangent.reset(new XMFLOAT4[vertexCount]);
        if (FAILED(vbr.Read(tangent.get(), "TANGENT", 0, vertexCount))) return false;
    }
    else
    {
        const auto& uv = material.normalUV ? texcoord1 : texcoord0;
        if (uv)
        {
            tangent.reset(new XMFLOAT4[vertexCount]);
            if (FAILED(ComputeTangentFrame(indices, indexCount / 3, position.get(), normal.get(), uv.get(),
                vertexCount, tangent.get())))
                return false;
        }
    }

    if (HasSkin)
    {
        joints.reset(new XMFLOAT4[vertexCount]);
        weights.reset(new XMFLOAT4[vertexCount]);
        if (FAILED(vbr.Read(joints.get(), "BLENDINDICES", 0, vertexCount))) return false;
        if (FAILED(vbr.Read(weights.get(), "BLENDWEIGHT", 0, vertexCount))) return false;
    }

    outPrim.vertexFlags = kHasPosition | kHasNormal | (tangent ? kHasTangent : 0) |
        (HasUV0 ? kHasUV0 : 0) | (HasUV1 ? kHasUV1 : 0) | (HasSkin ? kHasSkin : 0);
    outPrim.vertexStride = 16 + (tangent ? 4 : 0) + (HasUV0 ? 4 : 0) + (HasUV1 ? 4 : 0) + (HasSkin ? 16 : 0);
    outPrim.depthStride = 12 + (material.alphaTest ? 4 : 0) + (HasSkin ? 16 : 0);
    outPrim.baseColorUV = material.baseColorUV;
    outPrim.cutout = material.alphaTest;
    outPrim.materialIdx = material.index;
    return true;
}

bool ModelConversion::WriteVertices(const Primitive& prim, uint8_t* vertices)
{
    const uint32_t vertexCount = prim.vertexCount;
    const bool HasSkin = (prim.vertexFlags & kHasSkin) != 0;
    std::vector<D3D12_INPUT_ELEMENT_DESC> OutputElements;

    OutputElements.push_back({"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    OutputElements.push_back({"NORMAL", 0, DXGI_FORMAT_R10G10B10A2_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    if (prim.tangent.get())
    {
        OutputElements.push_back({"TANGENT", 0, DXGI_FORMAT_R10G10B10A2_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    }
    if (prim.texcoord0.get())
    {
        OutputElements.push_back({"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    }
    if (prim.texcoord1.get())
    {
        OutputElements.push_back({"TEXCOORD", 1, DXGI_FORMAT_R16G16_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    }
    if (HasSkin)
    {
        OutputElements.push_back({ "BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, D3D12_APPEND_ALIGNED_ELEMENT });
        OutputElements.push_back({ "BLENDWEIGHT", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT });
    }

    D3D12_INPUT_LAYOUT_DESC layout = {OutputElements.data(), (uint32_t)OutputElements.size()};

    VBWriter vbw;
    if (FAILED(vbw.Initialize(layout))) return false;

    if (FAILED(vbw.AddStream(vertices, vertexCount, 0, prim.vertexStride)))
        return false;

    if (FAILED(vbw.Write( prim.position.get(), "POSITION", 0, vertexCount ))) return false;
    if (FAILED(vbw.Write( prim.normal.get(), "NORMAL", 0, vertexCount, true ))) return false;
    if (prim.tangent && FAILED(vbw.Write( prim.tangent.get(), "TANGENT", 0, vertexCount, true )))
        return false;
    if (prim.texcoord0 && FAILED(vbw.Write( prim.texcoord0.get(), "TEXCOORD", 0, vertexCount )))
        return false;
    if (prim.texcoord1 && FAILED(vbw.Write( prim.texcoord1.get(), "TEXCOORD", 1, vertexCount )))
        return false;
    if (HasSkin)
    {
        if (FAILED(vbw.Write(prim.joints.get(), "BLENDINDICES", 0, vertexCount))) return false;
        if (FAILED(vbw.Write(prim.weights.get(), "BLENDWEIGHT", 0, vertexCount))) return false;
    }

    return true;
}

bool ModelConversion::WriteDepthVertices(const Primitive& prim, uint8_t* vertices)
{
    const uint32_t vertexCount = prim.vertexCount;
    const bool HasSkin = (prim.vertexFlags & kHasSkin) != 0;
    const bool cutout = prim.cutout;
    std::vector<D3D12_INPUT_ELEMENT_DESC> DepthElements;
    DepthElements.push_back({"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    if (cutout)
    {
        DepthElements.push_back({"TEXCOORD", 0, DXGI_FORMAT_R16G16_FLOAT, 0, D3D12_APPEND_ALIGNED_ELEMENT});
    }
    if (HasSkin)
    {
        DepthElements.push_back({ "BLENDINDICES", 0, DXGI_FORMAT_R16G16B16A16_UINT, 0, D3D12_APPEND_ALIGNED_ELEMENT });
        DepthElements.push_back({ "BLENDWEIGHT", 0, DXGI_FORMAT_R16G16B16A16_UNORM, 0, D3D12_APPEND_ALIGNED_ELEMENT });
    }

    VBWriter dvbw;
    if (FAILED(dvbw.Initialize({DepthElements.data(), (uint32_t)DepthElements.size()}))) return false;

    if (FAILED(dvbw.AddStream(vertices, vertexCount, 0, prim.depthStride)))
        return false;

    if (FAILED(dvbw.Write( prim.position.get(), "POSITION", 0, vertexCount ))) return false;
    if (cutout)
    {
        const XMFLOAT2* cutoutUV = prim.baseColorUV ? prim.texcoord1.get() : prim.texcoord0.get();
        if (cutoutUV && FAILED(dvbw.Write(cutoutUV, "TEXCOORD", 0, vertexCount)))
            return false;
    }
    if (HasSkin)
    {
        if (FAILED(dvbw.Write(prim.joints.get(), "BLENDINDICES", 0, vertexCount))) return false;
        if (FAILED(dvbw.Write(prim.weights.get(), "BLENDWEIGHT", 0, vertexCount))) return false;
    }

    return true;
}
