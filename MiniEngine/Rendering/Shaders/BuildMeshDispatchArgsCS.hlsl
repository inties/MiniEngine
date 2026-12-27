cbuffer BuildConstants : register(b0) { uint segmentCount, dispatchBase; }
StructuredBuffer<uint> BinCounts : register(t0);
StructuredBuffer<uint2> Segments : register(t1);
RWStructuredBuffer<uint3> Args : register(u0);
RWStructuredBuffer<uint> CommandCounts : register(u1);

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
    uint i = dispatchBase + tid.x;
    if (i >= segmentCount)
        return;
    uint2 segment = Segments[i];
    uint count = BinCounts[segment.x];
    uint n = count > segment.y ? min(65535, count - segment.y) : 0;
    Args[i] = uint3(n, 1, 1);
    CommandCounts[i] = uint(n > 0);
}
