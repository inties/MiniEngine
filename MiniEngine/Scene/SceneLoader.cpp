#include "SceneLoader.h"

#include "../Core/Utility.h"
#include "../Model/ModelLoader.h"
#include "../Model/json.hpp"

#include <cmath>
#include <fstream>
#include <unordered_map>

using namespace Math;
using json = nlohmann::json;

namespace
{
    bool IsFiniteFloat(double v)
    {
        return std::isfinite(v);
    }

    bool IsAbsolutePath(const std::wstring& path)
    {
        if (path.size() >= 2 && path[1] == L':')
            return true;
        if (path.size() >= 2 && ((path[0] == L'\\' && path[1] == L'\\') || (path[0] == L'/' && path[1] == L'/')))
            return true;
        return false;
    }

    std::wstring NormalizePathString(const std::wstring& path)
    {
        if (path.empty())
            return {};

        DWORD needed = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
        if (needed > 0)
        {
            std::wstring full(needed, L'\0');
            DWORD written = GetFullPathNameW(path.c_str(), needed, &full[0], nullptr);
            if (written > 0 && written < needed)
            {
                full.resize(written);
                return full;
            }
        }
        return path;
    }

    std::wstring ResolveRelativePath(const std::wstring& baseDirectory, const std::string& utf8Path)
    {
        std::wstring widePath = Utility::UTF8ToWideString(utf8Path);
        if (widePath.empty())
            return {};

        if (baseDirectory.empty() || IsAbsolutePath(widePath))
            return NormalizePathString(widePath);

        std::wstring combined = baseDirectory;
        if (!combined.empty() && combined.back() != L'\\' && combined.back() != L'/')
            combined.push_back(L'\\');
        combined += widePath;
        return NormalizePathString(combined);
    }

    bool ReadFloatArray(const json& parent, const char* key, float* out, size_t count,
        const std::wstring& sourceLabel, const std::wstring& contextLabel, std::wstring& errorOut)
    {
        auto it = parent.find(key);
        if (it == parent.end())
            return true;

        if (!it->is_array() || it->size() != count)
        {
            errorOut = sourceLabel + L": " + contextLabel + L" field '" +
                Utility::UTF8ToWideString(key) + L"' must be an array of " + std::to_wstring(count) + L" numbers.";
            return false;
        }

        for (size_t i = 0; i < count; ++i)
        {
            if (!(*it)[i].is_number())
            {
                errorOut = sourceLabel + L": " + contextLabel + L" field '" +
                    Utility::UTF8ToWideString(key) + L"' contains a non-numeric element.";
                return false;
            }
            const double val = (*it)[i].get<double>();
            if (!IsFiniteFloat(val))
            {
                errorOut = sourceLabel + L": " + contextLabel + L" field '" +
                    Utility::UTF8ToWideString(key) + L"' contains a non-finite number.";
                return false;
            }
            out[i] = static_cast<float>(val);
        }
        return true;
    }

