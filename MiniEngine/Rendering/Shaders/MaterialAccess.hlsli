#ifndef MINIENGINE_MATERIAL_ACCESS_HLSLI
#define MINIENGINE_MATERIAL_ACCESS_HLSLI

#include "SceneData.hlsli"

StructuredBuffer<GpuMaterial> Materials : register(t3, space2);

GpuMaterial LoadMaterial(uint index)
{
    return Materials[index];
}

#ifdef GPU_DRIVEN
Texture2D<float4> Textures[] : register(t0, space1);
SamplerState Samplers[] : register(s0, space1);

float4 SampleMaterialSlot(GpuMaterial material, uint slot, float2 uv)
{
    return Textures[NonUniformResourceIndex(material.textureBase + slot)].Sample(
        Samplers[NonUniformResourceIndex(material.samplerBase + slot)], uv);
}

float4 SampleBaseColor(GpuMaterial m, float2 uv) { return SampleMaterialSlot(m, 0, uv); }
float2 SampleMetallicRoughness(GpuMaterial m, float2 uv) { return SampleMaterialSlot(m, 1, uv).bg; }
float SampleOcclusion(GpuMaterial m, float2 uv) { return SampleMaterialSlot(m, 2, uv).r; }
float3 SampleEmissive(GpuMaterial m, float2 uv) { return SampleMaterialSlot(m, 3, uv).rgb; }
float3 SampleNormal(GpuMaterial m, float2 uv) { return SampleMaterialSlot(m, 4, uv).rgb; }
#else
Texture2D<float4> BaseColorTexture : register(t0);
Texture2D<float3> MetallicRoughnessTexture : register(t1);
Texture2D<float> OcclusionTexture : register(t2);
Texture2D<float3> EmissiveTexture : register(t3);
Texture2D<float3> NormalTexture : register(t4);

SamplerState BaseColorSampler : register(s0);
SamplerState MetallicRoughnessSampler : register(s1);
SamplerState OcclusionSampler : register(s2);
SamplerState EmissiveSampler : register(s3);
SamplerState NormalSampler : register(s4);

float4 SampleBaseColor(GpuMaterial m, float2 uv) { return BaseColorTexture.Sample(BaseColorSampler, uv); }
float2 SampleMetallicRoughness(GpuMaterial m, float2 uv) { return MetallicRoughnessTexture.Sample(MetallicRoughnessSampler, uv).bg; }
float SampleOcclusion(GpuMaterial m, float2 uv) { return OcclusionTexture.Sample(OcclusionSampler, uv); }
float3 SampleEmissive(GpuMaterial m, float2 uv) { return EmissiveTexture.Sample(EmissiveSampler, uv); }
float3 SampleNormal(GpuMaterial m, float2 uv) { return NormalTexture.Sample(NormalSampler, uv); }
#endif

#endif
