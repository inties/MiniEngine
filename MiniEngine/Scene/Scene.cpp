#include "Scene.h"

#include "../Core/Math/Common.h"

using namespace Math;

namespace
{
    UniformTransform CombineUniformTransform(const UniformTransform& parent, const UniformTransform& local)
    {
        Quaternion worldRot = Normalize(parent.GetRotation() * local.GetRotation());
        Scalar worldScale = parent.GetScale() * local.GetScale();
        Vector3 worldTrans = parent * local.GetTranslation();
        return UniformTransform(worldRot, worldScale, worldTrans);
    }
}

void Scene::Clear()
{
    m_Instances.reset();
    m_InstanceCount = 0;
    m_Nodes.clear();
    m_PointLights.clear();
    m_WorldBounds = BoundingSphere(kZero);
    m_InitialCameraTarget = Vector3(kZero);
    m_Environment = SceneEnvironment{};
    m_SunLight = SceneDirectionalLight{};
}

void Scene::AllocateStorage(uint32_t nodeCount, uint32_t instanceCount)
{
    Clear();
    m_Nodes.resize(nodeCount);
    if (instanceCount > 0)
        m_Instances.reset(new InstanceEntry[instanceCount]);
    m_InstanceCount = instanceCount;
}

uint32_t Scene::FindNodeById(int32_t id) const
{
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_Nodes.size()); ++i)
    {
        if (m_Nodes[i].id == id)
            return i;
    }
    return SceneNode::kInvalidIndex;
}

bool Scene::SetNodeLocalTransform(uint32_t nodeIndex, const UniformTransform& localTransform)
{
    if (nodeIndex >= m_Nodes.size())
        return false;

    m_Nodes[nodeIndex].localTransform = localTransform;
    return true;
}

void Scene::PlayInstanceAnimation(uint32_t instanceIndex, uint32_t animIdx, bool loop)
{
    if (instanceIndex < m_InstanceCount)
        m_Instances[instanceIndex].instance.PlayAnimation(animIdx, loop);
}

void Scene::PauseInstanceAnimation(uint32_t instanceIndex, uint32_t animIdx)
{
    if (instanceIndex < m_InstanceCount)
        m_Instances[instanceIndex].instance.PauseAnimation(animIdx);
}

void Scene::LoopAllInstanceAnimations(uint32_t instanceIndex)
{
    if (instanceIndex < m_InstanceCount)
        m_Instances[instanceIndex].instance.LoopAllAnimations();
}

void Scene::RecomputeWorldBounds()
{
    BoundingSphere merged(kZero);
    for (uint32_t i = 0; i < m_InstanceCount; ++i)
    {
        const ModelInstance& inst = m_Instances[i].instance;
        if (!inst.IsNull())
            merged = merged.Union(inst.GetBoundingSphere());
    }
    m_WorldBounds = merged;
}

void Scene::UpdateTransformsAndPose(float deltaTime)
{
    // Nodes are stored in topological parent-before-child order.
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_Nodes.size()); ++i)
    {
        SceneNode& node = m_Nodes[i];
        if (node.parentIndex == SceneNode::kInvalidIndex)
        {
            node.worldTransform = node.localTransform;
        }
        else
        {
            ASSERT(node.parentIndex < i, "Scene nodes must be ordered parent-before-child");
            node.worldTransform = CombineUniformTransform(m_Nodes[node.parentIndex].worldTransform, node.localTransform);
        }
    }

    // Scene is the sole writer of scene instance root transforms.
    for (uint32_t i = 0; i < m_InstanceCount; ++i)
    {
        InstanceEntry& entry = m_Instances[i];
        entry.instance.SetRootTransform(m_Nodes[entry.nodeIndex].worldTransform);
        entry.instance.UpdatePose(deltaTime);
    }

    RecomputeWorldBounds();
}

void Scene::UpdateCameraFarClip()
{
    const float radius = float(m_WorldBounds.GetRadius());
    const float distToCenter = float(Length(m_Camera.GetPosition() - m_WorldBounds.GetCenter()));
    const float baseFar = Max(1000.0f, radius * 4.0f);
    const float neededFar = distToCenter + radius * 1.1f;
    const float farClip = Max(baseFar, neededFar);
    const float nearClip = m_Camera.GetNearClip() > 0.0f ? m_Camera.GetNearClip() : 0.1f;
    m_Camera.SetZRange(nearClip, farClip);
}

void Scene::Update(float deltaTime)
{
    UpdateTransformsAndPose(deltaTime);
    UpdateCameraFarClip();
    m_Camera.Update();
}
