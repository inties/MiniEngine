cbuffer CullConstants : register(b0)
{
    uint objectCount;
    uint dispatchBase;
    uint forceAll;
    uint passIndex;
    float4 viewCol0;
    float4 viewCol1;
    float4 viewCol2;
    float4 viewCol3;
    float4 frustumPlanes[6];
};
