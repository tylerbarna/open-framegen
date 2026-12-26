#include "common.hlsli"

Texture2D<float4> PrevTex    : register(t0);
Texture2D<float4> CurrTex    : register(t1);
Texture2D<float2> FlowTex    : register(t2);
Texture2D<float4> OccTex     : register(t3);
Texture2D<float>  HudMaskTex : register(t4);
StructuredBuffer<uint> CutFlag : register(t5);
StructuredBuffer<uint> FrameScore : register(t7);  // [0] = 1: repeat the last frame
Texture2D<float4> RegionTex  : register(t6);  // xy / w = motion around a failing area, z = 1 where its own motion is noise, w = trust in xy

Texture2DArray<float4> NeuralTex : register(t8);    // CSNeuralComposite only, see gpu/neural_flow.h

Texture2D<float2> DoubtTex : register(t9);          // CSNeuralComposite only, from CSNeuralDoubt

RWTexture2D<unorm float4> OutTex : register(u0);
RWTexture2D<float2> OutDoubt : register(u1);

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
    static const float2 kCross[3] = {
        float2( 0.0f, -1.25f),
        float2( 1.25f, 0.75f), float2(-1.25f, 0.75f)
    };
    float err = 0.0f;
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        float3 p = PrevTex.SampleLevel(LinearClamp, (p0 + kCross[i]) * inv_full, 0.0f).rgb;
        float3 c = CurrTex.SampleLevel(LinearClamp, (p1 + kCross[i]) * inv_full, 0.0f).rgb;
        float3 d = abs(p - c);
        err += d.r + d.g + d.b;
    }
    float pen = (oob0 ? 0.15f : 0.0f) + (oob1 ? 0.15f : 0.0f);
    return err / 3.0f + pen;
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

