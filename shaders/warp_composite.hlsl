#include "common.hlsli"

Texture2D<float4> PrevTex    : register(t0);
Texture2D<float4> CurrTex    : register(t1);
Texture2D<float2> FlowTex    : register(t2);
Texture2D<float4> OccTex     : register(t3);
Texture2D<float>  HudMaskTex : register(t4);
StructuredBuffer<uint> CutFlag : register(t5);

RWTexture2D<unorm float4> OutTex : register(u0);

// Texture-heavy paths below use [branch] and if/else on purpose: HLSL evaluates both sides of ?: and may
// flatten a plain if, which would pay for every path on every pixel.

// 5-tap Catmull-Rom bicubic sampling using bilinear hardware taps
float4 SampleCatmullRom5Tap(Texture2D<float4> tex, float2 pos_px, float2 inv_size)
{
    float2 tc = floor(pos_px - 0.5f) + 0.5f;
    float2 f = pos_px - tc;
    float2 f2 = f * f;
    float2 f3 = f2 * f;

    float2 w0 = f2 - 0.5f * (f3 + f);
    float2 w1 = 1.5f * f3 - 2.5f * f2 + 1.0f;
    float2 w3 = 0.5f * (f3 - f2);
    float2 w2 = 1.0f - w0 - w1 - w3;

    float2 w12 = w1 + w2;
    float2 tc12 = (tc + w2 / w12) * inv_size;
    float2 tc0 = (tc - 1.0f) * inv_size;
    float2 tc3 = (tc + 2.0f) * inv_size;

    float w_t = w12.x * w0.y;
    float w_l = w0.x  * w12.y;
    float w_c = w12.x * w12.y;
    float w_r = w3.x  * w12.y;
    float w_b = w12.x * w3.y;

    float4 result = tex.SampleLevel(LinearClamp, float2(tc12.x, tc0.y),  0.0f) * w_t
                  + tex.SampleLevel(LinearClamp, float2(tc0.x,  tc12.y), 0.0f) * w_l
                  + tex.SampleLevel(LinearClamp, float2(tc12.x, tc12.y), 0.0f) * w_c
                  + tex.SampleLevel(LinearClamp, float2(tc3.x,  tc12.y), 0.0f) * w_r
                  + tex.SampleLevel(LinearClamp, float2(tc12.x, tc3.y),  0.0f) * w_b;

    float norm = w_t + w_l + w_c + w_r + w_b;
    return saturate(result / max(norm, 1e-5f));
}

float EvalFlowCandErr(float2 pos, float2 v, float2 inv_full, float2 fsize)
{
    float2 p0 = pos - alpha * v;
    float2 p1 = pos + (1.0f - alpha) * v;
    bool oob0 = (p0.x < 0.5f || p0.y < 0.5f || p0.x > fsize.x - 0.5f || p0.y > fsize.y - 0.5f);
    bool oob1 = (p1.x < 0.5f || p1.y < 0.5f || p1.x > fsize.x - 0.5f || p1.y > fsize.y - 0.5f);
    static const float2 kCross[5] = {
        float2( 0.0f,  0.0f),
        float2( 1.5f,  0.0f), float2(-1.5f,  0.0f),
        float2( 0.0f,  1.5f), float2( 0.0f, -1.5f)
    };
    float err = 0.0f;
    [unroll]
    for (int i = 0; i < 5; ++i)
    {
        float3 p = PrevTex.SampleLevel(LinearClamp, (p0 + kCross[i]) * inv_full, 0.0f).rgb;
        float3 c = CurrTex.SampleLevel(LinearClamp, (p1 + kCross[i]) * inv_full, 0.0f).rgb;
        float3 d = abs(p - c);
        err += d.r + d.g + d.b;
    }
    float pen = (oob0 ? 0.15f : 0.0f) + (oob1 ? 0.15f : 0.0f);
    return err * 0.2f + pen;
}

bool SameCornerFlow(float2 a, float2 b)
{
    float2 d = a - b;
    return dot(d, d) < 0.0625f;
}

