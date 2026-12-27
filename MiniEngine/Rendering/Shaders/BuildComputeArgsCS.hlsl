cbuffer BuildConstants : register(b0) { uint segmentCount, dispatchBase; }
StructuredBuffer<uint> Count : register(t0);
RWStructuredBuffer<uint3> Args : register(u0);
RWStructuredBuffer<uint> CommandCounts : register(u1);

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint i = dispatchBase + tid.x;
    if (i >= segmentCount)
        return;
    uint limit = 65535 * 64;
    uint offset = i * limit;
    uint n = Count[0] > offset ? min(Count[0] - offset, limit) : 0;
    Args[i] = uint3((n + 63) / 64, 1, 1);
    CommandCounts[i] = uint(n > 0);
}
