#pragma once

#include "Scene.h"

#include <cstdint>
#include <string>
#include <vector>

class ModelLoader;

struct SceneAnimationDesc
{
    bool specified = false;
    uint32_t clip = 0;
    bool loop = true;
};

struct SceneNodeDesc
{
    int32_t id = 0;
    std::string name;
    bool hasParent = false;
    int32_t parentId = 0;
    std::string model;
    float position[3] = { 0.0f, 0.0f, 0.0f };
    float rotation[4] = { 0.0f, 0.0f, 0.0f, 1.0f }; // xyzw unit quaternion
    float scale = 1.0f;
    SceneAnimationDesc animation;
};

struct SceneCameraDesc
{
    bool specified = false;
    float eye[3] = { 0.0f, 2.0f, 5.0f };
    float target[3] = { 0.0f, 0.0f, 0.0f };
};

struct SceneSunDesc
{
    bool specified = false;
    float direction[3] = { 0.33583677f, 0.92387933f, -0.18346845f };
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float intensity = 4.0f;
};

struct SceneEnvironmentDesc
{
    bool specified = false;
    std::string diffuse;
    std::string specular;
    float bias = SceneEnvironment::kDefaultBias;
};

struct SceneDescription
{
    std::vector<SceneNodeDesc> nodes;
    SceneCameraDesc camera;
    SceneSunDesc sun;
    SceneEnvironmentDesc environment;
};

struct SceneCameraOverride
{
    bool hasEye = false;
    float eye[3] = { 0.0f, 0.0f, 0.0f };
    bool hasTarget = false;
    float target[3] = { 0.0f, 0.0f, 0.0f };
};

// Reads and writes authored .scene.json descriptions and constructs fixed runtime
// Scene objects while delegating all model loading/deduplication to ModelLoader.
class SceneLoader
{
public:
    static bool ReadDescription(const std::wstring& filePath, SceneDescription& outDesc, std::wstring& errorOut);
    static bool WriteDescription(const std::wstring& filePath, const SceneDescription& desc, std::wstring& errorOut);

    static SceneDescription MakeSingleModelDescription(const std::wstring& modelPath);

    static bool Load(
        const std::wstring& sceneFilePath,
        ModelLoader& modelLoader,
        Scene& outScene,
        std::wstring& errorOut,
        const SceneCameraOverride* cameraOverride = nullptr);

    static bool BuildScene(
        const SceneDescription& desc,
        const std::wstring& baseDirectory,
        const std::wstring& sourceLabel,
        ModelLoader& modelLoader,
        Scene& outScene,
        std::wstring& errorOut,
        const SceneCameraOverride* cameraOverride = nullptr);

private:
    static bool BuildSceneValidated(
        const SceneDescription& desc,
        const std::vector<uint32_t>& order,
        const std::vector<uint32_t>& parentRuntimeIndex,
        const std::wstring& baseDirectory,
        const std::wstring& sourceLabel,
        ModelLoader& modelLoader,
        Scene& outScene,
        std::wstring& errorOut,
        const SceneCameraOverride* cameraOverride);
};