// True where HUD edges surround this pixel: the mask is found in at least three of four directions.
bool IsInsideHud(int2 px)
{
    static const int kSteps[7] = { 3, 5, 8, 12, 17, 23, 30 };
    static const int2 kDirs[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
    uint4 found = uint4(0u, 0u, 0u, 0u);
    [loop]
    for (int s = 0; s < 7; ++s)
    {
        [unroll]
        for (int d = 0; d < 4; ++d)
        {
            if (HudMaskTex.Load(int3(ClampCoord(px + kDirs[d] * kSteps[s], full_size), 0)) > 0.5f)
                found[d] = 1u;
        }
    }
    return found.x + found.y + found.z + found.w >= 3u;
}

// 0 where a sample would come from a HUD element, else 1: the pixel does not change between the frames, and a HUD edge lies
// up to 16 px above or below. One edge has to do, because the mask often misses the other edge of a bar.
float OutsideStillHud(float2 p, float2 inv_full)
{
    float3 d = abs(PrevTex.SampleLevel(LinearClamp, p * inv_full, 0.0f).rgb - CurrTex.SampleLevel(LinearClamp, p * inv_full, 0.0f).rgb);
    float edge = 0.0f;
    [unroll]
    for (int s = 0; s < 4; ++s)
    {
        float2 step = float2(0.0f, 2.0f + 4.0f * float(s));
        edge = max(edge, HudMaskTex.SampleLevel(LinearClamp, (p - step) * inv_full, 0.0f));
        edge = max(edge, HudMaskTex.SampleLevel(LinearClamp, (p + step) * inv_full, 0.0f));
    }
    return (edge > 0.2f && max(d.r, max(d.g, d.b)) < 0.03f) ? 0.0f : 1.0f;
}

// Writes a generated pixel, with the HUD on top.
void WriteWithHud(uint2 px, float4 warped, float hud)
{
    // The mask covers HUD edges. The inside of a larger icon stands still too, but the scenery moving behind it would be
    // drawn over it. Keep a pixel that changed far less than the warp wants to change it, if HUD surrounds it. Without
    // that last condition, open sky would hide whatever crosses it between the two frames.
    float3 here = PrevTex.Load(int3(px, 0)).rgb;
    float3 hd = abs(CurrTex.Load(int3(px, 0)).rgb - here);
    float3 wd = abs(warped.rgb - here);
    float wanted = max(wd.r, max(wd.g, wd.b));
    float keep = 1.0f - saturate((max(hd.r, max(hd.g, hd.b)) / max(wanted, 0.01f) - 0.15f) / 0.20f);
    [branch]
    if (keep > hud && wanted > 0.08f)
        hud = IsInsideHud(int2(px)) ? keep : hud;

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

// Group size must match kWarpGroup in frame_interpolator.cpp.
[numthreads(8, 8, 1)]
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

    if (alpha <= 0.001f || FrameScore[0] != 0u)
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
    float4 region = RegionTex.SampleLevel(LinearClamp, uv, 0.0f);
    float region_bad = region.z;
    bool mix_only = region_bad > 0.99f;

    float2 v = FlowTex.SampleLevel(LinearClamp, uv, 0.0f);
    [branch]
    if (quality_mode < 2u && !mix_only && flow_rel > 0.60f && coh_rel > 0.60f)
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
                // An edge has one motion on each side: try the two corners that differ most.
                float2 far = v10;
                float2 dd = v10 - v00;
                float far_sq = dot(dd, dd);
                dd = v01 - v00;
                if (dot(dd, dd) > far_sq) { far_sq = dot(dd, dd); far = v01; }
                dd = v11 - v00;
                if (dot(dd, dd) > far_sq) { far_sq = dot(dd, dd); far = v11; }
                float e_near = EvalFlowCandErr(pos, v00, inv_full, fsize);
                float e_far = EvalFlowCandErr(pos, far, inv_full, fsize);
                if (e_near < best_err) { best_err = e_near; v = v00; }
                if (e_far < best_err) { best_err = e_far; v = far; }
            }
        }
    }

    float2 p0 = pos - alpha * v;
    float2 p1 = pos + (1.0f - alpha) * v;
    bool in0 = (p0.x >= 0.5f && p0.y >= 0.5f && p0.x <= fsize.x - 0.5f && p0.y <= fsize.y - 0.5f);
    bool in1 = (p1.x >= 0.5f && p1.y >= 0.5f && p1.x <= fsize.x - 0.5f && p1.y <= fsize.y - 0.5f);

    // What a failing area shows: both frames mixed, moved along with its surroundings where that lines them up better.
    float4 calm = 0.0f;
    [branch]
    if (region_bad > 0.005f)
    {
        calm = lerp(PrevTex.Load(int3(px, 0)), CurrTex.Load(int3(px, 0)), alpha);
        [branch]
        if (region.w > 0.005f)
        {
            float2 rv = region.xy / region.w;
            float2 r0 = pos - alpha * rv;
            float2 r1 = pos + (1.0f - alpha) * rv;
            float rw0 = (all(r0 >= 0.0f) && all(r0 <= fsize)) ? (1.0f - alpha) : 0.0f;
            float rw1 = (all(r1 >= 0.0f) && all(r1 <= fsize)) ? alpha : 0.0f;
            // Keep HUD pixels out of the scenery.
            float offered = rw0 + rw1;
            rw0 *= 1.0f - HudMaskTex.SampleLevel(LinearClamp, r0 * inv_full, 0.0f);
            rw1 *= 1.0f - HudMaskTex.SampleLevel(LinearClamp, r1 * inv_full, 0.0f);
            float4 m0 = PrevTex.SampleLevel(LinearClamp, r0 * inv_full, 0.0f);
            float4 m1 = CurrTex.SampleLevel(LinearClamp, r1 * inv_full, 0.0f);
            // The mask covers HUD edges only, so the solid inside of an icon would leave a ghost beside it.
            float3 md = abs(m0.rgb - m1.rgb);
            [branch]
            if (max(md.r, max(md.g, md.b)) > 0.06f)
            {
                rw0 *= OutsideStillHud(r0, inv_full);
                rw1 *= OutsideStillHud(r1, inv_full);
            }
            float4 moved = (rw0 * m0 + rw1 * m1) / max(rw0 + rw1, 1e-5f);
            // The less of the two samples is left, the less there is to move: go back to the plain mix.
            float usable = saturate(1.5f * (rw0 + rw1) / max(offered, 1e-5f) - 0.5f);
            // A pixel that did not change at all is HUD the mask missed, or flat: leave it where it is.
            float3 pd = abs(PrevTex.Load(int3(px, 0)).rgb - CurrTex.Load(int3(px, 0)).rgb);
            float changed = saturate((max(pd.r, max(pd.g, pd.b)) - 0.02f) / 0.04f);
            calm = lerp(calm, moved, region.w * changed * usable);
        }
    }

    float4 warped;
    [branch]
    if (mix_only)
    {
        warped = calm;
    }
    else if (!in0 && !in1)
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
        // Near the screen edge only one sample is left, with nothing to compare it with. Look for solid HUD there as well.
        [branch]
        if (in0 != in1 && dot(v, v) > 1.0f)
        {
            float outside = OutsideStillHud(in0 ? p0 : p1, inv_full);
            clear0 *= outside;
            clear1 *= outside;
        }
        // Nothing but HUD to show: then a plain mix of both frames is better.
        float hud_only = 1.0f - max(in0 ? clear0 : 0.0f, in1 ? clear1 : 0.0f);
        hud_only = saturate((hud_only - 0.3f) / 0.5f) * saturate(dot(v, v) * 0.25f);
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
        if (hud_only > 0.005f)
            warped = lerp(warped, lerp(PrevTex.Load(int3(px, 0)), CurrTex.Load(int3(px, 0)), alpha), hud_only);
        warped = lerp(warped, calm, region_bad);
    }

    WriteWithHud(px, warped, hud);
}

