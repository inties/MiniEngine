#include "SceneLoader.h"

#include "../Core/Utility.h"
#include "../Model/ModelLoader.h"
#include "../Model/json.hpp"

#include <cmath>
#include <fstream>
#include <limits>
#include <unordered_map>

using namespace Math;
using json = nlohmann::json;

namespace
{
    bool IsFiniteFloat(double v)
    {
        return std::isfinite(v);
    }

    bool IsFiniteVec3(const float v[3])
    {
        return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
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

    bool ReadInt32Value(const json& value, int32_t& outValue)
    {
        if (!value.is_number_integer())
            return false;

        if (value.is_number_unsigned())
        {
            const uint64_t u = value.get<uint64_t>();
            if (u > static_cast<uint64_t>((std::numeric_limits<int32_t>::max)()))
                return false;
            outValue = static_cast<int32_t>(u);
            return true;
        }

        const int64_t s = value.get<int64_t>();
        if (s < static_cast<int64_t>((std::numeric_limits<int32_t>::min)()) ||
            s > static_cast<int64_t>((std::numeric_limits<int32_t>::max)()))
        {
            return false;
        }
        outValue = static_cast<int32_t>(s);
        return true;
    }

    bool ReadUInt32Value(const json& value, uint32_t& outValue)
    {
        if (!value.is_number_integer())
            return false;

        if (value.is_number_unsigned())
        {
            const uint64_t u = value.get<uint64_t>();
            if (u > static_cast<uint64_t>((std::numeric_limits<uint32_t>::max)()))
                return false;
            outValue = static_cast<uint32_t>(u);
            return true;
        }

        const int64_t s = value.get<int64_t>();
        if (s < 0 || s > static_cast<int64_t>((std::numeric_limits<uint32_t>::max)()))
            return false;
        outValue = static_cast<uint32_t>(s);
        return true;
    }

    bool ReadFloatArray(const json& parent, const char* key, float* out, size_t count,
        const std::wstring& sourceLabel, const std::wstring& contextLabel, std::wstring& errorOut,
        bool nonNegative = false)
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
            if (nonNegative && val < 0.0)
            {
                errorOut = sourceLabel + L": " + contextLabel + L" field '" +
                    Utility::UTF8ToWideString(key) + L"' contains a negative number.";
                return false;
            }
            out[i] = static_cast<float>(val);
        }
        return true;
    }

    bool ParseNodeJson(const json& jNode, size_t nodeIndex, const std::wstring& filePath,
        SceneNodeDesc& outNode, std::wstring& errorOut)
    {
        const std::wstring nodeLabel = L"nodes[" + std::to_wstring(nodeIndex) + L"]";
        if (!jNode.is_object())
        {
            errorOut = filePath + L": " + nodeLabel + L" must be an object.";
            return false;
        }

        auto idIt = jNode.find("id");
        if (idIt == jNode.end() || !ReadInt32Value(*idIt, outNode.id))
        {
            errorOut = filePath + L": " + nodeLabel + L" missing valid 32-bit integer 'id'.";
            return false;
        }

        const std::wstring idLabel = L"node id " + std::to_wstring(outNode.id);

        auto nameIt = jNode.find("name");
        if (nameIt != jNode.end())
        {
            if (!nameIt->is_string())
            {
                errorOut = filePath + L": " + idLabel + L" field 'name' must be a string.";
                return false;
            }
            outNode.name = nameIt->get<std::string>();
        }

        auto parentIt = jNode.find("parent");
        if (parentIt != jNode.end() && !parentIt->is_null())
        {
            if (!ReadInt32Value(*parentIt, outNode.parentId))
            {
                errorOut = filePath + L": " + idLabel + L" field 'parent' must be a valid 32-bit integer.";
                return false;
            }
            outNode.hasParent = true;
        }

        auto modelIt = jNode.find("model");
        if (modelIt != jNode.end() && !modelIt->is_null())
        {
            if (!modelIt->is_string())
            {
                errorOut = filePath + L": " + idLabel + L" field 'model' must be a string.";
                return false;
            }
            outNode.model = modelIt->get<std::string>();
        }

        if (!ReadFloatArray(jNode, "position", outNode.position, 3, filePath, idLabel, errorOut) ||
            !ReadFloatArray(jNode, "rotation", outNode.rotation, 4, filePath, idLabel, errorOut))
        {
            return false;
        }

        auto scaleIt = jNode.find("scale");
        if (scaleIt != jNode.end())
        {
            if (!scaleIt->is_number() || !IsFiniteFloat(scaleIt->get<double>()))
            {
                errorOut = filePath + L": " + idLabel + L" field 'scale' must be a finite number.";
                return false;
            }
            outNode.scale = static_cast<float>(scaleIt->get<double>());
        }

        auto lightIt = jNode.find("pointLight");
        if (lightIt != jNode.end())
        {
            const std::wstring label = idLabel + L" pointLight";
            if (!lightIt->is_object())
            {
                errorOut = filePath + L": " + label + L" must be an object.";
                return false;
            }

            ScenePointLightDesc& light = outNode.pointLight;
            light.specified = true;
            if (!ReadFloatArray(*lightIt, "color", light.color, 3, filePath, label, errorOut, true))
                return false;

            auto range = lightIt->find("range");
            if (range == lightIt->end() || !range->is_number())
            {
                errorOut = filePath + L": " + label + L".range must be a number.";
                return false;
            }
            light.range = range->get<float>();

            auto intensity = lightIt->find("intensity");
            if (intensity != lightIt->end())
            {
                if (!intensity->is_number() || intensity->get<double>() < 0.0)
                {
                    errorOut = filePath + L": " + label + L".intensity must be a non-negative number.";
                    return false;
                }
                light.intensity = intensity->get<float>();
            }
        }

        auto animIt = jNode.find("animation");
        if (animIt != jNode.end() && !animIt->is_null())
        {
            if (!animIt->is_object())
            {
                errorOut = filePath + L": " + idLabel + L" field 'animation' must be an object.";
                return false;
            }
            auto clipIt = animIt->find("clip");
            if (clipIt == animIt->end() || !ReadUInt32Value(*clipIt, outNode.animation.clip))
            {
                errorOut = filePath + L": " + idLabel + L" field 'animation.clip' must be a non-negative 32-bit integer.";
                return false;
            }
            outNode.animation.specified = true;

            auto loopIt = animIt->find("loop");
            if (loopIt != animIt->end())
            {
                if (!loopIt->is_boolean())
                {
                    errorOut = filePath + L": " + idLabel + L" field 'animation.loop' must be a boolean.";
                    return false;
                }
                outNode.animation.loop = loopIt->get<bool>();
            }
        }

        return true;
    }

    bool ParseCameraJson(const json& root, const std::wstring& filePath, SceneCameraDesc& outCamera, std::wstring& errorOut)
    {
        auto camIt = root.find("camera");
        if (camIt == root.end() || camIt->is_null())
            return true;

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
        if (!ReadFloatArray(*camIt, "eye", outCamera.eye, 3, filePath, L"camera", errorOut) ||
            !ReadFloatArray(*camIt, "target", outCamera.target, 3, filePath, L"camera", errorOut))
        {
            return false;
        }
        outCamera.specified = true;
        return true;
    }

    bool ParseSunJson(const json& root, const std::wstring& filePath, SceneSunDesc& outSun, std::wstring& errorOut)
    {
        auto sunIt = root.find("sun");
        if (sunIt == root.end() || sunIt->is_null())
            return true;

        if (!sunIt->is_object())
        {
            errorOut = filePath + L": 'sun' must be an object.";
            return false;
        }
        if (!ReadFloatArray(*sunIt, "direction", outSun.direction, 3, filePath, L"sun", errorOut) ||
            !ReadFloatArray(*sunIt, "color", outSun.color, 3, filePath, L"sun", errorOut))
        {
            return false;
        }
        auto intIt = sunIt->find("intensity");
        if (intIt != sunIt->end())
        {
            if (!intIt->is_number() || !IsFiniteFloat(intIt->get<double>()))
            {
                errorOut = filePath + L": 'sun.intensity' must be a finite number.";
                return false;
            }
            outSun.intensity = static_cast<float>(intIt->get<double>());
        }
        outSun.specified = true;
        return true;
    }

    bool ParseEnvironmentJson(const json& root, const std::wstring& filePath, SceneEnvironmentDesc& outEnv, std::wstring& errorOut)
    {
        auto envIt = root.find("environment");
        if (envIt == root.end() || envIt->is_null())
            return true;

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
            outEnv.diffuse = diffIt->get<std::string>();
        }
        auto specIt = envIt->find("specular");
        if (specIt != envIt->end() && !specIt->is_null())
        {
            if (!specIt->is_string())
            {
                errorOut = filePath + L": 'environment.specular' must be a string.";
                return false;
            }
            outEnv.specular = specIt->get<std::string>();
        }
        auto biasIt = envIt->find("bias");
        if (biasIt != envIt->end())
        {
            if (!biasIt->is_number() || !IsFiniteFloat(biasIt->get<double>()))
            {
                errorOut = filePath + L": 'environment.bias' must be a finite number.";
                return false;
            }
            outEnv.bias = static_cast<float>(biasIt->get<double>());
        }
        outEnv.specified = true;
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
            SceneNodeDesc node;
            if (!ParseNodeJson((*nodesIt)[i], i, filePath, node, errorOut))
                return false;
            outDesc.nodes.push_back(std::move(node));
        }

        return ParseCameraJson(root, filePath, outDesc.camera, errorOut) &&
               ParseSunJson(root, filePath, outDesc.sun, errorOut) &&
               ParseEnvironmentJson(root, filePath, outDesc.environment, errorOut);
    }

    // Check the packed float products even in builds using /fp:fast.
