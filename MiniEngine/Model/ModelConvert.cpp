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

#include "ModelLoader.h"
#include "glTF.h"
#include "TextureConvert.h"
#include "MeshConvert.h"
#include "TextureManager.h"
#include "GraphicsCommon.h"
#include "../Core/Utility.h"
#include "../Core/Math/Common.h"

#include <map>
#include <tuple>
#include <unordered_map>

using namespace DirectX;
using namespace Math;
using namespace ModelConversion;
using namespace Graphics;

static inline Vector3 SafeNormalize(Vector3 x)
{
    float lenSq = LengthSquare(x);
    return lenSq < 1e-10f ? Vector3(kXUnitVector) : x * RecipSqrt(lenSq);
}

static void AppendSourceRange(std::vector<byte>& bytes, const Primitive& p)
{
    // These length-prefixed blocks follow the shared model tables in the source key.
    const auto append = [&](const auto* data, size_t count)
    {
        const uint64_t size = data ? count * sizeof(*data) : 0;
        const size_t start = bytes.size();
        bytes.resize(start + sizeof(size) + size);
        std::memcpy(bytes.data() + start, &size, sizeof(size));
        if (size)
            std::memcpy(bytes.data() + start + sizeof(size), data, size);
    };
    append(p.position.get(), p.vertexCount);
    append(p.normal.get(), p.vertexCount);
    append(p.tangent.get(), p.vertexCount);
    append(p.texcoord0.get(), p.vertexCount);
    append(p.texcoord1.get(), p.vertexCount);
    append(p.joints.get(), p.vertexCount);
    append(p.weights.get(), p.vertexCount);
    append(p.indices.data(), p.indices.size());
}

static bool EncodeIndexed(ModelData& model, const std::vector<const Primitive*>& ranges,
    uint32_t& vb, uint32_t& depth, uint32_t& ib)
{
    const Primitive& first = *ranges.front();
    IndexedDescriptor d = {};
    d.vbOffset = vb;
    d.vbDepthOffset = depth;
    d.ibOffset = ib;
    d.vbStride = first.vertexStride;
    d.depthStride = first.depthStride;
    d.ibFormat = first.index32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
    byte* output = model.indexedBytes.data();
    for (const Primitive* p : ranges)
    {
        const uint32_t indexSize = p->index32 ? 4 : 2;
        d.draws.push_back({static_cast<uint32_t>(p->indices.size()), (ib - d.ibOffset) / indexSize,
            (vb - d.vbOffset) / d.vbStride});
        if (!WriteVertices(*p, output + vb) || !WriteDepthVertices(*p, output + depth))
            return false;
        if (p->index32)
            std::memcpy(output + ib, p->indices.data(), p->indices.size() * 4);
        else
        {
            auto* dest = reinterpret_cast<uint16_t*>(output + ib);
            for (uint32_t index : p->indices)
                *dest++ = static_cast<uint16_t>(index);
        }
        vb += p->vertexCount * d.vbStride;
        depth += p->vertexCount * d.depthStride;
        ib += static_cast<uint32_t>(p->indices.size() * indexSize);
    }
    d.vbSize = vb - d.vbOffset;
    d.vbDepthSize = depth - d.vbDepthOffset;
    d.ibSize = ib - d.ibOffset;
    ib = Math::AlignUp(ib, 4);
    model.indexed.push_back(std::move(d));
    return true;
}