    // Validates unique IDs, parent existence, and acyclicity, and produces a
    // parent-before-child topological ordering of indices into desc.nodes.
    bool ValidateAndOrderNodes(
        const SceneDescription& desc,
        const std::wstring& sourceLabel,
        std::vector<uint32_t>& outOrder,
        std::vector<uint32_t>& outParentRuntimeIndex,
        std::wstring& errorOut)
    {
        const uint32_t count = static_cast<uint32_t>(desc.nodes.size());
        std::unordered_map<int32_t, uint32_t> idToDescIndex;
        idToDescIndex.reserve(count);

        for (uint32_t i = 0; i < count; ++i)
        {
            const SceneNodeDesc& node = desc.nodes[i];
            if (!idToDescIndex.emplace(node.id, i).second)
            {
                errorOut = sourceLabel + L": duplicate node id " + std::to_wstring(node.id) + L".";
                return false;
            }

            if (!std::isfinite(node.scale) || node.scale <= 0.0f)
            {
                errorOut = sourceLabel + L": node " + std::to_wstring(node.id) + L" has invalid non-positive scale.";
                return false;
            }

            const double qLenSq =
                double(node.rotation[0]) * node.rotation[0] +
                double(node.rotation[1]) * node.rotation[1] +
                double(node.rotation[2]) * node.rotation[2] +
                double(node.rotation[3]) * node.rotation[3];
            if (!std::isfinite(qLenSq) || qLenSq < 1e-12)
            {
                errorOut = sourceLabel + L": node " + std::to_wstring(node.id) + L" has zero or non-finite rotation quaternion.";
                return false;
            }
        }

        std::vector<uint32_t> parentDescIndex(count, SceneNode::kInvalidIndex);
        for (uint32_t i = 0; i < count; ++i)
        {
            const SceneNodeDesc& node = desc.nodes[i];
            if (node.hasParent)
            {
                if (node.parentId == node.id)
                {
                    errorOut = sourceLabel + L": node " + std::to_wstring(node.id) + L" references itself as parent (cycle).";
                    return false;
                }
                auto found = idToDescIndex.find(node.parentId);
                if (found == idToDescIndex.end())
                {
                    errorOut = sourceLabel + L": node " + std::to_wstring(node.id) +
                        L" references missing parent id " + std::to_wstring(node.parentId) + L".";
                    return false;
                }
                parentDescIndex[i] = found->second;
            }
        }

        // 0 = unvisited, 1 = visiting (on active stack), 2 = visited
        std::vector<uint8_t> visitState(count, 0);
        std::vector<uint32_t> descToRuntimeIndex(count, SceneNode::kInvalidIndex);
        outOrder.clear();
        outOrder.reserve(count);

        for (uint32_t start = 0; start < count; ++start)
        {
            if (visitState[start] == 2)
                continue;

            std::vector<uint32_t> chain;
            uint32_t cur = start;
            while (cur != SceneNode::kInvalidIndex && visitState[cur] == 0)
            {
                visitState[cur] = 1;
                chain.push_back(cur);
                cur = parentDescIndex[cur];
            }

            if (cur != SceneNode::kInvalidIndex && visitState[cur] == 1)
            {
                errorOut = sourceLabel + L": hierarchy cycle detected involving node id " +
                    std::to_wstring(desc.nodes[cur].id) + L".";
                return false;
            }

            // Emit ancestors first (from root-most to start) so parents precede children.
            for (auto it = chain.rbegin(); it != chain.rend(); ++it)
            {
                const uint32_t descIdx = *it;
                visitState[descIdx] = 2;
                descToRuntimeIndex[descIdx] = static_cast<uint32_t>(outOrder.size());
                outOrder.push_back(descIdx);
            }
        }

        outParentRuntimeIndex.assign(count, SceneNode::kInvalidIndex);
        for (uint32_t runtimeIdx = 0; runtimeIdx < count; ++runtimeIdx)
        {
            const uint32_t descIdx = outOrder[runtimeIdx];
            const uint32_t pDesc = parentDescIndex[descIdx];
            if (pDesc != SceneNode::kInvalidIndex)
                outParentRuntimeIndex[runtimeIdx] = descToRuntimeIndex[pDesc];
        }

        return true;
    }

