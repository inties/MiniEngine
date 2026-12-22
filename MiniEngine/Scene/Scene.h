#pragma once

#include "SceneNode.h"
#include "../Core/Camera.h"
#include "../Core/Math/BoundingSphere.h"
#include "../Model/Model.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct SceneDirectionalLight
{
    Math::Vector3 direction = Math::Vector3(0.33583677f, 0.92387933f, -0.18346845f);
    Math::Vector3 color = Math::Vector3(1.0f, 1.0f, 1.0f);
    float intensity = 4.0f;

    Math::Vector3 GetRadiance() const { return color * Math::Scalar(intensity); }
};

struct ScenePointLight
{
    uint32_t nodeIndex;
    Math::Vector3 color;
    float intensity;
    float range;
};

struct SceneEnvironment
{
    static constexpr float kDefaultBias = 0.0f;

    std::wstring diffuseIBLPath;
    std::wstring specularIBLPath;
    float bias = kDefaultBias;

    bool HasExplicitMaps() const { return !diffuseIBLPath.empty() && !specularIBLPath.empty(); }
};

// Fixed-topology runtime scene owning hierarchy, instances, active camera,
// directional sun light, environment config, and merged world bounds.
class Scene
{
public:
    Scene() = default;
    ~Scene() { Clear(); }

    Scene(const Scene&) = delete;
    Scene& operator=(const Scene&) = delete;

    void Clear();

    // Propagates node hierarchy, writes root transforms to instances, evaluates CPU
    // animations/poses, recomputes merged world bounds, and updates active camera.
    void UpdateTransformsAndPose(float deltaTime);
    void UpdateCameraFarClip();
    void Update(float deltaTime);

    uint32_t GetNodeCount() const { return static_cast<uint32_t>(m_Nodes.size()); }
    const SceneNode& GetNode(uint32_t nodeIndex) const { return m_Nodes[nodeIndex]; }
    uint32_t FindNodeById(int32_t id) const;
    bool SetNodeLocalTransform(uint32_t nodeIndex, const Math::UniformTransform& localTransform);

    uint32_t GetInstanceCount() const { return m_InstanceCount; }
    const ModelInstance& GetInstance(uint32_t instanceIndex) const { return m_Instances[instanceIndex].instance; }
    uint32_t GetInstanceNodeIndex(uint32_t instanceIndex) const { return m_Instances[instanceIndex].nodeIndex; }

    // Per-instance animation controls exposed without exposing mutable root transforms.
    void PlayInstanceAnimation(uint32_t instanceIndex, uint32_t animIdx, bool loop);
    void PauseInstanceAnimation(uint32_t instanceIndex, uint32_t animIdx);
    void LoopAllInstanceAnimations(uint32_t instanceIndex);

    Math::Camera& GetActiveCamera() { return m_Camera; }
    const Math::Camera& GetActiveCamera() const { return m_Camera; }
    const Math::Vector3& GetInitialCameraTarget() const { return m_InitialCameraTarget; }

    const std::vector<ScenePointLight>& GetPointLights() const { return m_PointLights; }

    SceneDirectionalLight& GetSunLight() { return m_SunLight; }
    const SceneDirectionalLight& GetSunLight() const { return m_SunLight; }

    const SceneEnvironment& GetEnvironment() const { return m_Environment; }
    void SetEnvironment(const SceneEnvironment& environment) { m_Environment = environment; }

    const Math::BoundingSphere& GetWorldBounds() const { return m_WorldBounds; }

private:
    friend class SceneLoader;

    struct InstanceEntry
    {
        uint32_t nodeIndex = SceneNode::kInvalidIndex;
        ModelInstance instance;
    };

    void AllocateStorage(uint32_t nodeCount, uint32_t instanceCount);
    void RecomputeWorldBounds();

    std::vector<SceneNode> m_Nodes;
    std::unique_ptr<InstanceEntry[]> m_Instances;
    uint32_t m_InstanceCount = 0;

    Math::Camera m_Camera;
    Math::Vector3 m_InitialCameraTarget = Math::Vector3(Math::kZero);
    SceneDirectionalLight m_SunLight;
    std::vector<ScenePointLight> m_PointLights;
    SceneEnvironment m_Environment;
    Math::BoundingSphere m_WorldBounds = Math::BoundingSphere(Math::kZero);
};
