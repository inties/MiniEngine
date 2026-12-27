float3 ViewDirection(float3 v)
{
    return viewCol0.xyz * v.x + viewCol1.xyz * v.y + viewCol2.xyz * v.z;
}

bool IntersectsMeshletSphere(float4 sphere, TransformData t)
{
    float3 x = ViewDirection(t.world[0].xyz);
    float3 y = ViewDirection(t.world[1].xyz);
    float3 z = ViewDirection(t.world[2].xyz);
    float3 center = x * sphere.x + y * sphere.y + z * sphere.z + ViewDirection(t.world[3].xyz) + viewCol3.xyz;
    float scale2 = max(dot(x, x), max(dot(y, y), dot(z, z)));
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        float3 n = frustumPlanes[i].xyz;
        float d = frustumPlanes[i].w;
        float3 support = float3(dot(n, x), dot(n, y), dot(n, z));
        float radius = sphere.w * sqrt(max(scale2, dot(support, support)));
        float projection = dot(n, center);
        float epsilon = 1e-5 * max(max(1, abs(projection)), max(abs(d), radius));
        if (projection + d + radius < -epsilon)
            return false;
    }
    return true;
}
