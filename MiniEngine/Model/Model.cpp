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

#include "Model.h"

#include <cstring>

using namespace Math;

void Model::Destroy()
{
    m_BoundingSphere = BoundingSphere(kZero);
    m_BoundingBox = AxisAlignedBox(kZero);
    m_DataBuffer.Destroy();
    m_MaterialConstants.Destroy();
    m_NumNodes = 0;
    m_NumMeshes = 0;
    m_NumAnimations = 0;
    m_NumJoints = 0;
    m_MeshData = nullptr;
    m_SceneGraph = nullptr;
    textures.clear();
    m_GpuMaterials.clear();
    m_KeyFrameData = nullptr;
    m_CurveData = nullptr;
    m_Animations = nullptr;
    m_JointIndices = nullptr;
    m_JointIBMs = nullptr;
}

void ModelInstance::InitializeFromModel(std::shared_ptr<const Model> sourceModel)
{
    m_Model = std::move(sourceModel);
    m_Locator = UniformTransform(kIdentity);
    m_GpuBuffers.Destroy();

    if (m_Model == nullptr)
    {
        m_BoundingSphereTransforms = nullptr;
        m_AnimGraph = nullptr;
        m_AnimState.clear();
        m_Skeleton = nullptr;
        return;
    }

    if (m_Model->m_NumNodes > 0)
    {
        m_BoundingSphereTransforms.reset(new AffineTransform[m_Model->m_NumNodes]);
        for (uint32_t i = 0; i < m_Model->m_NumNodes; ++i)
            m_BoundingSphereTransforms[i] = AffineTransform(kIdentity);
    }
    else
    {
        m_BoundingSphereTransforms = nullptr;
    }

    if (m_Model->m_NumJoints > 0)
        m_Skeleton.reset(new Joint[m_Model->m_NumJoints]);
    else
        m_Skeleton = nullptr;

    if (m_Model->m_NumAnimations > 0)
    {
        m_AnimGraph.reset(new GraphNode[m_Model->m_NumNodes]);
        std::memcpy(m_AnimGraph.get(), m_Model->m_SceneGraph.get(), m_Model->m_NumNodes * sizeof(GraphNode));
        m_AnimState.assign(m_Model->m_NumAnimations, AnimationState{});
    }
    else
    {
        m_AnimGraph = nullptr;
        m_AnimState.clear();
    }
}

ModelInstance::ModelInstance(std::shared_ptr<const Model> sourceModel)
    : m_Locator(kIdentity)
{
    InitializeFromModel(std::move(sourceModel));
}

ModelInstance::ModelInstance(const ModelInstance& modelInstance)
    : ModelInstance(modelInstance.m_Model)
{
}

ModelInstance& ModelInstance::operator=(std::shared_ptr<const Model> sourceModel)
{
    InitializeFromModel(std::move(sourceModel));
    return *this;
}

void ModelInstance::EvaluatePose()
{
    if (m_Model == nullptr || m_Model->m_NumNodes == 0)
        return;

    static const size_t kMaxStackDepth = 32;

    size_t stackIdx = 0;
    Matrix4 matrixStack[kMaxStackDepth];
    Matrix4 ParentMatrix = Matrix4((AffineTransform)m_Locator);

    if (m_AnimGraph)
    {
        for (uint32_t i = 0; i < m_Model->m_NumNodes; ++i)
        {
            GraphNode& node = m_AnimGraph[i];

            // Regenerate the 3x3 matrix if it has scale or rotation
            if (node.staleMatrix)
            {
                node.staleMatrix = false;
                node.xform.Set3x3(Matrix3(node.rotation) * Matrix3::MakeScale(node.scale));
            }
        }
    }

    const GraphNode* sceneGraph = m_AnimGraph ? m_AnimGraph.get() : m_Model->m_SceneGraph.get();

    // Traverse the scene graph in depth-first order without recursion.
    for (const GraphNode* Node = sceneGraph; ; ++Node)
    {
        Matrix4 xform = Node->xform;
        if (!Node->skeletonRoot)
            xform = ParentMatrix * xform;

        m_BoundingSphereTransforms[Node->matrixIdx] = AffineTransform(
            (Vector3)xform.GetX(),
            (Vector3)xform.GetY(),
            (Vector3)xform.GetZ(),
            (Vector3)xform.GetW());

        if (Node->hasChildren)
        {
            if (Node->hasSibling)
            {
                ASSERT(stackIdx < kMaxStackDepth, "Overflowed the matrix stack");
                matrixStack[stackIdx++] = ParentMatrix;
            }
            ParentMatrix = xform;
        }
        else if (!Node->hasSibling)
        {
            if (stackIdx == 0)
                break;

            ParentMatrix = matrixStack[--stackIdx];
        }
    }

    // Derive skeletal skin matrices from the CPU node world transforms instead of
    // reading back from write-combined upload memory.
    for (uint32_t i = 0; i < m_Model->m_NumJoints; ++i)
    {
        Joint& joint = m_Skeleton[i];
        const Matrix4 jointWorld(m_BoundingSphereTransforms[m_Model->m_JointIndices[i]]);
        joint.posXform = jointWorld * m_Model->m_JointIBMs[i];
        joint.nrmXform = InverseTranspose(joint.posXform.Get3x3());
    }
}

void ModelInstance::UpdatePose(float deltaTime)
{
    if (m_Model == nullptr)
        return;

    if (m_AnimGraph)
        UpdateAnimations(deltaTime);

    EvaluatePose();
}

void ModelInstance::Resize(float newRadius)
{
    if (m_Model == nullptr)
        return;

    m_Locator.SetScale(newRadius / m_Model->m_BoundingSphere.GetRadius());
}

Vector3 ModelInstance::GetCenter() const
{
    if (m_Model == nullptr)
        return Vector3(kOrigin);

    return m_Locator * m_Model->m_BoundingSphere.GetCenter();
}

Scalar ModelInstance::GetRadius() const
{
    if (m_Model == nullptr)
        return Scalar(kZero);

    return m_Locator.GetScale() * m_Model->m_BoundingSphere.GetRadius();
}

Math::BoundingSphere ModelInstance::GetBoundingSphere() const
{
    if (m_Model == nullptr)
        return BoundingSphere(kZero);

    return m_Locator * m_Model->m_BoundingSphere;
}

Math::OrientedBox ModelInstance::GetBoundingBox() const
{
    if (m_Model == nullptr)
        return AxisAlignedBox(Vector3(kZero), Vector3(kZero));

    return m_Locator * m_Model->m_BoundingBox;
}