bool ModelConversion::CompileMesh(ModelData& model, glTF::Mesh& srcMesh, uint32_t matrixIdx,
    int32_t skinIndex, const Matrix4& localToObject, BoundingSphere& boundingSphere, AxisAlignedBox& boundingBox)
{
    using PrimitiveKey = std::tuple<uint32_t, bool, uint8_t>;
    std::map<PrimitiveKey, std::vector<const Primitive*>> groups;
    std::vector<Primitive> primitives(srcMesh.primitives.size());
    uint64_t vertexSize = 0, depthSize = 0, indexSize = 0;
    boundingSphere = BoundingSphere(kZero);
    boundingBox = AxisAlignedBox(kZero);
    for (size_t i = 0; i < primitives.size(); ++i)
    {
        const glTF::Primitive& src = srcMesh.primitives[i];
        Primitive& p = primitives[i];
        if (!src.material || src.material->index >= model.m_MaterialConstants.size() ||
            !src.attributes[glTF::Primitive::kPosition] || !ExtractPrimitive(p, src, localToObject, skinIndex >= 0))
            return false;
        boundingSphere = boundingSphere.Union(p.m_BoundsOS);
        boundingBox.AddBoundingBox(p.m_BBoxOS);
        groups[{p.materialIdx, p.index32, p.vertexFlags}].push_back(&p);
        vertexSize += uint64_t(p.vertexCount) * p.vertexStride;
        depthSize += uint64_t(p.vertexCount) * p.depthStride;
        indexSize += Math::AlignUp(p.indices.size() * (p.index32 ? 4 : 2), 4);
    }

    uint32_t vb = 0, depth = 0, ib = 0;
    if (model.buildIndexed)
    {
        const uint64_t end = model.indexedBytes.size() + vertexSize + depthSize + indexSize;
        if (end > UINT32_MAX)
            return false;
        vb = static_cast<uint32_t>(model.indexedBytes.size());
        depth = vb + static_cast<uint32_t>(vertexSize);
        ib = depth + static_cast<uint32_t>(depthSize);
        model.indexedBytes.resize(end);
    }

    for (const auto& group : groups)
    {
        const auto& ranges = group.second;
        const Primitive& first = *ranges.front();
        BoundingSphere sphere(kZero);
        for (const Primitive* p : ranges)
        {
            sphere = sphere.Union(p->m_BoundsLS);
            AppendSourceRange(model.sourceRanges, *p);
        }

        const bool skin = (first.vertexFlags & kHasSkin) != 0;
        const uint32_t id = static_cast<uint32_t>(model.geometries.size());
        GeometryMetadata metadata = {};
        XMStoreFloat4(&metadata.localSphere, static_cast<Vector4>(sphere));
        metadata.attributeFlags = first.vertexFlags;
        model.geometries.push_back(metadata);
        model.meshes.push_back({id, matrixIdx, first.materialIdx, skin ? uint32_t(skinIndex) : 0u, skin ? UINT32_MAX : 0u});

        const bool blend = (model.m_MaterialConstants[first.materialIdx].flags & kMaterialAlphaBlend) != 0;
        if (model.buildIndexed && !EncodeIndexed(model, ranges, vb, depth, ib))
            return false;
        if (model.buildMeshlets && !EncodeMeshlets(model, ranges, blend))
            return false;
    }
    return true;
}

struct CompiledMeshRange
{
    size_t firstMesh = 0;
    size_t meshCount = 0;
};

using CompiledMeshCache = std::unordered_map<const glTF::Mesh*, CompiledMeshRange>;