    bool ParseDescriptionJson(const std::wstring& filePath, SceneDescription& outDesc, std::wstring& errorOut)
    {
        outDesc = SceneDescription{};

        std::ifstream inFile(filePath, std::ios::in | std::ios::binary);
    if (!inFile)
    {
        errorOut = L"Could not open scene file: " + filePath;
        return false;
    }

    json root;
    try
    {
        inFile >> root;
    }
    catch (const std::exception& ex)
    {
        errorOut = filePath + L": JSON parse error: " + Utility::UTF8ToWideString(ex.what());
        return false;
    }

    if (!root.is_object())
    {
        errorOut = filePath + L": root JSON value must be an object.";
        return false;
    }

    auto nodesIt = root.find("nodes");
    if (nodesIt == root.end() || !nodesIt->is_array())
    {
        errorOut = filePath + L": missing required 'nodes' array.";
        return false;
    }

    outDesc.nodes.reserve(nodesIt->size());
    for (size_t i = 0; i < nodesIt->size(); ++i)
    {
        const json& jNode = (*nodesIt)[i];
        const std::wstring nodeLabel = L"nodes[" + std::to_wstring(i) + L"]";
        if (!jNode.is_object())
        {
            errorOut = filePath + L": " + nodeLabel + L" must be an object.";
            return false;
        }

        auto idIt = jNode.find("id");
        if (idIt == jNode.end() || !idIt->is_number_integer())
        {
            errorOut = filePath + L": " + nodeLabel + L" missing integer 'id'.";
            return false;
        }

        SceneNodeDesc node;
        node.id = idIt->get<int32_t>();
        const std::wstring idLabel = L"node id " + std::to_wstring(node.id);

        {
            auto it = jNode.find("name");
            if (it != jNode.end())
            {
                if (!it->is_string())
                {
                    errorOut = filePath + L": " + idLabel + L" field 'name' must be a string.";
                    return false;
                }
                node.name = it->get<std::string>();
            }
        }

        {
            auto it = jNode.find("parent");
            if (it != jNode.end() && !it->is_null())
            {
                if (!it->is_number_integer())
                {
                    errorOut = filePath + L": " + idLabel + L" field 'parent' must be an integer.";
                    return false;
                }
                node.hasParent = true;
                node.parentId = it->get<int32_t>();
            }
        }

        {
            auto it = jNode.find("model");
            if (it != jNode.end() && !it->is_null())
            {
                if (!it->is_string())
                {
                    errorOut = filePath + L": " + idLabel + L" field 'model' must be a string.";
                    return false;
                }
                node.model = it->get<std::string>();
            }
        }

        if (!ReadFloatArray(jNode, "position", node.position, 3, filePath, idLabel, errorOut))
            return false;
        if (!ReadFloatArray(jNode, "rotation", node.rotation, 4, filePath, idLabel, errorOut))
            return false;

        {
            auto it = jNode.find("scale");
            if (it != jNode.end())
            {
                if (!it->is_number() || !IsFiniteFloat(it->get<double>()) || it->get<double>() <= 0.0)
                {
                    errorOut = filePath + L": " + idLabel + L" field 'scale' must be a positive finite number.";
                    return false;
                }
                node.scale = static_cast<float>(it->get<double>());
            }
        }

        {
            auto it = jNode.find("animation");
            if (it != jNode.end() && !it->is_null())
            {
                if (!it->is_object())
                {
                    errorOut = filePath + L": " + idLabel + L" field 'animation' must be an object.";
                    return false;
                }
                if (node.model.empty())
                {
                    errorOut = filePath + L": " + idLabel + L" specifies 'animation' without a 'model'.";
                    return false;
                }
                auto clipIt = it->find("clip");
                if (clipIt == it->end() || !clipIt->is_number_integer() || clipIt->get<int64_t>() < 0)
                {
                    errorOut = filePath + L": " + idLabel + L" field 'animation.clip' must be a non-negative integer.";
                    return false;
                }
                node.animation.specified = true;
                node.animation.clip = static_cast<uint32_t>(clipIt->get<int64_t>());

                auto loopIt = it->find("loop");
                if (loopIt != it->end())
                {
                    if (!loopIt->is_boolean())
                    {
                        errorOut = filePath + L": " + idLabel + L" field 'animation.loop' must be a boolean.";
                        return false;
                    }
                    node.animation.loop = loopIt->get<bool>();
                }
            }
        }

        outDesc.nodes.push_back(std::move(node));
    }

    {
        auto camIt = root.find("camera");
        if (camIt != root.end() && !camIt->is_null())
        {
            if (!camIt->is_object())
            {
                errorOut = filePath + L": 'camera' must be an object.";
                return false;
            }
            if (camIt->find("eye") == camIt->end() || camIt->find("target") == camIt->end())
            {
                errorOut = filePath + L": 'camera' must specify both 'eye' and 'target'.";
                return false;
            }
            if (!ReadFloatArray(*camIt, "eye", outDesc.camera.eye, 3, filePath, L"camera", errorOut) ||
                !ReadFloatArray(*camIt, "target", outDesc.camera.target, 3, filePath, L"camera", errorOut))
            {
                return false;
            }
            const double dx = double(outDesc.camera.target[0]) - outDesc.camera.eye[0];
            const double dy = double(outDesc.camera.target[1]) - outDesc.camera.eye[1];
            const double dz = double(outDesc.camera.target[2]) - outDesc.camera.eye[2];
            if (dx * dx + dy * dy + dz * dz < 1e-12)
            {
                errorOut = filePath + L": 'camera.eye' and 'camera.target' must be distinct.";
                return false;
            }
            outDesc.camera.specified = true;
        }
    }

    {
        auto sunIt = root.find("sun");
        if (sunIt != root.end() && !sunIt->is_null())
        {
            if (!sunIt->is_object())
            {
                errorOut = filePath + L": 'sun' must be an object.";
                return false;
            }
            if (!ReadFloatArray(*sunIt, "direction", outDesc.sun.direction, 3, filePath, L"sun", errorOut) ||
                !ReadFloatArray(*sunIt, "color", outDesc.sun.color, 3, filePath, L"sun", errorOut))
            {
                return false;
            }
            const double lenSq =
                double(outDesc.sun.direction[0]) * outDesc.sun.direction[0] +
                double(outDesc.sun.direction[1]) * outDesc.sun.direction[1] +
                double(outDesc.sun.direction[2]) * outDesc.sun.direction[2];
            if (lenSq < 1e-12)
            {
                errorOut = filePath + L": 'sun.direction' must be a non-zero vector.";
                return false;
            }
            auto intIt = sunIt->find("intensity");
            if (intIt != sunIt->end())
            {
                if (!intIt->is_number() || !IsFiniteFloat(intIt->get<double>()) || intIt->get<double>() < 0.0)
                {
                    errorOut = filePath + L": 'sun.intensity' must be a non-negative finite number.";
                    return false;
                }
                outDesc.sun.intensity = static_cast<float>(intIt->get<double>());
            }
            outDesc.sun.specified = true;
        }
    }

    {
        auto envIt = root.find("environment");
        if (envIt != root.end() && !envIt->is_null())
        {
            if (!envIt->is_object())
            {
                errorOut = filePath + L": 'environment' must be an object.";
                return false;
            }
            auto diffIt = envIt->find("diffuse");
            if (diffIt != envIt->end() && !diffIt->is_null())
            {
                if (!diffIt->is_string())
                {
                    errorOut = filePath + L": 'environment.diffuse' must be a string.";
                    return false;
                }
                outDesc.environment.diffuse = diffIt->get<std::string>();
            }
            auto specIt = envIt->find("specular");
            if (specIt != envIt->end() && !specIt->is_null())
            {
                if (!specIt->is_string())
                {
                    errorOut = filePath + L": 'environment.specular' must be a string.";
                    return false;
                }
                outDesc.environment.specular = specIt->get<std::string>();
            }
            if (outDesc.environment.diffuse.empty() != outDesc.environment.specular.empty())
            {
                errorOut = filePath + L": 'environment.diffuse' and 'environment.specular' must be provided as a pair.";
                return false;
            }
            auto biasIt = envIt->find("bias");
            if (biasIt != envIt->end())
            {
                if (!biasIt->is_number() || !IsFiniteFloat(biasIt->get<double>()) || biasIt->get<double>() < 0.0)
                {
                    errorOut = filePath + L": 'environment.bias' must be a non-negative finite number.";
                    return false;
                }
                outDesc.environment.bias = static_cast<float>(biasIt->get<double>());
            }
            outDesc.environment.specified = true;
        }
    }

    return true;
    }
}

