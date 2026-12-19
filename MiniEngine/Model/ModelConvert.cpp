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

#include <atomic>
#include <fstream>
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

bool ModelConversion::CompileMesh(
    std::vector<Mesh*>& meshList,
    std::vector<byte>& bufferMemory,
    glTF::Mesh& srcMesh,
    uint32_t matrixIdx,
    int32_t skinIndex,
    const Matrix4& localToObject,
    BoundingSphere& boundingSphere,
    AxisAlignedBox& boundingBox
    )
{
    if (matrixIdx > UINT16_MAX || skinIndex > UINT16_MAX)
        return false;

    size_t totalVertexSize = 0;
    size_t totalDepthVertexSize = 0;
    size_t totalIndexSize = 0;

    BoundingSphere sphereOS(kZero);
    AxisAlignedBox bboxOS(kZero);

    std::vector<Primitive> primitives(srcMesh.primitives.size());
    for (uint32_t i = 0; i < primitives.size(); ++i)
    {
        const glTF::Primitive& src = srcMesh.primitives[i];
        if (src.material == nullptr || src.material->index > UINT16_MAX ||
            src.attributes[glTF::Primitive::kPosition] == nullptr)
            return false;
        OptimizeMesh(primitives[i], src, localToObject, skinIndex >= 0);
        if (!primitives[i].VB || !primitives[i].IB || primitives[i].primCount == 0)
            return false;
        sphereOS = sphereOS.Union(primitives[i].m_BoundsOS);
        bboxOS.AddBoundingBox(primitives[i].m_BBoxOS);
    }

    boundingSphere = sphereOS;
    boundingBox = bboxOS;

    using PrimitiveKey = std::tuple<uint32_t, bool, uint8_t>;
    std::map<PrimitiveKey, std::vector<const Primitive*>> renderMeshes;
    for (const Primitive& prim : primitives)
    {
        renderMeshes[{prim.materialIdx, prim.index32, prim.vertexFlags}].push_back(&prim);
        totalVertexSize += prim.VB->size();
        totalDepthVertexSize += prim.DepthVB->size();
        totalIndexSize += Math::AlignUp(prim.IB->size(), 4);
    }

    const size_t totalBufferSize = totalVertexSize + totalDepthVertexSize + totalIndexSize;
    if (bufferMemory.size() + totalBufferSize > UINT32_MAX)
        return false;

    Utility::ByteArray stagingBuffer;
    stagingBuffer.reset(new std::vector<byte>(totalBufferSize));
    uint8_t* uploadMem = stagingBuffer->data();

    uint32_t curVBOffset = 0;
    uint32_t curDepthVBOffset = (uint32_t)totalVertexSize;
    uint32_t curIBOffset = curDepthVBOffset + (uint32_t)totalDepthVertexSize;

    for (auto& iter : renderMeshes)
    {
        size_t numDraws = iter.second.size();
        if (numDraws > UINT16_MAX)
            return false;
        Mesh* mesh = static_cast<Mesh*>(std::calloc(1, Mesh::RecordSize(static_cast<uint16_t>(numDraws))));
        if (mesh == nullptr)
            return false;
        size_t vbSize = 0;
        size_t vbDepthSize = 0;
        size_t ibSize = 0;

        // Compute local space bounding sphere for all submeshes
        BoundingSphere collectiveSphere(kZero);

        for (auto& draw : iter.second)
        {
            vbSize += draw->VB->size();
            vbDepthSize += draw->DepthVB->size();
            ibSize += draw->IB->size();
            collectiveSphere = collectiveSphere.Union(draw->m_BoundsLS);
        }

        mesh->bounds[0] = collectiveSphere.GetCenter().GetX();
        mesh->bounds[1] = collectiveSphere.GetCenter().GetY();
        mesh->bounds[2] = collectiveSphere.GetCenter().GetZ();
        mesh->bounds[3] = collectiveSphere.GetRadius();
        mesh->vbOffset = (uint32_t)bufferMemory.size() + curVBOffset;
        mesh->vbSize = (uint32_t)vbSize;
        mesh->vbDepthOffset = (uint32_t)bufferMemory.size() + curDepthVBOffset;
        mesh->vbDepthSize = (uint32_t)vbDepthSize;
        mesh->ibOffset = (uint32_t)bufferMemory.size() + curIBOffset;
        mesh->ibSize = (uint32_t)ibSize;
        const Primitive& firstDraw = *iter.second.front();
        mesh->vbStride = firstDraw.vertexStride;
        mesh->ibFormat = static_cast<uint8_t>(firstDraw.index32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT);
        mesh->depthStride = firstDraw.depthStride;
        mesh->vertexFlags = firstDraw.vertexFlags;
        mesh->transformIndex = static_cast<uint16_t>(matrixIdx);
        mesh->materialIndex = static_cast<uint16_t>(firstDraw.materialIdx);
        if ((mesh->vertexFlags & kHasSkin) != 0)
        {
            mesh->numJoints = UINT16_MAX;
            mesh->startJoint = static_cast<uint16_t>(skinIndex);
        }
        mesh->numDraws = static_cast<uint16_t>(numDraws);

        const uint32_t depthStride = mesh->depthStride;
        uint32_t drawIdx = 0;
        uint32_t vbBytes = 0;
        uint32_t depthBytes = 0;
        uint32_t ibBytes = 0;
        for (auto& draw : iter.second)
        {
            const uint32_t indexStride = draw->index32 ? 4u : 2u;
            ASSERT(vbBytes % draw->vertexStride == 0);
            ASSERT(depthBytes % depthStride == 0);
            ASSERT(vbBytes / draw->vertexStride == depthBytes / depthStride,
                "Color and depth vertex streams must stay aligned in vertex count.");
            ASSERT(ibBytes % indexStride == 0);

            Mesh::Draw& d = mesh->draw[drawIdx++];
            d.primCount = draw->primCount;
            d.baseVertex = vbBytes / draw->vertexStride;
            d.startIndex = ibBytes / indexStride;

            std::memcpy(uploadMem + curVBOffset + vbBytes, draw->VB->data(), draw->VB->size());
            std::memcpy(uploadMem + curDepthVBOffset + depthBytes, draw->DepthVB->data(), draw->DepthVB->size());
            std::memcpy(uploadMem + curIBOffset + ibBytes, draw->IB->data(), draw->IB->size());

            vbBytes += static_cast<uint32_t>(draw->VB->size());
            depthBytes += static_cast<uint32_t>(draw->DepthVB->size());
            ibBytes += static_cast<uint32_t>(draw->IB->size());
        }

        curVBOffset += (uint32_t)vbSize;
        curDepthVBOffset += (uint32_t)vbDepthSize;
        curIBOffset += (uint32_t)Math::AlignUp(ibSize, 4);

        meshList.push_back(mesh);
    }

    bufferMemory.insert(bufferMemory.end(), stagingBuffer->begin(), stagingBuffer->end());
    return true;
}


