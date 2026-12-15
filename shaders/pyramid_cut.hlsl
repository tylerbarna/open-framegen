#include "common.hlsli"

Texture2D<float4> SrcColorTex : register(t0);
Texture2D<float>  SrcLumaTex  : register(t0);
Texture2D<float>  PrevCoarseTex : register(t0);
Texture2D<float>  CurrCoarseTex : register(t1);

RWTexture2D<float>     OutLumaTex : register(u0);
RWStructuredBuffer<uint> CutFlagOut : register(u0);

[numthreads(16, 16, 1)]
void CSLumaHalf(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    int2 base = int2(dtid.xy) * 2;
    float3 c00 = SrcColorTex.Load(int3(ClampCoord(base + int2(0, 0), src_level_size), 0)).rgb;
    float3 c10 = SrcColorTex.Load(int3(ClampCoord(base + int2(1, 0), src_level_size), 0)).rgb;
    float3 c01 = SrcColorTex.Load(int3(ClampCoord(base + int2(0, 1), src_level_size), 0)).rgb;
    float3 c11 = SrcColorTex.Load(int3(ClampCoord(base + int2(1, 1), src_level_size), 0)).rgb;

    float y = 0.25f * (Rec709Luma(c00) + Rec709Luma(c10) + Rec709Luma(c01) + Rec709Luma(c11));
    OutLumaTex[dtid.xy] = y;
}

[numthreads(16, 16, 1)]
void CSDownsample2x(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    int2 base = int2(dtid.xy) * 2;
    float y00 = SrcLumaTex.Load(int3(ClampCoord(base + int2(0, 0), src_level_size), 0));
    float y10 = SrcLumaTex.Load(int3(ClampCoord(base + int2(1, 0), src_level_size), 0));
    float y01 = SrcLumaTex.Load(int3(ClampCoord(base + int2(0, 1), src_level_size), 0));
    float y11 = SrcLumaTex.Load(int3(ClampCoord(base + int2(1, 1), src_level_size), 0));

    OutLumaTex[dtid.xy] = 0.25f * (y00 + y10 + y01 + y11);
}

groupshared float s_abs_sum[256];

[numthreads(256, 1, 1)]
void CSSceneCut(uint3 gtid : SV_GroupThreadID)
{
    uint w = max(src_level_size.x, 1u);
    uint h = max(src_level_size.y, 1u);
    uint total = w * h;

    float local_sum = 0.0f;
    for (uint idx = gtid.x; idx < total; idx += 256u)
    {
        uint2 p = uint2(idx % w, idx / w);
        float a = PrevCoarseTex.Load(int3(p, 0));
        float b = CurrCoarseTex.Load(int3(p, 0));
        local_sum += abs(a - b);
    }

    s_abs_sum[gtid.x] = local_sum;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid.x < stride)
            s_abs_sum[gtid.x] += s_abs_sum[gtid.x + stride];
        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid.x == 0u)
    {
        float mad = s_abs_sum[0] / float(total);
        CutFlagOut[0] = (mad > cut_mad_thresh) ? 1u : 0u;
    }
}