bool SceneLoader::ReadDescription(const std::wstring& filePath, SceneDescription& outDesc, std::wstring& errorOut)
{
    if (!ParseDescriptionJson(filePath, outDesc, errorOut))
        return false;

    std::vector<uint32_t> order;
    std::vector<uint32_t> parents;
    return ValidateAndOrderNodes(outDesc, filePath, order, parents, errorOut);
}

bool SceneLoader::WriteDescription(const std::wstring& filePath, const SceneDescription& desc, std::wstring& errorOut)
{
    std::vector<uint32_t> order;
    std::vector<uint32_t> parents;
    if (!ValidateAndOrderNodes(desc, filePath, order, parents, errorOut))
        return false;

    json root = json::object();
    json nodes = json::array();

    for (const SceneNodeDesc& node : desc.nodes)
    {
        json jNode = json::object();
        jNode["id"] = node.id;
        if (!node.name.empty())
            jNode["name"] = node.name;
        if (node.hasParent)
            jNode["parent"] = node.parentId;
        if (!node.model.empty())
            jNode["model"] = node.model;
        jNode["position"] = { node.position[0], node.position[1], node.position[2] };
        jNode["rotation"] = { node.rotation[0], node.rotation[1], node.rotation[2], node.rotation[3] };
        jNode["scale"] = node.scale;
        if (node.animation.specified)
        {
            jNode["animation"] = {
                { "clip", node.animation.clip },
                { "loop", node.animation.loop }
            };
        }
        nodes.push_back(std::move(jNode));
    }
    root["nodes"] = std::move(nodes);

    if (desc.camera.specified)
    {
        root["camera"] = {
            { "eye", { desc.camera.eye[0], desc.camera.eye[1], desc.camera.eye[2] } },
            { "target", { desc.camera.target[0], desc.camera.target[1], desc.camera.target[2] } }
        };
    }

    if (desc.sun.specified)
    {
        root["sun"] = {
            { "direction", { desc.sun.direction[0], desc.sun.direction[1], desc.sun.direction[2] } },
            { "color", { desc.sun.color[0], desc.sun.color[1], desc.sun.color[2] } },
            { "intensity", desc.sun.intensity }
        };
    }

    if (desc.environment.specified)
    {
        json env = json::object();
        if (!desc.environment.diffuse.empty() && !desc.environment.specular.empty())
        {
            env["diffuse"] = desc.environment.diffuse;
            env["specular"] = desc.environment.specular;
        }
        env["bias"] = desc.environment.bias;
        root["environment"] = std::move(env);
    }

    std::ofstream outFile(filePath, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!outFile)
    {
        errorOut = L"Could not write scene file: " + filePath;
        return false;
    }

    outFile << root.dump(2) << '\n';
    if (!outFile)
    {
        errorOut = L"Failed while writing scene file: " + filePath;
        return false;
    }

    return true;
}