struct CompiledMeshRange
{
    size_t firstMesh = 0;
    size_t meshCount = 0;
};

using CompiledMeshCache = std::unordered_map<const glTF::Mesh*, CompiledMeshRange>;

static uint32_t WalkGraph(
    std::vector<GraphNode>& sceneGraph,
    BoundingSphere& modelBSphere,
    AxisAlignedBox& modelBBox,
    std::vector<Mesh*>& meshList,
    std::vector<byte>& bufferMemory,
    CompiledMeshCache& meshCache,
    const std::vector<glTF::Node*>& siblings,
    uint32_t curPos,
    const Matrix4& xform
    )
{
    size_t numSiblings = siblings.size();

    for (size_t i = 0; i < numSiblings; ++i)
    {
        if (curPos >= sceneGraph.size() || curPos > UINT16_MAX)
            return UINT32_MAX;

        glTF::Node* curNode = siblings[i];
        GraphNode& thisGraphNode = sceneGraph[curPos];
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
                        const Mesh* src = meshList[range.firstMesh + m];
                        const size_t recordBytes = Mesh::RecordSize(src->numDraws);
                        Mesh* clone = static_cast<Mesh*>(std::malloc(recordBytes));
                        if (clone == nullptr)
                            return UINT32_MAX;
                        std::memcpy(clone, src, recordBytes);
                        clone->transformIndex = static_cast<uint16_t>(curPos);
                        meshList.push_back(clone);
                    }
                    ComputeMeshObjectBounds(*curNode->mesh, LocalXform, sphereOS, boxOS);
                }
                else
                {
                    const size_t firstMesh = meshList.size();
                    if (!CompileMesh(meshList, bufferMemory, *curNode->mesh, curPos, -1, LocalXform, sphereOS, boxOS))
                        return UINT32_MAX;
                    meshCache.emplace(curNode->mesh, CompiledMeshRange{ firstMesh, meshList.size() - firstMesh });
                }
            }
            else if (!CompileMesh(meshList, bufferMemory, *curNode->mesh, curPos,
                curNode->skinIndex, LocalXform, sphereOS, boxOS))
            {
                return UINT32_MAX;
            }

            modelBSphere = modelBSphere.Union(sphereOS);
            modelBBox.AddBoundingBox(boxOS);
        }

        uint32_t nextPos = curPos + 1;

        if (curNode->children.size() > 0)
        {
            thisGraphNode.hasChildren = 1;
            nextPos = WalkGraph(sceneGraph, modelBSphere, modelBBox, meshList, bufferMemory, meshCache, curNode->children, nextPos, LocalXform);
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
    for (Mesh* mesh : model.m_Meshes)
    {
        if (mesh->numJoints != 0)
        {
            if (mesh->startJoint >= skinMap.size())
                return false;
            const auto offsetAndCount = skinMap[mesh->startJoint];
            mesh->startJoint = offsetAndCount.first;
            mesh->numJoints = offsetAndCount.second;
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

    // Aggregate all of the vertex and index buffers in this unified buffer
    std::vector<byte>& bufferMemory = model.m_GeometryData;

    model.m_BoundingSphere = BoundingSphere(kZero);
    model.m_BoundingBox = AxisAlignedBox(kZero);
    CompiledMeshCache meshCache;
    uint32_t numNodes = WalkGraph(model.m_SceneGraph, model.m_BoundingSphere, model.m_BoundingBox,
        model.m_Meshes, bufferMemory, meshCache, scene->nodes, 0, Matrix4(kIdentity));
    if (numNodes == UINT32_MAX)
        return false;
    model.m_SceneGraph.resize(numNodes);

    BuildAnimations(model, asset);
    return BuildSkins(model, asset);
}

bool ModelConversion::SaveModel(const std::wstring& filePath, const ModelData& data)
{
    FileHeader header;
    std::memcpy(header.id, "MINI", 4);
    header.version = kMiniFileVersion;
    header.numNodes = (uint32_t)data.m_SceneGraph.size();
    header.numMeshes = (uint32_t)data.m_Meshes.size();
    header.numMaterials = (uint32_t)data.m_MaterialConstants.size();
    uint64_t meshDataSize = 0;
    for (const Mesh* mesh : data.m_Meshes)
        meshDataSize += Mesh::RecordSize(mesh->numDraws);
    if (meshDataSize > UINT32_MAX)
        return false;
    header.meshDataSize = static_cast<uint32_t>(meshDataSize);
    header.numTextures = (uint32_t)data.m_TextureNames.size();
    header.stringTableSize = 0;
    for (const std::string& str : data.m_TextureNames)
        header.stringTableSize += (uint32_t)str.size() + 1;
    header.geometrySize = (uint32_t)data.m_GeometryData.size();
    header.keyFrameDataSize = (uint32_t)data.m_AnimationKeyFrameData.size();
    header.numAnimationCurves = (uint32_t)data.m_AnimationCurves.size();
    header.numAnimations = (uint32_t)data.m_Animations.size();
    header.numJoints = (uint32_t)data.m_JointIndices.size();
    header.boundingSphere[0] = data.m_BoundingSphere.GetCenter().GetX();
    header.boundingSphere[1] = data.m_BoundingSphere.GetCenter().GetY();
    header.boundingSphere[2] = data.m_BoundingSphere.GetCenter().GetZ();
    header.boundingSphere[3] = data.m_BoundingSphere.GetRadius();
    header.minPos[0] = data.m_BoundingBox.GetMin().GetX();
    header.minPos[1] = data.m_BoundingBox.GetMin().GetY();
    header.minPos[2] = data.m_BoundingBox.GetMin().GetZ();
    header.maxPos[0] = data.m_BoundingBox.GetMax().GetX();
    header.maxPos[1] = data.m_BoundingBox.GetMax().GetY();
    header.maxPos[2] = data.m_BoundingBox.GetMax().GetZ();

    // Keep the previously published cache readable until the replacement is complete.
    static std::atomic<uint32_t> saveSequence{0};
    const std::wstring tempPath = filePath + L".tmp." + std::to_wstring(GetCurrentProcessId()) +
        L"." + std::to_wstring(saveSequence.fetch_add(1, std::memory_order_relaxed));
    std::ofstream outFile(tempPath, std::ios::out | std::ios::binary);
    if (!outFile)
        return false;

    outFile.write((char*)&header, sizeof(FileHeader));
    outFile.write((char*)data.m_GeometryData.data(), header.geometrySize);
    outFile.write((char*)data.m_SceneGraph.data(), header.numNodes * sizeof(GraphNode));
    for (const Mesh* mesh : data.m_Meshes)
        outFile.write((char*)mesh, Mesh::RecordSize(mesh->numDraws));
    outFile.write((char*)data.m_MaterialConstants.data(), header.numMaterials * sizeof(MaterialConstantData));
    outFile.write((char*)data.m_MaterialTextures.data(), header.numMaterials * sizeof(MaterialTextureData));
    for (uint32_t i = 0; i < header.numTextures; ++i)
        outFile << data.m_TextureNames[i] << '\0';
    outFile.write((char*)data.m_TextureOptions.data(), header.numTextures * sizeof(uint8_t));

    if (header.numAnimations > 0)
    {
        ASSERT(header.keyFrameDataSize > 0 && header.numAnimationCurves > 0);
        outFile.write((char*)data.m_AnimationKeyFrameData.data(), header.keyFrameDataSize);
        outFile.write((char*)data.m_AnimationCurves.data(), header.numAnimationCurves * sizeof(AnimationCurve));
        outFile.write((char*)data.m_Animations.data(), header.numAnimations * sizeof(AnimationSet));
    }
    else
    {
        ASSERT(header.keyFrameDataSize == 0 && header.numAnimationCurves == 0);
    }

    if (header.numJoints)
    {
        ASSERT(header.numJoints == (uint32_t)data.m_JointIBMs.size());
        outFile.write((char*)data.m_JointIndices.data(), header.numJoints * sizeof(uint16_t));
        outFile.write((char*)data.m_JointIBMs.data(), header.numJoints * sizeof(Matrix4));
    }

    outFile.close();
    if (outFile && MoveFileExW(tempPath.c_str(), filePath.c_str(), MOVEFILE_REPLACE_EXISTING))
        return true;

    DeleteFileW(tempPath.c_str());
    return false;
}