#pragma float_control(precise, on, push)
    const wchar_t* InvalidPointLightField(const ScenePointLightDesc& light)
    {
        const float rangeSq = light.range * light.range;
        if (!(light.range > 0.0f && rangeSq > 0.0f && std::isfinite(rangeSq)))
            return L"range";
        if (!std::isfinite(light.intensity) || light.intensity < 0.0f)
            return L"intensity";
        for (float channel : light.color)
        {
            if (!std::isfinite(channel) || channel < 0.0f)
                return L"color";
            if (!std::isfinite(channel * light.intensity))
                return L"color * intensity";
        }
        return nullptr;
    }
#pragma float_control(pop)

    // Validates all semantic constraints on a SceneDescription and produces a
    // parent-before-child topological ordering of indices into desc.nodes.
    bool ValidateDescription(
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

            if (!IsFiniteVec3(node.position))
            {
                errorOut = sourceLabel + L": node " + std::to_wstring(node.id) + L" has non-finite position.";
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

            if (node.pointLight.specified)
            {
                if (const wchar_t* field = InvalidPointLightField(node.pointLight))
                {
                    errorOut = sourceLabel + L": node id " + std::to_wstring(node.id) + L" has invalid pointLight." + field + L".";
                    return false;
                }
            }

            if (node.animation.specified && node.model.empty())
            {
                errorOut = sourceLabel + L": node id " + std::to_wstring(node.id) + L" specifies 'animation' without a 'model'.";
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

        if (desc.camera.specified)
        {
            if (!IsFiniteVec3(desc.camera.eye) || !IsFiniteVec3(desc.camera.target))
            {
                errorOut = sourceLabel + L": 'camera.eye' and 'camera.target' must be finite.";
                return false;
            }
            const double dx = double(desc.camera.target[0]) - desc.camera.eye[0];
            const double dy = double(desc.camera.target[1]) - desc.camera.eye[1];
            const double dz = double(desc.camera.target[2]) - desc.camera.eye[2];
            if (dx * dx + dy * dy + dz * dz < 1e-12)
            {
                errorOut = sourceLabel + L": 'camera.eye' and 'camera.target' must be distinct.";
                return false;
            }
        }

        if (!IsFiniteVec3(desc.sun.direction) || !IsFiniteVec3(desc.sun.color))
        {
            errorOut = sourceLabel + L": 'sun.direction' and 'sun.color' must be finite.";
            return false;
        }
        const double sunLenSq =
            double(desc.sun.direction[0]) * desc.sun.direction[0] +
            double(desc.sun.direction[1]) * desc.sun.direction[1] +
            double(desc.sun.direction[2]) * desc.sun.direction[2];
        if (!std::isfinite(sunLenSq) || sunLenSq < 1e-12)
        {
            errorOut = sourceLabel + L": 'sun.direction' must be a non-zero vector.";
            return false;
        }
        if (!std::isfinite(desc.sun.intensity) || desc.sun.intensity < 0.0f)
        {
            errorOut = sourceLabel + L": 'sun.intensity' must be a non-negative finite number.";
            return false;
        }

        if (desc.environment.diffuse.empty() != desc.environment.specular.empty())
        {
            errorOut = sourceLabel + L": 'environment.diffuse' and 'environment.specular' must be provided as a pair.";
            return false;
        }
        if (!std::isfinite(desc.environment.bias) || desc.environment.bias < 0.0f)
        {
            errorOut = sourceLabel + L": 'environment.bias' must be a non-negative finite number.";
            return false;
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
    return ValidateDescription(outDesc, filePath, order, parents, errorOut);
}

bool SceneLoader::WriteDescription(const std::wstring& filePath, const SceneDescription& desc, std::wstring& errorOut)
{
    std::vector<uint32_t> order;
    std::vector<uint32_t> parents;
    if (!ValidateDescription(desc, filePath, order, parents, errorOut))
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
        const ScenePointLightDesc& light = node.pointLight;
        if (light.specified)
        {
            jNode["pointLight"] = {
                { "color", { light.color[0], light.color[1], light.color[2] } },
                { "intensity", light.intensity },
                { "range", light.range }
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

bool SceneLoader::Load(
    const std::wstring& sceneFilePath,
    ModelLoader& modelLoader,
    Scene& outScene,
    std::wstring& errorOut)
{
    const std::wstring resolvedScenePath = NormalizePathString(sceneFilePath);
    SceneDescription desc;
    if (!ParseDescriptionJson(resolvedScenePath, desc, errorOut))
    {
        outScene.Clear();
        return false;
    }

    const std::wstring baseDirectory = Utility::GetBasePath(resolvedScenePath);
    return BuildScene(desc, baseDirectory, resolvedScenePath, modelLoader, outScene, errorOut);
}

bool SceneLoader::BuildScene(
    const SceneDescription& desc,
    const std::wstring& baseDirectory,
    const std::wstring& sourceLabel,
    ModelLoader& modelLoader,
    Scene& outScene,
    std::wstring& errorOut)
{
    outScene.Clear();

    std::vector<uint32_t> order;
    std::vector<uint32_t> parentRuntimeIndex;
    if (!ValidateDescription(desc, sourceLabel, order, parentRuntimeIndex, errorOut))
        return false;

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

        const ScenePointLightDesc& light = src.pointLight;
        if (light.specified)
        {
            outScene.m_PointLights.push_back({ runtimeIdx, Vector3(light.color[0], light.color[1], light.color[2]),
                light.intensity, light.range });
        }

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

    outScene.m_InitialCameraTarget = target;
    outScene.m_Camera.SetEyeAtUp(eye, target, Vector3(kYUnitVector));
    outScene.m_Camera.SetZRange(0.1f, 1000.0f);
    outScene.UpdateCameraFarClip();
    outScene.m_Camera.Update();
    return true;
}
