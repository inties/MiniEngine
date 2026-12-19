#ifndef MINIENGINE_OBJECT_ACCESS_HLSLI
#define MINIENGINE_OBJECT_ACCESS_HLSLI

#include "SceneData.hlsli"

struct ObjectIndices
{
    uint transformIndex;
    uint materialIndex;
};

StructuredBuffer<TransformData> Transforms : register(t1, space2);

#ifdef GPU_DRIVEN
#include "GpuScene.hlsli"

cbuffer DrawConstants : register(b0)
{
    uint visibleBase;
};

StructuredBuffer<GpuObject> Objects : register(t0, space2);
StructuredBuffer<uint> VisibleIDs : register(t2, space2);
#endif

ObjectIndices LoadObject(uint instanceID)
{
    ObjectIndices indices;
#ifdef GPU_DRIVEN
    GpuObject drawObject = Objects[VisibleIDs[visibleBase + instanceID]];
    indices.transformIndex = drawObject.transformIndex;
    indices.materialIndex = drawObject.materialIndex;
#else
    indices.transformIndex = 0;
    indices.materialIndex = 0;
#endif
    return indices;
}

TransformData LoadTransform(uint index)
{
    return Transforms[index];
}

#endif
