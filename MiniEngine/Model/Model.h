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

#include "Animation.h"
#include "../Core/VectorMath.h"
#include "Material.h"
#include "../Core/TextureManager.h"
#include "../Core/Math/BoundingBox.h"
#include "../Core/Math/BoundingSphere.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

enum VertexFlags : uint8_t
{
    kHasPosition = 1u << 0,
    kHasNormal = 1u << 1,
    kHasTangent = 1u << 2,
    kHasUV0 = 1u << 3,
    kHasUV1 = 1u << 4,
    kHasSkin = 1u << 5,
};

struct GeometryMetadata
{
    Math::XMFLOAT4 localSphere;
    uint32_t attributeFlags;
};

struct MeshInstance
{
    uint32_t geometryID, nodeIndex, materialIndex, startJoint, numJoints;
};

static_assert(sizeof(GeometryMetadata) == 20 && sizeof(MeshInstance) == 20);

constexpr uint32_t kMaxModelGraphStackDepth = 32;

struct GraphNode // 96 bytes
{
    Math::Matrix4 xform;
    Math::Quaternion rotation;
    Math::XMFLOAT3 scale;

    uint32_t matrixIdx : 28;
    uint32_t hasSibling : 1;
    uint32_t hasChildren : 1;
    uint32_t staleMatrix : 1;
    uint32_t skeletonRoot : 1;
};

struct Joint
{
    Math::Matrix4 posXform;
    Math::Matrix3 nrmXform;
};

class Model
{
public:

    Math::BoundingSphere m_BoundingSphere; // Object-space bounding sphere
    Math::AxisAlignedBox m_BoundingBox;
    bool hasSkin = false;
    uint32_t m_NumNodes = 0;
    uint32_t m_NumAnimations = 0;
    uint32_t m_NumJoints = 0;
    std::vector<GeometryMetadata> geometries;
    std::vector<MeshInstance> meshes;
    std::unique_ptr<GraphNode[]> m_SceneGraph;
    std::vector<TextureRef> textures;
    std::vector<MaterialConstantData> materialConstants;
    std::vector<MaterialTextureData> materialTextures;
    std::unique_ptr<uint8_t[]> m_KeyFrameData;
    std::unique_ptr<AnimationCurve[]> m_CurveData;
    std::unique_ptr<AnimationSet[]> m_Animations;
    std::unique_ptr<uint16_t[]> m_JointIndices;
    std::unique_ptr<Math::Matrix4[]> m_JointIBMs;
};

class ModelInstance
{
public:
    ModelInstance() : m_Locator(Math::kIdentity) {}
    ModelInstance( std::shared_ptr<const Model> sourceModel );
    ModelInstance( const ModelInstance& modelInstance );

    ModelInstance& operator=( std::shared_ptr<const Model> sourceModel );

    bool IsNull(void) const { return m_Model == nullptr; }

    // CPU-only pose evaluation stages: animation playback and hierarchy/skeleton matrices.
    void UpdateAnimations(float deltaTime);
    void EvaluatePose();
    void UpdatePose(float deltaTime);

    void SetRootTransform(const Math::UniformTransform& transform) { m_Locator = transform; }
    const Math::UniformTransform& GetRootTransform() const { return m_Locator; }

    void Resize(float newRadius);
    Math::Vector3 GetCenter() const;
    Math::Scalar GetRadius() const;
    Math::BoundingSphere GetBoundingSphere() const;
    Math::OrientedBox GetBoundingBox() const;

    const Model* GetModel() const { return m_Model.get(); }
    const Math::AffineTransform* GetNodeWorldTransforms() const { return m_BoundingSphereTransforms.get(); }
    const Joint* GetSkeleton() const { return m_Skeleton.get(); }

    size_t GetNumAnimations(void) const { return m_AnimState.size(); }
    void PlayAnimation(uint32_t animIdx, bool loop);
    void PauseAnimation(uint32_t animIdx);
    void ResetAnimation(uint32_t animIdx);
    void StopAnimation(uint32_t animIdx);
    void LoopAllAnimations(void);

private:
    void InitializeFromModel(std::shared_ptr<const Model> sourceModel);

    std::shared_ptr<const Model> m_Model;
    std::unique_ptr<Math::AffineTransform[]> m_BoundingSphereTransforms;
    Math::UniformTransform m_Locator;

    std::unique_ptr<GraphNode[]> m_AnimGraph;   // A copy of the scene graph when instancing animation
    std::vector<AnimationState> m_AnimState;    // Per-animation (not per-curve)
    std::unique_ptr<Joint[]> m_Skeleton;
};