SceneDescription SceneLoader::MakeSingleModelDescription(const std::wstring& modelPath)
{
    SceneDescription desc;
    SceneNodeDesc node;
    node.id = 1;
    node.name = "RootModel";
    node.model = Utility::WideStringToUTF8(modelPath);
    desc.nodes.push_back(std::move(node));
    return desc;
}

bool SceneLoader::Load(
    const std::wstring& sceneFilePath,
    ModelLoader& modelLoader,
    Scene& outScene,
    std::wstring& errorOut,
    const SceneCameraOverride* cameraOverride)
{
    const std::wstring resolvedScenePath = NormalizePathString(sceneFilePath);
    SceneDescription desc;
    if (!ParseDescriptionJson(resolvedScenePath, desc, errorOut))
    {
        outScene.Clear();
        return false;
    }

    std::vector<uint32_t> order;
    std::vector<uint32_t> parentRuntimeIndex;
    if (!ValidateAndOrderNodes(desc, resolvedScenePath, order, parentRuntimeIndex, errorOut))
    {
        outScene.Clear();
        return false;
    }

    const std::wstring baseDirectory = Utility::GetBasePath(resolvedScenePath);
    return BuildSceneValidated(
        desc, order, parentRuntimeIndex, baseDirectory, resolvedScenePath,
        modelLoader, outScene, errorOut, cameraOverride);
}

bool SceneLoader::BuildScene(
    const SceneDescription& desc,
    const std::wstring& baseDirectory,
    const std::wstring& sourceLabel,
    ModelLoader& modelLoader,
    Scene& outScene,
    std::wstring& errorOut,
    const SceneCameraOverride* cameraOverride)
{
    outScene.Clear();

    std::vector<uint32_t> order;
    std::vector<uint32_t> parentRuntimeIndex;
    if (!ValidateAndOrderNodes(desc, sourceLabel, order, parentRuntimeIndex, errorOut))
        return false;

    return BuildSceneValidated(
        desc, order, parentRuntimeIndex, baseDirectory, sourceLabel,
        modelLoader, outScene, errorOut, cameraOverride);
}