static uint32_t WalkGraph(
    ModelData& model,
    CompiledMeshCache& meshCache,
    const std::vector<glTF::Node*>& siblings,
    uint32_t curPos,
    const Matrix4& xform
    )
{
    auto& sceneGraph = model.m_SceneGraph;
    auto& meshList = model.meshes;
    size_t numSiblings = siblings.size();

    for (size_t i = 0; i < numSiblings; ++i)
    {
        if (curPos >= sceneGraph.size() || curPos > UINT16_MAX)
            return UINT32_MAX;

        glTF::Node* curNode = siblings[i];
        GraphNode& thisGraphNode = sceneGraph[curPos];
        thisGraphNode.staleMatrix = 0;
        thisGraphNode.hasChildren = 0;
        thisGraphNode.hasSibling = 0;
        thisGraphNode.matrixIdx = curPos;
        thisGraphNode.skeletonRoot = curNode->skeletonRoot;
        curNode->linearIdx = curPos;

        // They might not be used, but we have space to hold the neutral values which could be
        // useful when updating the matrix via animation.
        std::memcpy((float*)&thisGraphNode.scale, curNode->scale, sizeof(curNode->scale));
        std::memcpy((float*)&thisGraphNode.rotation, curNode->rotation, sizeof(curNode->rotation));

        if (curNode->hasMatrix)
        {
            std::memcpy((float*)&thisGraphNode.xform, curNode->matrix, sizeof(curNode->matrix));
        }
        else
        {
            thisGraphNode.xform = Matrix4(
                Matrix3(thisGraphNode.rotation) * Matrix3::MakeScale(thisGraphNode.scale),
                Vector3(*(const XMFLOAT3*)curNode->translation)
            );
        }

        const Matrix4 LocalXform = xform * thisGraphNode.xform;

        if (!curNode->pointsToCamera && curNode->mesh != nullptr)
        {
            BoundingSphere sphereOS(kZero);
            AxisAlignedBox boxOS(kZero);

            if (curNode->skinIndex < 0)
            {
                auto cached = meshCache.find(curNode->mesh);
                if (cached != meshCache.end())
                {
                    const CompiledMeshRange range = cached->second;
                    for (size_t m = 0; m < range.meshCount; ++m)
                    {
                        MeshInstance instance = meshList[range.firstMesh + m];
                        instance.nodeIndex = curPos;
                        meshList.push_back(instance);
                    }
                    ComputeMeshObjectBounds(*curNode->mesh, LocalXform, sphereOS, boxOS);
                }
                else
                {
                    const size_t firstMesh = meshList.size();
                    if (!CompileMesh(model, *curNode->mesh, curPos, -1, LocalXform, sphereOS, boxOS))
                        return UINT32_MAX;
                    meshCache.emplace(curNode->mesh, CompiledMeshRange{ firstMesh, meshList.size() - firstMesh });
                }
            }
            else if (!CompileMesh(model, *curNode->mesh, curPos,
                curNode->skinIndex, LocalXform, sphereOS, boxOS))
            {
                return UINT32_MAX;
            }

            model.m_BoundingSphere = model.m_BoundingSphere.Union(sphereOS);
            model.m_BoundingBox.AddBoundingBox(boxOS);
        }

        uint32_t nextPos = curPos + 1;

        if (curNode->children.size() > 0)
        {
            thisGraphNode.hasChildren = 1;
            nextPos = WalkGraph(model, meshCache, curNode->children, nextPos, LocalXform);
        }

        if (nextPos == UINT32_MAX)
            return UINT32_MAX;

        // Are there more siblings?
        if (i + 1 < numSiblings)
        {
            thisGraphNode.hasSibling = 1;
        }
        
        curPos = nextPos;
    }

    return curPos;
}

inline void CompileTexture(const std::wstring& basePath, const std::string& fileName, uint8_t flags)
{
    CompileTextureOnDemand(basePath + Utility::UTF8ToWideString(fileName), flags);
}

inline void SetTextureOptions(std::map<std::string, uint8_t>& optionsMap, glTF::Texture* texture, uint8_t options)
{
    if (texture && texture->source && optionsMap.find(texture->source->path) == optionsMap.end())
        optionsMap[texture->source->path] = options;
}

