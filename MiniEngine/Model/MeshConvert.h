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
// Author:  James Stanard
//

#pragma once

#include "glTF.h"
#include "../Core/Math/BoundingSphere.h"
#include "../Core/Math/BoundingBox.h"

#include <cstdint>
#include <string>

namespace ModelConversion
{
    using namespace Math;

    struct Primitive
    {
        BoundingSphere m_BoundsLS;  // local space bounds
        BoundingSphere m_BoundsOS;  // object space bounds
        AxisAlignedBox m_BBoxLS;       // local space AABB
        AxisAlignedBox m_BBoxOS;       // object space AABB
        std::unique_ptr<DirectX::XMFLOAT3[]> position, normal;
        std::unique_ptr<DirectX::XMFLOAT4[]> tangent, joints, weights;
        std::unique_ptr<DirectX::XMFLOAT2[]> texcoord0, texcoord1;
        std::vector<uint32_t> indices;
        uint32_t vertexCount;
        uint32_t materialIdx;
        uint8_t vertexFlags;
        uint8_t vertexStride;
        uint8_t depthStride;
        bool baseColorUV, cutout;
        bool index32;
    };

    struct ModelData;
    bool EncodeMeshlets(ModelData& model, const std::vector<const Primitive*>& ranges, bool transparent);
    bool WriteVertices(const Primitive& prim, uint8_t* vertices);
    bool WriteDepthVertices(const Primitive& prim, uint8_t* vertices);
    bool ExtractPrimitive(Primitive& outPrim, const glTF::Primitive& inPrim,
        const Math::Matrix4& localToObject, bool skinned);
    void ComputeMeshObjectBounds(const glTF::Mesh& srcMesh, const Math::Matrix4& localToObject,
        Math::BoundingSphere& boundingSphere, Math::AxisAlignedBox& boundingBox);
}