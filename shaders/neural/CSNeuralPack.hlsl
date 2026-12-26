#include "neural_common.hlsli"

// The network's view of a frame: 1/4 size, with each 2x2 block of pixels side by side in 12 channels at 1/8 size.
Texture2D<float4> Frame : register(t0);
RWTexture2DArray<float4> Out : register(u0);

float3 Quarter(uint2 q, float2 inv_full)
{
    float2 corner = float2(q * 4u);
    float3 sum = 0.0f;
    [unroll]
    for (uint i = 0u; i < 4u; ++i)
        sum += Frame.SampleLevel(LinearClamp, (corner + float2(1u + 2u * (i & 1u), 1u + 2u * (i >> 1u))) * inv_full, 0.0f).rgb;
    return sum * 0.25f - 0.45f;
}

[numthreads(8, 8, 1)]
void CSNeuralPack(uint3 id : SV_DispatchThreadID)
{
    uint2 px = id.xy;
    if (any(px >= level_size)) return;
    uint2 full;
    Frame.GetDimensions(full.x, full.y);
    float2 inv_full = 1.0f / float2(full);
    float3 a = Quarter(px * 2u, inv_full);
    float3 b = Quarter(px * 2u + uint2(1u, 0u), inv_full);
    float3 c = Quarter(px * 2u + uint2(0u, 1u), inv_full);
    float3 d = Quarter(px * 2u + uint2(1u, 1u), inv_full);
    Out[uint3(px, 0)] = float4(a, b.x);
    Out[uint3(px, 1)] = float4(b.yz, c.xy);
    Out[uint3(px, 2)] = float4(c.z, d);
}