// Solid HUD takes the nearer frame; see-through HUD mixes both, since the scene shows through it.
float4 CompositeStationaryHud(float4 p_px, float4 c_px)
{
    float3 d = abs(p_px.rgb - c_px.rgb);
    float ui_diff = max(d.r, max(d.g, d.b));
    float4 ui_near = (alpha < 0.5f) ? p_px : c_px;
    float trans_t = saturate((ui_diff - hud_diff_thresh) / max(hud_diff_thresh * 1.5f, 0.01f));
    return lerp(ui_near, lerp(p_px, c_px, alpha), trans_t);
}

[numthreads(16, 16, 1)]
void CSWarpComposite(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    uint2 px = dtid.xy;

    if (CutFlag[0] != 0u || alpha >= 0.999f)
    {
        OutTex[px] = CurrTex.Load(int3(px, 0));
        return;
    }

    if (alpha <= 0.001f)
    {
        OutTex[px] = PrevTex.Load(int3(px, 0));
        return;
    }

    // Fast path for fully opaque static HUD pixels (skip flow & Catmull-Rom fetches)
    float hud = HudMaskTex.Load(int3(px, 0));
    if (hud >= 0.995f)
    {
        OutTex[px] = CompositeStationaryHud(PrevTex.Load(int3(px, 0)), CurrTex.Load(int3(px, 0)));
        return;
    }

    float2 fsize = float2(full_size);
    float2 inv_full = 1.0f / fsize;
    float2 pos = float2(px) + 0.5f;
    float2 uv = pos * inv_full;

    float4 occ = OccTex.SampleLevel(LinearClamp, uv, 0.0f);
    float2 conf = occ.xy;
    float flow_rel = occ.z;
    float coh_rel = occ.w;

    float2 v = FlowTex.SampleLevel(LinearClamp, uv, 0.0f);
    [branch]
    if (quality_mode < 2u && flow_rel > 0.60f && coh_rel > 0.60f)
    {
        // Fetch 2x2 neighboring flow vectors via 2 Gather ops instead of 4 Loads + GetDimensions
        float4 gx = FlowTex.GatherRed(LinearClamp, uv);
        float4 gy = FlowTex.GatherGreen(LinearClamp, uv);
        float2 v00 = float2(gx.w, gy.w);
        float2 v10 = float2(gx.z, gy.z);
        float2 v01 = float2(gx.x, gy.x);
        float2 v11 = float2(gx.y, gy.y);

        float2 d0 = v00 - v10;
        float2 d1 = v01 - v11;
        float2 d2 = v00 - v01;
        float2 d3 = v10 - v11;
        float spread_sq = max(max(dot(d0, d0), dot(d1, d1)), max(dot(d2, d2), dot(d3, d3)));
        [branch]
        if (spread_sq > 1.0f)
        {
            float best_err = EvalFlowCandErr(pos, v, inv_full, fsize) - 0.045f;
            // Candidate errors are never negative, so nothing can win once this is at or below zero.
            [branch]
            if (best_err > 0.0f)
            {
                float e00 = EvalFlowCandErr(pos, v00, inv_full, fsize);
                if (e00 < best_err) { best_err = e00; v = v00; }
                [branch]
                if (!SameCornerFlow(v10, v00))
                {
                    float e10 = EvalFlowCandErr(pos, v10, inv_full, fsize);
                    if (e10 < best_err) { best_err = e10; v = v10; }
                }
                [branch]
                if (!SameCornerFlow(v01, v00) && !SameCornerFlow(v01, v10))
                {
                    float e01 = EvalFlowCandErr(pos, v01, inv_full, fsize);
                    if (e01 < best_err) { best_err = e01; v = v01; }
                }
                [branch]
                if (!SameCornerFlow(v11, v00) && !SameCornerFlow(v11, v10) && !SameCornerFlow(v11, v01))
                {
                    float e11 = EvalFlowCandErr(pos, v11, inv_full, fsize);
                    if (e11 < best_err) { best_err = e11; v = v11; }
                }
            }
        }
    }

    float2 p0 = pos - alpha * v;
    float2 p1 = pos + (1.0f - alpha) * v;
    bool in0 = (p0.x >= 0.5f && p0.y >= 0.5f && p0.x <= fsize.x - 0.5f && p0.y <= fsize.y - 0.5f);
    bool in1 = (p1.x >= 0.5f && p1.y >= 0.5f && p1.x <= fsize.x - 0.5f && p1.y <= fsize.y - 0.5f);

    float4 warped;
    if (!in0 && !in1)
    {
        warped = lerp(PrevTex.Load(int3(px, 0)), CurrTex.Load(int3(px, 0)), alpha);
    }
    else
    {
        float4 c0 = float4(0.0f, 0.0f, 0.0f, 1.0f);
        float4 c1 = float4(0.0f, 0.0f, 0.0f, 1.0f);
        [branch]
        if (dot(v, v) < 0.0025f)
        {
            c0 = PrevTex.Load(int3(px, 0));
            c1 = CurrTex.Load(int3(px, 0));
        }
        else if (quality_mode >= 2u)
        {
            if (in0) c0 = PrevTex.SampleLevel(LinearClamp, p0 * inv_full, 0.0f);
            if (in1) c1 = CurrTex.SampleLevel(LinearClamp, p1 * inv_full, 0.0f);
        }
        else
        {
            if (in0)
            {
                [branch]
                if (conf.x <= 0.06f)
                    c0 = PrevTex.SampleLevel(LinearClamp, p0 * inv_full, 0.0f);
                else
                    c0 = SampleCatmullRom5Tap(PrevTex, p0, inv_full);
            }
            if (in1)
            {
                [branch]
                if (conf.y <= 0.06f)
                    c1 = CurrTex.SampleLevel(LinearClamp, p1 * inv_full, 0.0f);
                else
                    c1 = SampleCatmullRom5Tap(CurrTex, p1, inv_full);
            }
        }

        float w0 = in0 ? ((1.0f - alpha) * max(conf.x, 0.05f)) : 0.0f;
        float w1 = in1 ? (alpha * max(conf.y, 0.05f)) : 0.0f;

        // Do not drag HUD pixels into the scenery: prefer the frame whose sample is clear of the HUD.
        float clear0 = 1.0f - HudMaskTex.SampleLevel(LinearClamp, p0 * inv_full, 0.0f);
        float clear1 = 1.0f - HudMaskTex.SampleLevel(LinearClamp, p1 * inv_full, 0.0f);
        if (in0 && in1 && max(clear0, clear1) > 0.05f)
        {
            w0 *= max(clear0, 0.02f);
            w1 *= max(clear1, 0.02f);
        }

        float3 cd = abs(c0.rgb - c1.rgb);
        float max_cd = max(cd.r, max(cd.g, cd.b));
        float ambig = saturate((min(conf.x, conf.y) - 0.25f) / 0.50f);

        if (in0 && in1)
        {
            float mismatch = saturate((max_cd - 0.18f) / 0.30f);
            float g = mismatch * ambig;
            if (g > 0.01f && abs(w1 - w0) > 0.02f)
            {
                if (w1 > w0)
                    w0 *= (1.0f - 0.90f * g);
                else
                    w1 *= (1.0f - 0.90f * g);
            }
        }

        warped = (w0 * c0 + w1 * c1) / max(w0 + w1, 1e-5f);

        // Where no motion fits, warping tears the picture into fragments and a plain mix of both frames looks calmer.
        // Only where the two warped frames disagree: if they agree the motion was right, however messy its neighbours.
        float unreliable = 1.0f - saturate(lerp(1.0f, flow_rel, ambig) * coh_rel);
        float disagree = (in0 && in1) ? saturate((max_cd - 0.06f) / 0.12f) : 1.0f;
        float fade = unreliable * disagree;
        [branch]
        if (fade > 0.005f && in0 && in1)
        {
            // Next to moving objects the flags above are often wrong. If moving the frames made them agree much better
            // than leaving them in place, the motion does explain this pixel, and a plain mix would blend object and
            // background.
            float3 still_d = abs(PrevTex.Load(int3(px, 0)).rgb - CurrTex.Load(int3(px, 0)).rgb);
            float still = max(still_d.r, max(still_d.g, still_d.b));
            fade *= saturate((max_cd / max(still, 0.001f) - 0.40f) / 0.40f);
        }
        if (fade > 0.005f)
            warped = lerp(warped, lerp(PrevTex.Load(int3(px, 0)), CurrTex.Load(int3(px, 0)), alpha), fade);
    }

    if (hud > 0.001f)
    {
        float4 ui_src = CompositeStationaryHud(PrevTex.Load(int3(px, 0)), CurrTex.Load(int3(px, 0)));
        OutTex[px] = lerp(warped, ui_src, hud);
    }
    else
    {
        OutTex[px] = warped;
    }
}