// Where a position of the frame lies in the network's texture. That one is up to one 1/4-size pixel larger than the frame.
float2 NeuralUv(float2 pos)
{
    uint w, h, slices;
    NeuralTex.GetDimensions(w, h, slices);
    return pos * 0.25f / float2(w, h);
}

// Where to look in the frame before (xy) and after (zw), in pixels. The network was trained on moments from 1/3 to 2/3 and is
// only asked about those (FrameInterpolator::render_phase). Closer to a real frame its motion is shortened in proportion,
// so that the picture turns into that frame.
float4 NeuralOffset(float2 pos)
{
    float asked = clamp(alpha, 1.0f / 3.0f, 2.0f / 3.0f);
    float2 shorten = float2(alpha / asked, (1.0f - alpha) / (1.0f - asked));
    return NeuralTex.SampleLevel(LinearClamp, float3(NeuralUv(pos), 0.0f), 0.0f) * 4.0f * shorten.xxyy;
}

// The network's share of the frame before at a pixel.
float ShareBefore(float mix)
{
    return 1.0f / (1.0f + exp(-mix) * alpha / (1.0f - alpha));
}

// How badly the two frames disagree after the network has moved them, per 16x16 px. Judged over an area, because a decision
// per pixel would punch holes into objects. Pixels that it takes from one frame only are hidden in the other: no doubt there.
// y = 1: the hardware's motion fits far better. The network has lost its way, for example between lines of text.
[numthreads(8, 8, 1)]
void CSNeuralDoubt(uint3 dtid : SV_DispatchThreadID)
{
    if (any(dtid.xy >= dst_level_size))
        return;
    float2 inv_full = 1.0f / float2(full_size);
    float sum = 0.0f, sum_hw = 0.0f;
    [loop]
    for (uint i = 0u; i < 16u; ++i)
    {
        float2 pos = float2(dtid.xy * 16u) + float2(i & 3u, i >> 2u) * 4.0f + 2.0f;
        float4 offset = NeuralOffset(pos);
        float w0 = ShareBefore(NeuralTex.SampleLevel(LinearClamp, float3(NeuralUv(pos), 1.0f), 0.0f).x);
        float3 d = abs(PrevTex.SampleLevel(LinearClamp, (pos + offset.xy) * inv_full, 0.0f).rgb
                     - CurrTex.SampleLevel(LinearClamp, (pos + offset.zw) * inv_full, 0.0f).rgb);
        sum += max(d.r, max(d.g, d.b)) * 4.0f * w0 * (1.0f - w0);
        float2 v = FlowTex.SampleLevel(LinearClamp, pos * inv_full, 0.0f);
        d = abs(PrevTex.SampleLevel(LinearClamp, (pos - alpha * v) * inv_full, 0.0f).rgb
              - CurrTex.SampleLevel(LinearClamp, (pos + (1.0f - alpha) * v) * inv_full, 0.0f).rgb);
        sum_hw += max(d.r, max(d.g, d.b));
    }
    OutDoubt[dtid.xy] = float2(sum / 16.0f, saturate((sum - 2.0f * sum_hw) / 1.28f));
}