void BuildMaterials(ModelData& model, const glTF::Asset& asset)
{
    // Replace texture filename extensions with "DDS" in the string table
    model.m_TextureNames.resize(asset.m_images.size());
    for (size_t i = 0; i < asset.m_images.size(); ++i)
        model.m_TextureNames[i] = asset.m_images[i].path;

    std::map<std::string, uint8_t> textureOptions;

    const uint32_t numMaterials = (uint32_t)asset.m_materials.size();

    model.m_MaterialConstants.resize(numMaterials);
    model.m_MaterialTextures.resize(numMaterials);

    for (uint32_t i = 0; i < numMaterials; ++i)
    {
        const glTF::Material& srcMat = asset.m_materials[i];

        MaterialConstantData& material = model.m_MaterialConstants[i];
        material.baseColorFactor[0] = srcMat.baseColorFactor[0];
        material.baseColorFactor[1] = srcMat.baseColorFactor[1];
        material.baseColorFactor[2] = srcMat.baseColorFactor[2];
        material.baseColorFactor[3] = srcMat.baseColorFactor[3];
        material.emissiveFactor[0] = srcMat.emissiveFactor[0];
        material.emissiveFactor[1] = srcMat.emissiveFactor[1];
        material.emissiveFactor[2] = srcMat.emissiveFactor[2];
        material.normalTextureScale = srcMat.normalTextureScale;
        material.metallicFactor = srcMat.metallicFactor;
        material.roughnessFactor = srcMat.roughnessFactor;
        material.flags = srcMat.flags;

        MaterialTextureData& dstMat = model.m_MaterialTextures[i];
        dstMat.addressModes = 0;

        for (uint32_t ti = 0; ti < kNumTextures; ++ti)
        {
            dstMat.stringIdx[ti] = kMissingTexture;

            if (srcMat.textures[ti] != nullptr)
            {
                if (srcMat.textures[ti]->source != nullptr)
                {
                    dstMat.stringIdx[ti] = uint16_t(srcMat.textures[ti]->source - asset.m_images.data());
                }

                if (srcMat.textures[ti]->sampler != nullptr)
                {
                    dstMat.addressModes |= srcMat.textures[ti]->sampler->wrapS << (ti * 4);
                    dstMat.addressModes |= srcMat.textures[ti]->sampler->wrapT << (ti * 4 + 2);
                }
                else
                {
                    dstMat.addressModes |= 0x5 << (ti * 4);
                }
            }
            else
            {
                dstMat.addressModes |= 0x5 << (ti * 4);
            }
        }

        SetTextureOptions(textureOptions, srcMat.textures[kBaseColor], TextureOptions(true, srcMat.alphaBlend | srcMat.alphaTest));
        SetTextureOptions(textureOptions, srcMat.textures[kMetallicRoughness], TextureOptions(false));
        SetTextureOptions(textureOptions, srcMat.textures[kOcclusion], TextureOptions(false));
        SetTextureOptions(textureOptions, srcMat.textures[kEmissive], TextureOptions(true));
        SetTextureOptions(textureOptions, srcMat.textures[kNormal], TextureOptions(false));
    }

    model.m_TextureOptions.clear();
    for (auto name : model.m_TextureNames)
    {
        auto iter = textureOptions.find(name);
        if (iter != textureOptions.end())
        {
            model.m_TextureOptions.push_back(iter->second);
            CompileTextureOnDemand(asset.m_basePath + Utility::UTF8ToWideString(iter->first), iter->second);
        }
        else
            model.m_TextureOptions.push_back(0xFF);
    }
    ASSERT(model.m_TextureOptions.size() == model.m_TextureNames.size());
}

void BuildAnimations(ModelData& model, const glTF::Asset& asset)
{
    size_t numAnimations = asset.m_animations.size();
    if (numAnimations == 0)
        return;

    model.m_Animations.resize(numAnimations);
    uint32_t animIdx = 0;

    for (const glTF::Animation& anim : asset.m_animations)
    {
        AnimationSet& animSet = model.m_Animations[animIdx++];
        animSet.duration = 0.0f;
        animSet.firstCurve = (uint32_t)model.m_AnimationCurves.size();
        animSet.numCurves = (uint32_t)anim.m_channels.size();

        for (size_t i = 0; i < animSet.numCurves; ++i)
        {
            const glTF::AnimChannel& channel = anim.m_channels[i];
            const glTF::AnimSampler& sampler = *channel.m_sampler;

            ASSERT(channel.m_target->linearIdx >= 0);

            AnimationCurve curve;
            curve.targetNode = channel.m_target->linearIdx;
            curve.targetPath = channel.m_path;
            curve.interpolation = sampler.m_interpolation;
            curve.keyFrameOffset = model.m_AnimationKeyFrameData.size();
            curve.keyFrameFormat = std::min<uint32_t>(sampler.m_output->componentType, AnimationCurve::kFloat);
            curve.numSegments = sampler.m_output->count - 1.0f;

            // In glTF, stride==0 means "packed tightly"
            if (sampler.m_output->stride == 0)
            {
                uint32_t numComponents = sampler.m_output->type + 1;
                uint32_t bytesPerComponent = sampler.m_output->componentType / 2 + 1;
                curve.keyFrameStride = numComponents * bytesPerComponent / 4;
            }
            else
            {
                ASSERT(sampler.m_output->stride <= 16 && sampler.m_output->stride % 4 == 0);
                curve.keyFrameStride = sampler.m_output->stride / 4;
            }

            // Determine start and stop time stamps
            const float* timeStamps = (float*)sampler.m_input->dataPtr;
            curve.startTime = timeStamps[0];

            const float endTime = timeStamps[sampler.m_output->count - 1];
            curve.rangeScale = endTime > curve.startTime ? curve.numSegments / (endTime - curve.startTime) : 0.0f;

            animSet.duration = std::max<float>(animSet.duration, endTime);

            // Append this curve data
            model.m_AnimationKeyFrameData.insert(
                model.m_AnimationKeyFrameData.end(),
                sampler.m_output->dataPtr,
                sampler.m_output->dataPtr + sampler.m_output->count * curve.keyFrameStride * 4);

            model.m_AnimationCurves.push_back(curve);
        }
    }
}

