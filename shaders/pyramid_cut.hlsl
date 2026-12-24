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
groupshared float s_signed_sum[256];
groupshared uint  s_big_jump;
groupshared uint  s_hist_prev[64];
groupshared uint  s_hist_curr[64];

[numthreads(256, 1, 1)]
void CSSceneCut(uint3 gtid : SV_GroupThreadID)
{
    uint w = max(src_level_size.x, 1u);
    uint h = max(src_level_size.y, 1u);
    uint total = w * h;

    if (gtid.x == 0u)
        s_big_jump = 0u;
    if (gtid.x < 64u)
    {
        s_hist_prev[gtid.x] = 0u;
        s_hist_curr[gtid.x] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    float local_sum = 0.0f;
    float local_signed = 0.0f;
    uint local_jumps = 0u;
    for (uint idx = gtid.x; idx < total; idx += 256u)
    {
        uint2 p = uint2(idx % w, idx / w);
        float a = PrevCoarseTex.Load(int3(p, 0));
        float b = CurrCoarseTex.Load(int3(p, 0));
        float signed_d = b - a;
        float abs_d = abs(signed_d);
        local_sum += abs_d;
        local_signed += signed_d;
        if (abs_d > 0.20f)
            ++local_jumps;

        uint bin_a = min(uint(saturate(a) * 63.99f), 63u);
        uint bin_b = min(uint(saturate(b) * 63.99f), 63u);
        InterlockedAdd(s_hist_prev[bin_a], 1u);
        InterlockedAdd(s_hist_curr[bin_b], 1u);
    }

    s_abs_sum[gtid.x] = local_sum;
    s_signed_sum[gtid.x] = local_signed;
    if (local_jumps > 0u)
        InterlockedAdd(s_big_jump, local_jumps);
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid.x < stride)
        {
            s_abs_sum[gtid.x] += s_abs_sum[gtid.x + stride];
            s_signed_sum[gtid.x] += s_signed_sum[gtid.x + stride];
        }
        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid.x == 0u)
    {
        float inv_total = 1.0f / float(total);
        float mad = s_abs_sum[0] * inv_total;
        float mean_shift = abs(s_signed_sum[0]) * inv_total;
        float big_jump_frac = float(s_big_jump) * inv_total;

        uint hist_abs = 0u;
        [unroll]
        for (uint b = 0u; b < 64u; ++b)
        {
            uint pa = s_hist_prev[b];
            uint pb = s_hist_curr[b];
            hist_abs += (pa > pb) ? (pa - pb) : (pb - pa);
        }
        float hist_l1 = float(hist_abs) / float(2u * total);

        bool mad_cut = (mad > cut_mad_thresh);
        bool hist_cut = (hist_l1 > cut_hist_thresh) && (mad > 0.12f);
        bool flash_cut = (mean_shift > 0.135f) && (mad > 0.16f);
        bool spread_cut = (big_jump_frac > 0.45f) && (mad > 0.16f);
        CutFlagOut[0] = (mad_cut || hist_cut || flash_cut || spread_cut) ? 1u : 0u;
    }
}
