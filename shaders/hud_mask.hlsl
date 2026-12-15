#include "common.hlsli"

Texture2D<float4> FPrev2Tex  : register(t0);
Texture2D<float4> FPrev1Tex  : register(t1);
Texture2D<float4> FCurrTex   : register(t2);
Texture2D<float2> FlowQtrTex : register(t3);

Texture2D<float>  HudSeedTex : register(t3);

RWTexture2D<unorm float> OutHudMask : register(u0);

float MaxChannelDiff(float3 a, float3 b)
{
    float3 d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}

bool IsTemporallyStatic(int2 p)
{
    int2 cp = ClampCoord(p, full_size);
    float3 c0 = FPrev2Tex.Load(int3(cp, 0)).rgb;
    float3 c1 = FPrev1Tex.Load(int3(cp, 0)).rgb;
    float3 c2 = FCurrTex.Load(int3(cp, 0)).rgb;
    return (MaxChannelDiff(c2, c1) < hud_diff_thresh) && (MaxChannelDiff(c1, c0) < hud_diff_thresh);
}

[numthreads(16, 16, 1)]
void CSHudMask(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    int2 px = int2(dtid.xy);
    if (!IsTemporallyStatic(px))
    {
        OutHudMask[dtid.xy] = 0.0f;
        return;
    }

    // 3x3 Sobel + 1px ridge contrast on FCurr luma (Sobel alone is blind on 1px lines)
    float yc  = Rec709Luma(FCurrTex.Load(int3(px, 0)).rgb);
    float y00 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2(-1, -1), full_size), 0)).rgb);
    float y10 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 0, -1), full_size), 0)).rgb);
    float y20 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 1, -1), full_size), 0)).rgb);
    float y01 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2(-1,  0), full_size), 0)).rgb);
    float y21 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 1,  0), full_size), 0)).rgb);
    float y02 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2(-1,  1), full_size), 0)).rgb);
    float y12 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 0,  1), full_size), 0)).rgb);
    float y22 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 1,  1), full_size), 0)).rgb);

    float gx = (-y00 + y20) + 2.0f * (-y01 + y21) + (-y02 + y22);
    float gy = (-y00 - 2.0f * y10 - y20) + (y02 + 2.0f * y12 + y22);
    float sobel = 0.25f * sqrt(gx * gx + gy * gy);
    float ridge = max(
        max(max(abs(yc - y10), abs(yc - y12)), max(abs(yc - y01), abs(yc - y21))),
        max(max(abs(yc - y00), abs(yc - y20)), max(abs(yc - y02), abs(yc - y22)))
    );
    float edge = max(sobel, ridge);

    if (edge < hud_edge_thresh)
    {
        OutHudMask[dtid.xy] = 0.0f;
        return;
    }

    // Sample outer neighborhood ring in flow field to verify moving background nearby
    float2 inv_full = 1.0f / float2(full_size);
    float2 uv = (float2(px) + 0.5f) * inv_full;
    static const float2 ring[8] = {
        float2( 16.0f,   0.0f), float2(-16.0f,   0.0f),
        float2(  0.0f,  16.0f), float2(  0.0f, -16.0f),
        float2( 12.0f,  12.0f), float2(-12.0f,  12.0f),
        float2( 12.0f, -12.0f), float2(-12.0f, -12.0f)
    };

    float max_bg_motion = 0.0f;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 v = FlowQtrTex.SampleLevel(LinearClamp, uv + ring[i] * inv_full, 0.0f);
        max_bg_motion = max(max_bg_motion, length(v));
    }

    OutHudMask[dtid.xy] = (max_bg_motion > 0.75f) ? 1.0f : 0.0f;
}

[numthreads(16, 16, 1)]
void CSHudDilate(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    int2 px = int2(dtid.xy);
    if (!IsTemporallyStatic(px))
    {
        OutHudMask[dtid.xy] = 0.0f;
        return;
    }

    if (HudSeedTex.Load(int3(px, 0)) > 0.5f)
    {
        OutHudMask[dtid.xy] = 1.0f;
        return;
    }

    int radius = (quality_mode >= 2u) ? 2 : 3;
    float best = 0.0f;
    for (int oy = -radius; oy <= radius; ++oy)
    {
        for (int ox = -radius; ox <= radius; ++ox)
        {
            int2 p = ClampCoord(px + int2(ox, oy), full_size);
            float s = HudSeedTex.Load(int3(p, 0));
            if (s > 0.5f)
            {
                float dist = sqrt(float(ox * ox + oy * oy));
                float w = (dist <= 2.25f) ? 1.0f : saturate(1.0f - (dist - 2.25f) / 1.75f);
                best = max(best, w);
            }
        }
    }

    OutHudMask[dtid.xy] = best;
}