bool BuildSkins(ModelData& model, const glTF::Asset& asset)
{
    std::vector<std::pair<uint16_t, uint16_t>> skinMap;
    skinMap.reserve(asset.m_skins.size());

    for (const glTF::Skin& skin : asset.m_skins)
    {
        if (skin.joints.empty() || skin.joints.size() > UINT16_MAX ||
            model.m_JointIndices.size() > UINT16_MAX)
            return false;

        uint16_t numJoints = (uint16_t)skin.joints.size();
        uint16_t curOffset = (uint16_t)model.m_JointIndices.size();
        skinMap.push_back(std::make_pair(curOffset, numJoints));

        // Append remapped joint indices
        for (glTF::Node* joint : skin.joints)
        {
            if (joint->linearIdx < 0 || joint->linearIdx > UINT16_MAX)
                return false;
            model.m_JointIndices.push_back((uint16_t)joint->linearIdx);
        }

        if (skin.inverseBindMatrices == nullptr)
        {
            model.m_JointIBMs.insert(model.m_JointIBMs.end(), numJoints, Matrix4(kIdentity));
        }
        else
        {
            if (skin.inverseBindMatrices->count != numJoints)
                return false;
            const size_t first = model.m_JointIBMs.size();
            model.m_JointIBMs.resize(first + numJoints);
            std::memcpy(model.m_JointIBMs.data() + first, skin.inverseBindMatrices->dataPtr,
                numJoints * sizeof(Matrix4));
        }
    }

    // Assign skinned meshes the proper joint offset and count
    for (auto& mesh : model.meshes)
    {
        if (mesh.numJoints != 0)
        {
            if (mesh.startJoint >= skinMap.size())
                return false;
            const auto offsetAndCount = skinMap[mesh.startJoint];
            mesh.startJoint = offsetAndCount.first;
            mesh.numJoints = offsetAndCount.second;
        }
    }
    return true;
}

bool ModelConversion::BuildModel(ModelData& model, const glTF::Asset& asset, int sceneIdx)
{
    if (asset.m_materials.size() > UINT16_MAX + 1u || asset.m_images.size() > kMissingTexture)
        return false;

    BuildMaterials(model, asset);

    // Generate scene graph and meshes
    model.m_SceneGraph.resize(asset.m_nodes.size());
    const glTF::Scene* scene = sceneIdx < 0 ? asset.m_scene : &asset.m_scenes[sceneIdx];
    if (scene == nullptr)
        return false;

    model.m_BoundingSphere = BoundingSphere(kZero);
    model.m_BoundingBox = AxisAlignedBox(kZero);
    CompiledMeshCache meshCache;
    uint32_t numNodes = WalkGraph(model, meshCache, scene->nodes, 0, Matrix4(kIdentity));
    if (numNodes == UINT32_MAX)
        return false;
    model.m_SceneGraph.resize(numNodes);

    BuildAnimations(model, asset);
    return BuildSkins(model, asset);
}
