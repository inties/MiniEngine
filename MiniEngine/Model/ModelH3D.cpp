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
// Author:  Alex Nankervis
//

#include "ModelH3D.h"
#include <fstream>

using namespace std;
using namespace Math;

ModelH3D::ModelH3D()
    : m_pMesh(nullptr)
    , m_pMaterial(nullptr)
    , m_pVertexData(nullptr)
    , m_pIndexData(nullptr)
    , m_pVertexDataDepth(nullptr)
    , m_pIndexDataDepth(nullptr)
{
    Clear();
}

ModelH3D::~ModelH3D()
{
    Clear();
}

void ModelH3D::Clear()
{
    delete [] m_pMesh;
    m_pMesh = nullptr;
    m_Header.meshCount = 0;

    delete [] m_pMaterial;
    m_pMaterial = nullptr;
    m_Header.materialCount = 0;

    delete [] m_pVertexData;
    delete [] m_pIndexData;
    delete [] m_pVertexDataDepth;
    delete [] m_pIndexDataDepth;

    m_pVertexData = nullptr;
    m_Header.vertexDataByteSize = 0;
    m_pIndexData = nullptr;
    m_Header.indexDataByteSize = 0;
    m_pVertexDataDepth = nullptr;
    m_Header.vertexDataByteSizeDepth = 0;
    m_pIndexDataDepth = nullptr;

    m_Header.boundingBox = AxisAlignedBox();
}

// assuming at least 3 floats for position
void ModelH3D::ComputeMeshBoundingBox(uint32_t meshIndex, AxisAlignedBox& bbox) const
{
    const Mesh *mesh = m_pMesh + meshIndex;

    bbox = AxisAlignedBox();

    if (mesh->vertexCount > 0)
    {
        uint32_t vertexStride = mesh->vertexStride;

        const float *p = (float*)(m_pVertexData + mesh->vertexDataByteOffset + mesh->attrib[attrib_position].offset);
        const float *pEnd = (float*)(m_pVertexData + mesh->vertexDataByteOffset + mesh->vertexCount * mesh->vertexStride + mesh->attrib[attrib_position].offset);

        while (p < pEnd)
        {
            Vector3 pos(*(p + 0), *(p + 1), *(p + 2));

            bbox.AddPoint(pos);

            (*(uint8_t**)&p) += vertexStride;
        }
    }
}

void ModelH3D::ComputeGlobalBoundingBox(AxisAlignedBox &bbox) const
{
    bbox = AxisAlignedBox();

    if (m_Header.meshCount > 0)
    {
        for (uint32_t meshIndex = 0; meshIndex < m_Header.meshCount; meshIndex++)
        {
            const Mesh *mesh = m_pMesh + meshIndex;
            bbox.AddBoundingBox(mesh->boundingBox);
        }
    }
}

void ModelH3D::ComputeAllBoundingBoxes()
{
    for (uint32_t meshIndex = 0; meshIndex < m_Header.meshCount; meshIndex++)
    {
        Mesh *mesh = m_pMesh + meshIndex;
        ComputeMeshBoundingBox(meshIndex, mesh->boundingBox);
    }
    ComputeGlobalBoundingBox(m_Header.boundingBox);
}

bool ModelH3D::LoadH3D(const wstring& filename)
{
    Clear();
    std::ifstream file(filename, ios::in | ios::binary);
    if (!file.read(reinterpret_cast<char*>(&m_Header), sizeof(Header)))
    {
        Clear();
        return false;
    }

    m_pMesh = new Mesh[m_Header.meshCount];
    m_pMaterial = new Material[m_Header.materialCount];
    m_pVertexData = new unsigned char[m_Header.vertexDataByteSize];
    m_pIndexData = new unsigned char[m_Header.indexDataByteSize];
    m_pVertexDataDepth = new unsigned char[m_Header.vertexDataByteSizeDepth];
    m_pIndexDataDepth = new unsigned char[m_Header.indexDataByteSize];

    if (!file.read(reinterpret_cast<char*>(m_pMesh), sizeof(Mesh) * m_Header.meshCount) ||
        !file.read(reinterpret_cast<char*>(m_pMaterial), sizeof(Material) * m_Header.materialCount) ||
        !file.read(reinterpret_cast<char*>(m_pVertexData), m_Header.vertexDataByteSize) ||
        !file.read(reinterpret_cast<char*>(m_pIndexData), m_Header.indexDataByteSize) ||
        !file.read(reinterpret_cast<char*>(m_pVertexDataDepth), m_Header.vertexDataByteSizeDepth) ||
        !file.read(reinterpret_cast<char*>(m_pIndexDataDepth), m_Header.indexDataByteSize))
    {
        Clear();
        return false;
    }

#if _DEBUG
    for (uint32_t meshIndex = 0; meshIndex < m_Header.meshCount; ++meshIndex)
    {
        const Mesh& mesh = m_pMesh[meshIndex];

        ASSERT( mesh.attribsEnabled ==
            (attrib_mask_position | attrib_mask_texcoord0 | attrib_mask_normal | attrib_mask_tangent | attrib_mask_bitangent) );
        ASSERT(mesh.attrib[0].components == 3 && mesh.attrib[0].format == ModelH3D::attrib_format_float); // position
        ASSERT(mesh.attrib[1].components == 2 && mesh.attrib[1].format == ModelH3D::attrib_format_float); // texcoord0
        ASSERT(mesh.attrib[2].components == 3 && mesh.attrib[2].format == ModelH3D::attrib_format_float); // normal
        ASSERT(mesh.attrib[3].components == 3 && mesh.attrib[3].format == ModelH3D::attrib_format_float); // tangent
        ASSERT(mesh.attrib[4].components == 3 && mesh.attrib[4].format == ModelH3D::attrib_format_float); // bitangent

        ASSERT( mesh.attribsEnabledDepth ==
            (attrib_mask_position) );
        ASSERT(mesh.attrib[0].components == 3 && mesh.attrib[0].format == ModelH3D::attrib_format_float); // position
    }
#endif

    return true;
}

bool ModelH3D::SaveH3D(const wstring& filename) const
{
    std::ofstream file(filename, ios::out | ios::binary);
    if (!file)
        return false;

    if (!file.write((char*)&m_Header, sizeof(Header)))
        return false;

    if (m_Header.meshCount > 0 && !file.write((const char*)m_pMesh, sizeof(Mesh) * m_Header.meshCount))
        return false;

    if (m_Header.materialCount > 0 && !file.write((const char*)m_pMaterial, sizeof(Material) * m_Header.materialCount))
        return false;

    if (m_pVertexData != nullptr && m_Header.vertexDataByteSize > 0 &&
        !file.write((char*)m_pVertexData, m_Header.vertexDataByteSize))
        return false;

    if (m_pIndexData != nullptr && m_Header.indexDataByteSize > 0 &&
        !file.write((char*)m_pIndexData, m_Header.indexDataByteSize))
        return false;

    if (m_pVertexDataDepth != nullptr && m_Header.vertexDataByteSizeDepth > 0 &&
        !file.write((char*)m_pVertexDataDepth, m_Header.vertexDataByteSizeDepth))
        return false;

    if (m_pIndexDataDepth != nullptr && m_Header.indexDataByteSize > 0 &&
        !file.write((char*)m_pIndexDataDepth, m_Header.indexDataByteSize))
        return false;

    return true;
}