// The same with the motion of the small network (tools/neural) instead of the hardware's. It has its own place to look in
// each frame, and its own share of each.
[numthreads(8, 8, 1)]
void CSNeuralComposite(uint3 dtid : SV_DispatchThreadID)
{
    uint2 px = dtid.xy;
    if (any(px >= full_size))
        return;

    if (CutFlag[0] != 0u || FrameScore[0] != 0u)
    {
        OutTex[px] = (CutFlag[0] != 0u) ? CurrTex.Load(int3(px, 0)) : PrevTex.Load(int3(px, 0));
        return;
    }

    float hud = HudMaskTex.Load(int3(px, 0));
    float4 here0 = PrevTex.Load(int3(px, 0));
    float4 here1 = CurrTex.Load(int3(px, 0));
    if (hud >= 0.995f)
    {
        OutTex[px] = CompositeStationaryHud(here0, here1);
        return;
    }

    float2 fsize = float2(full_size);
    float2 inv_full = 1.0f / fsize;
    float2 pos = float2(px) + 0.5f;
    float2 uv = pos * inv_full;
    float4 offset = NeuralOffset(pos);
    float share = NeuralTex.SampleLevel(LinearClamp, float3(NeuralUv(pos), 1.0f), 0.0f).x;
    float2 judged = DoubtTex.SampleLevel(LinearClamp, uv, 0.0f);
    float noise = RegionTex.SampleLevel(LinearClamp, uv, 0.0f).z;
    // Where the hardware's motion is noise, it often fits only the scenery behind a fast object, so the network decides.
    [branch]
    if (noise < 0.5f && judged.y > 0.25f)
    {
        float2 v = FlowTex.SampleLevel(LinearClamp, uv, 0.0f);
        offset = float4(-alpha * v, (1.0f - alpha) * v);
        share = 0.0f;
    }
    float2 p0 = pos + offset.xy;
    float2 p1 = pos + offset.zw;

    float w0 = ShareBefore(share);
    float w1 = 1.0f - w0;
    float4 c0 = SampleCatmullRom5Tap(PrevTex, p0, inv_full);
    float4 c1 = SampleCatmullRom5Tap(CurrTex, p1, inv_full);

    // Do not drag HUD pixels into the scenery: prefer the frame whose sample is clear of the HUD.
    float clear0 = 1.0f - HudMaskTex.SampleLevel(LinearClamp, p0 * inv_full, 0.0f);
    float clear1 = 1.0f - HudMaskTex.SampleLevel(LinearClamp, p1 * inv_full, 0.0f);
    float moves = saturate(dot(offset, offset) * 0.25f);
    float hud_only = saturate((0.7f - max(clear0, clear1)) / 0.5f) * moves;
    w0 *= max(clear0, 0.02f);
    w1 *= max(clear1, 0.02f);
    float4 warped = (w0 * c0 + w1 * c1) / max(w0 + w1, 1e-5f);

    // Where the hardware's motion is noise and the network has not found anything that fits either, a plain mix of both
    // frames looks calmer than fragments.
    float doubt = saturate((judged.x - 0.12f) / 0.12f);
    warped = lerp(warped, lerp(here0, here1, alpha), max(hud_only, noise * doubt));
    WriteWithHud(px, warped, hud);
}
