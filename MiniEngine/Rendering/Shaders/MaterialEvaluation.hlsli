#ifndef MINIENGINE_MATERIAL_EVALUATION_HLSLI
#define MINIENGINE_MATERIAL_EVALUATION_HLSLI

#include "MaterialAccess.hlsli"

float2 SelectUV(uint flags, uint slot, float2 uv0, float2 uv1)
{
    return lerp(uv0, uv1, (flags >> slot) & 1);
}

void AlphaTest(GpuMaterial material, float2 uv)
{
    if (SampleBaseColor(material, uv).a < f16tof32(material.flags >> 16))
        discard;
}

struct MaterialSample
{
    float4 baseColor;
    float2 metallicRoughness;
    float occlusion;
    float3 emissive;
    float3 normal;
};

MaterialSample EvaluateMaterial(GpuMaterial material, float2 uv0, float2 uv1, float3 normal, float4 tangent)
{
    const uint flags = material.flags;
    MaterialSample surfaceSample;
    surfaceSample.baseColor = material.baseColorFactor * SampleBaseColor(material, SelectUV(flags, 0, uv0, uv1));
    surfaceSample.metallicRoughness = material.metallicRoughnessFactor *
        SampleMetallicRoughness(material, SelectUV(flags, 1, uv0, uv1));
    surfaceSample.occlusion = SampleOcclusion(material, SelectUV(flags, 2, uv0, uv1));
    surfaceSample.emissive = material.emissiveFactor * SampleEmissive(material, SelectUV(flags, 3, uv0, uv1));
    surfaceSample.normal = normalize(normal);

#ifndef NO_TANGENT_FRAME
    const float3 tangentDirection = normalize(tangent.xyz);
    const float3 bitangent = normalize(cross(surfaceSample.normal, tangentDirection)) * tangent.w;
    const float3x3 frame = float3x3(tangentDirection, bitangent, surfaceSample.normal);
    const float3 mappedNormal = SampleNormal(material, SelectUV(flags, 4, uv0, uv1)) * 2.0 - 1.0;
    const float3 scaledNormal = normalize(mappedNormal * float3(material.normalTextureScale, material.normalTextureScale, 1));
    surfaceSample.normal = mul(scaledNormal, frame);
#endif
    return surfaceSample;
}

#endif
