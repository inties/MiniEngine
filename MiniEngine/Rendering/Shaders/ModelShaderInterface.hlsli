#ifndef MINIENGINE_MODEL_SHADER_INTERFACE_HLSLI
#define MINIENGINE_MODEL_SHADER_INTERFACE_HLSLI

cbuffer GlobalConstants : register(b1)
{
    float4x4 ViewProjMatrix;
    float4x4 SunShadowMatrix;
    float3 ViewerPos;
    float3 SunDirection;
    float3 SunIntensity;
    float _pad;
    float IBLRange;
    float IBLBias;
    uint PointLightCount;
    uint UseLightGrid;
    uint TileCountX;
    uint TileDim;
    uint TileCountY;
    uint SliceCount;
    float NearZ;
    float InvLogStep;
}

struct ColorVaryings
{
    float4 position : SV_POSITION;
    float3 normal : NORMAL;
#ifndef NO_TANGENT_FRAME
    float4 tangent : TANGENT;
#endif
    float2 uv0 : TEXCOORD0;
#ifndef NO_SECOND_UV
    float2 uv1 : TEXCOORD1;
#endif
    float3 worldPos : TEXCOORD2;
    float3 sunShadowCoord : TEXCOORD3;
    nointerpolation uint materialID : TEXCOORD4;
};

#endif