bool SceneLoader::BuildSceneValidated(
    const SceneDescription& desc,
    const std::vector<uint32_t>& order,
    const std::vector<uint32_t>& parentRuntimeIndex,
    const std::wstring& baseDirectory,
    const std::wstring& sourceLabel,
    ModelLoader& modelLoader,
    Scene& outScene,
    std::wstring& errorOut,
    const SceneCameraOverride* cameraOverride)
{
    outScene.Clear();

    uint32_t instanceCount = 0;
    for (const SceneNodeDesc& node : desc.nodes)
    {
        if (!node.model.empty())
            ++instanceCount;
    }

    outScene.AllocateStorage(static_cast<uint32_t>(order.size()), instanceCount);

    uint32_t nextInstance = 0;
    for (uint32_t runtimeIdx = 0; runtimeIdx < static_cast<uint32_t>(order.size()); ++runtimeIdx)
    {
        const SceneNodeDesc& src = desc.nodes[order[runtimeIdx]];
        SceneNode& dst = outScene.m_Nodes[runtimeIdx];

        dst.id = src.id;
        dst.name = src.name;
        dst.parentIndex = parentRuntimeIndex[runtimeIdx];

        const Quaternion rot = Normalize(Quaternion((XMVECTOR)Vector4(src.rotation[0], src.rotation[1], src.rotation[2], src.rotation[3])));
        const Vector3 pos(src.position[0], src.position[1], src.position[2]);
        dst.localTransform = UniformTransform(rot, Scalar(src.scale), pos);
        dst.worldTransform = dst.localTransform;

        if (!src.model.empty())
        {
            const std::wstring resolvedModelPath = ResolveRelativePath(baseDirectory, src.model);
            std::wstring modelError;
            std::shared_ptr<const Model> model = modelLoader.Load(resolvedModelPath, &modelError);
            if (!model)
            {
                outScene.Clear();
                errorOut = sourceLabel + L": node id " + std::to_wstring(src.id) +
                    L" failed to load model '" + Utility::UTF8ToWideString(src.model) + L"'" +
                    (modelError.empty() ? L"." : (L" (" + modelError + L")"));
                return false;
            }

            const uint32_t instIdx = nextInstance++;
            Scene::InstanceEntry& entry = outScene.m_Instances[instIdx];
            entry.nodeIndex = runtimeIdx;
            entry.instance = std::move(model);

            if (src.animation.specified)
            {
                const size_t numAnimations = entry.instance.GetNumAnimations();
                if (src.animation.clip >= numAnimations)
                {
                    errorOut = sourceLabel + L": node id " + std::to_wstring(src.id) +
                        L" animation clip index " + std::to_wstring(src.animation.clip) +
                        L" out of range (model has " + std::to_wstring(numAnimations) + L" clips).";
                    outScene.Clear();
                    return false;
                }
                entry.instance.PlayAnimation(src.animation.clip, src.animation.loop);
            }
            else
            {
                entry.instance.LoopAllAnimations();
            }
        }
    }

    // Configure directional light.
    SceneDirectionalLight sun;
    sun.direction = Normalize(Vector3(desc.sun.direction[0], desc.sun.direction[1], desc.sun.direction[2]));
    sun.color = Vector3(desc.sun.color[0], desc.sun.color[1], desc.sun.color[2]);
    sun.intensity = desc.sun.intensity;
    outScene.m_SunLight = sun;

    // Configure environment.
    SceneEnvironment env;
    env.bias = desc.environment.bias;
    if (!desc.environment.diffuse.empty() && !desc.environment.specular.empty())
    {
        env.diffuseIBLPath = ResolveRelativePath(baseDirectory, desc.environment.diffuse);
        env.specularIBLPath = ResolveRelativePath(baseDirectory, desc.environment.specular);
    }
    outScene.SetEnvironment(env);

    // Compute initial world transforms, poses, and merged bounds before camera framing.
    outScene.UpdateTransformsAndPose(0.0f);

    Vector3 eye;
    Vector3 target;
    if (desc.camera.specified)
    {
        eye = Vector3(desc.camera.eye[0], desc.camera.eye[1], desc.camera.eye[2]);
        target = Vector3(desc.camera.target[0], desc.camera.target[1], desc.camera.target[2]);
    }
    else
    {
        const BoundingSphere& bounds = outScene.GetWorldBounds();
        const float radius = Max(1.0f, float(bounds.GetRadius()));
        target = bounds.GetCenter();
        eye = target + Vector3(0.0f, radius * 0.25f, radius * 2.0f);
    }

    if (cameraOverride != nullptr)
    {
        if (cameraOverride->hasEye)
            eye = Vector3(cameraOverride->eye[0], cameraOverride->eye[1], cameraOverride->eye[2]);
        if (cameraOverride->hasTarget)
            target = Vector3(cameraOverride->target[0], cameraOverride->target[1], cameraOverride->target[2]);
    }

    outScene.m_Camera.SetEyeAtUp(eye, target, Vector3(kYUnitVector));

    outScene.m_Camera.SetZRange(0.1f, Max(1000.0f, float(outScene.GetWorldBounds().GetRadius()) * 4.0f));
    outScene.UpdateCameraFarClip();
    outScene.m_Camera.Update();
    return true;
}
