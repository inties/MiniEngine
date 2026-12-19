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
        Utility::ByteArray VB;
        Utility::ByteArray IB;
        Utility::ByteArray DepthVB;
        uint32_t primCount;
        uint32_t materialIdx;
        uint8_t vertexFlags;
        uint8_t vertexStride;
        uint8_t depthStride;
        bool index32;
    };

    void OptimizeMesh(Primitive& outPrim, const glTF::Primitive& inPrim,
        const Math::Matrix4& localToObject, bool skinned);
    void ComputeMeshObjectBounds(const glTF::Mesh& srcMesh, const Math::Matrix4& localToObject,
        Math::BoundingSphere& boundingSphere, Math::AxisAlignedBox& boundingBox);
}