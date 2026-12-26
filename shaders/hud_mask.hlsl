#include "common.hlsli"

Texture2D<float4> FPrev2Tex  : register(t0);
Texture2D<float4> FPrev1Tex  : register(t1);
Texture2D<float4> FCurrTex   : register(t2);
Texture2D<float2> FlowQtrTex : register(t3);

Texture2D<float>  HudSeedTex : register(t3);

RWTexture2D<unorm float> OutHudMask : register(u0);
RWTexture2D<uint>        EdgeMemory : register(u1);

float MaxChannelDiff(float3 a, float3 b)
{
    float3 d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}

bool IsTemporallyStatic(int2 p, out float3 out_c2)
{
    int2 cp = ClampCoord(p, full_size);
    float3 c0 = FPrev2Tex.Load(int3(cp, 0)).rgb;
    float3 c1 = FPrev1Tex.Load(int3(cp, 0)).rgb;
    float3 c2 = FCurrTex.Load(int3(cp, 0)).rgb;
    out_c2 = c2;
    return (MaxChannelDiff(c2, c1) < hud_diff_thresh) && (MaxChannelDiff(c1, c0) < hud_diff_thresh);
}

float AxialRidge4(Texture2D<float4> tex, int2 px)
{
    float yc = Rec709Luma(tex.Load(int3(px, 0)).rgb);
    float yl = Rec709Luma(tex.Load(int3(ClampCoord(px + int2(-1,  0), full_size), 0)).rgb);
    float yr = Rec709Luma(tex.Load(int3(ClampCoord(px + int2( 1,  0), full_size), 0)).rgb);
    float yu = Rec709Luma(tex.Load(int3(ClampCoord(px + int2( 0, -1), full_size), 0)).rgb);
    float yd = Rec709Luma(tex.Load(int3(ClampCoord(px + int2( 0,  1), full_size), 0)).rgb);
    return max(max(abs(yc - yl), abs(yc - yr)), max(abs(yc - yu), abs(yc - yd)));
}

float2 LumaGrad(Texture2D<float4> tex, int2 px)
{
    float yl = Rec709Luma(tex.Load(int3(ClampCoord(px + int2(-1,  0), full_size), 0)).rgb);
    float yr = Rec709Luma(tex.Load(int3(ClampCoord(px + int2( 1,  0), full_size), 0)).rgb);
    float yu = Rec709Luma(tex.Load(int3(ClampCoord(px + int2( 0, -1), full_size), 0)).rgb);
    float yd = Rec709Luma(tex.Load(int3(ClampCoord(px + int2( 0,  1), full_size), 0)).rgb);
    return float2(yr - yl, yd - yu);
}

static const float kSeeThroughTolerance = 0.35f;  // of the edge's own strength
static const float kSeeThroughMinMotion = 2.0f;   // px; slow scenery edges can look fixed

// See-through HUD (outlines, labels, round buttons) changes colour with the scene behind it, but its edges keep their
// place, direction and strength. Moving scenery does not do that for three frames in a row.
bool IsSeeThroughHudEdge(int2 px)
{
    float2 g2 = LumaGrad(FCurrTex, px);
    float len2 = dot(g2, g2);
    float min_len = 0.5f * hud_edge_thresh;
    if (len2 < min_len * min_len)
        return false;
    float max_d2 = kSeeThroughTolerance * kSeeThroughTolerance * len2;
    float2 d1 = LumaGrad(FPrev1Tex, px) - g2;
    [branch]
    if (dot(d1, d1) > max_d2)
        return false;
    float2 d0 = LumaGrad(FPrev2Tex, px) - g2;
    return dot(d0, d0) <= max_d2;
}

static const float kEdgeMemoryRate = 0.08f;   // running average over about 12 frames
static const float kEdgeMemorySteady = 0.90f; // averaged edge against typical edge strength: 1 = fixed, ~0.2 = clutter
static const float kEdgeMemoryMin = 0.20f;    // of hud_edge_thresh
static const float kEdgeMemoryMargin = 0.03f; // colour difference by which standing still must beat moving along
static const float kEdgeMemoryMatch = 0.6f;   // the current edge must still hold this much of the average
static const float kProvenStep = 8.0f;       // px of motion per step, at most one step per frame
static const uint kProvenSteps = 4u;          // of at most 7
static const float kProvenVisible = 0.06f;   // colour difference from which moving along would have shown

static const float kScrollMatch = 0.16f;  // colour difference up to which a pixel follows the motion
static const float kScrollChange = 0.20f; // colour difference from which a place clearly does not stand still

// Average gradient (10 bits per axis, up to half of black to white), average gradient length (9 bits), steps moved (3 bits).
uint PackEdges(float3 e, uint moved)
{
    uint x = uint(round(saturate(e.x + 0.5f) * 1022.0f));
    uint y = uint(round(saturate(e.y + 0.5f) * 1022.0f));
    return x | (y << 10) | (uint(round(saturate(e.z / 0.7072f) * 511.0f)) << 20) | (moved << 29);
}

float3 UnpackEdges(uint p)
{
    return float3(float2(float(p & 1023u), float((p >> 10) & 1023u)) / 1022.0f - 0.5f, float((p >> 20) & 511u) * (0.7072f / 511.0f));
}

// Averages the luma gradient over many frames. HUD edges stay put and add up; scenery moving behind them cancels out.
// So HUD too faint or too busy for the three-frame test still shows. A pixel counts only while its current edge
// agrees with the average, so a HUD that changes or disappears is let go at once.
//
// Also keeps count of how far things moved while the pixel kept its colour. A letter only looks fixed until the text has
// moved by its own length, a HUD holds out for as long as the camera turns. After four steps, about 32 px and at least
// four frames, a pixel is proven, and the edge and motion checks that judge by a few frames no longer apply to it. Any change
// of its colour starts the count again. Only motion that would have shown counts: a railing that slides along itself in a
// level pan keeps its colour as well, and that proves nothing.
// Empty paper between letters keeps its colour too, but has an edge only now and then, and loses count without one.
bool UpdateEdgeMemory(int2 px, out bool proven)
{
    uint frames = pyramid_level & 255u;           // counted from the start, capped at 255
    float tick = float(pyramid_level >> 8);       // counted on, to spread slow motion over several frames
    float3 here = FCurrTex.Load(int3(px, 0)).rgb;
    float yc = Rec709Luma(here);
    float yl = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2(-1,  0), full_size), 0)).rgb);
    float yr = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 1,  0), full_size), 0)).rgb);
    float yu = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 0, -1), full_size), 0)).rgb);
    float yd = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 0,  1), full_size), 0)).rgb);
    float2 g = clamp(float2(yr - yl, yd - yu), -0.5f, 0.5f);
    float3 e = float3(g, length(g));
    uint moved = 0u;
    if (frames > 2u)
    {
        uint last = EdgeMemory[uint2(px)];
        e = lerp(UnpackEdges(last), e, max(kEdgeMemoryRate, 1.0f / float(frames)));
        moved = last >> 29;
    }

    float len2 = dot(e.xy, e.xy);
    float min_len = kEdgeMemoryMin * hud_edge_thresh;
    bool remembered = frames >= 6u
        && len2 > min_len * min_len
        && len2 > kEdgeMemorySteady * kEdgeMemorySteady * e.z * e.z
        && dot(g, e.xy) > kEdgeMemoryMatch * len2;

    float2 flow = FlowQtrTex.SampleLevel(LinearClamp, (float2(px) + 0.5f) / float2(full_size), 0.0f);
    float v = length(flow);
    float step = v > 1.25f ? min(v / kProvenStep, 1.0f) : 0.0f;
    uint add = uint(floor((tick + 1.0f) * step) - floor(tick * step));
    bool visible = MaxChannelDiff(here, FPrev1Tex.SampleLevel(LinearClamp, (float2(px) + 0.5f - flow) / float2(full_size), 0.0f).rgb) >= kProvenVisible;
    float contrast = max(max(abs(yc - yl), abs(yc - yr)), max(abs(yc - yu), abs(yc - yd)));
    if (MaxChannelDiff(here, FPrev1Tex.Load(int3(px, 0)).rgb) >= hud_diff_thresh)
        moved = 0u;
    else if (contrast > 0.5f * hud_edge_thresh)
        moved = visible ? min(moved + add, 7u) : moved;
    else
        moved -= min(moved, add);
    proven = moved >= kProvenSteps;
    EdgeMemory[uint2(px)] = PackEdges(e, moved);
    return remembered;
}

// Scrolling text: letters often land on the pixels of other letters and look fixed for a few frames, above all where the
// edge memory still holds the text from before it moved. The surroundings give them away: they all follow the motion, and
// some of the ink or paper around was not there one frame ago. HUD in front of moving scenery does not follow it itself.
bool IsScrollingContent(int2 px, float3 here, float2 v, bool only_remembered)
{
    static const int2 near[16] = {
        int2(4, 0), int2(-4, 0), int2(0, 4), int2(0, -4), int2(3, 3), int2(-3, 3), int2(3, -3), int2(-3, -3),
        int2(9, 2), int2(-9, -2), int2(-2, 9), int2(2, -9), int2(6, 7), int2(-7, 6), int2(7, -6), int2(-6, -7)
    };
    float2 inv_full = 1.0f / float2(full_size);
    // Remembered pixels are often the soft rim of a letter, which follows less exactly.
    float match = only_remembered ? 0.40f : kScrollMatch;
    uint allowed = only_remembered ? 4u : 2u;
    if (MaxChannelDiff(here, FPrev1Tex.SampleLevel(LinearClamp, (float2(px) + 0.5f - v) * inv_full, 0.0f).rgb) >= match)
        return false;
    // That alone is weak evidence: one arm of a crosshair lands on the other when the camera turns at the right speed. So
    // the same colour must also be found one step further on. Two steps back would assume an even speed.
    if (MaxChannelDiff(here, FCurrTex.SampleLevel(LinearClamp, (float2(px) + 0.5f + v) * inv_full, 0.0f).rgb) >= 0.40f)
        return false;
    float changed = 0.0f;
    uint misses = 0u;
    [loop]
    for (uint k = 0u; k < 16u && misses <= allowed; ++k)
    {
        int2 q = ClampCoord(px + near[k], full_size);
        float3 c = FCurrTex.Load(int3(q, 0)).rgb;
        float3 moved = FPrev1Tex.SampleLevel(LinearClamp, (float2(q) + 0.5f - v) * inv_full, 0.0f).rgb;
        misses += (MaxChannelDiff(c, moved) < kScrollMatch) ? 0u : 1u;
        // Only places in the pixel's own colour count, now or one frame ago. Around scrolling text some paper turns into ink
        // and some ink into paper, while a still HUD stays as it is. Scenery in its colour can still
        // fool this.
        float3 was = FPrev1Tex.Load(int3(q, 0)).rgb;
        if (min(MaxChannelDiff(c, here), MaxChannelDiff(was, here)) < kScrollMatch) changed = max(changed, MaxChannelDiff(c, was));
    }
    return misses <= allowed && changed > kScrollChange;
}

// Encodes state in OutHudMask (hud_seed_):
//   0.0 = moving pixel
//   0.5 = temporally static non-seed pixel
//   1.0 = static HUD edge seed
void WriteSeed(uint3 dtid, const bool find_edges)
{
    int2 px = int2(dtid.xy);
    float3 c2_rgb;
    bool see_through = false;
    bool only_remembered = false;
    bool remembered = false;
    bool proven = false;
    if (find_edges)
        remembered = UpdateEdgeMemory(px, proven);
    [branch]
    if (!IsTemporallyStatic(px, c2_rgb))
    {
        if (find_edges)
            see_through = IsSeeThroughHudEdge(px);
        only_remembered = remembered && !see_through;
        see_through = see_through || remembered;
        [branch]
        if (!see_through)
        {
            OutHudMask[dtid.xy] = 0.0f;
            return;
        }
    }
    float not_seed = see_through ? 0.0f : 0.5f;

    // 3x3 Sobel + 1px ridge contrast on FCurr luma (Sobel alone is blind on 1px lines)
    float yc  = Rec709Luma(c2_rgb);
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
    float grad_len = sqrt(gx * gx + gy * gy);
    float sobel = 0.25f * grad_len;
    float ridge = max(
        max(max(abs(yc - y10), abs(yc - y12)), max(abs(yc - y01), abs(yc - y21))),
        max(max(abs(yc - y00), abs(yc - y20)), max(abs(yc - y02), abs(yc - y22)))
    );
    float edge = max(sobel, ridge);

    if (!see_through && !proven && edge < hud_edge_thresh)
    {
        OutHudMask[dtid.xy] = not_seed;
        return;
    }

    // Require persistent edge contrast across all 3 frames so moving object edges adjacent to
    // momentarily static background pixels cannot trigger HUD seeds.
    float prev_edge_min = min(AxialRidge4(FPrev2Tex, px), AxialRidge4(FPrev1Tex, px));
    if (!see_through && !proven && prev_edge_min < hud_edge_thresh * 0.70f)
    {
        OutHudMask[dtid.xy] = not_seed;
        return;
    }

    float2 inv_full = 1.0f / float2(full_size);
    float2 pos = float2(px) + 0.5f;
    float2 uv = pos * inv_full;

    // Aperture-problem rejection: a straight moving step edge sliding parallel to local motion
    // stays temporally constant across frames. Preserve 1px strokes/ridges (crosshairs, glyphs).
    float2 v_loc = FlowQtrTex.SampleLevel(LinearClamp, uv, 0.0f);
    float v_loc_len = length(v_loc);

    // A straight scenery edge sliding along itself also looks fixed to the edge memory. Keep only pixels that
    // standing still explains better than moving with the scenery does.
    [branch]
    if (only_remembered && v_loc_len > 0.5f)
    {
        float3 moved = FPrev1Tex.SampleLevel(LinearClamp, (pos - v_loc) * inv_full, 0.0f).rgb;
        float still_err = MaxChannelDiff(c2_rgb, FPrev1Tex.Load(int3(px, 0)).rgb);
        if (MaxChannelDiff(c2_rgb, moved) < still_err + kEdgeMemoryMargin)
        {
            OutHudMask[dtid.xy] = 0.0f;
            return;
        }
    }
    [branch]
    if (!proven && v_loc_len > 1.25f)
    {
        if (IsScrollingContent(px, c2_rgb, v_loc, only_remembered))
        {
            OutHudMask[dtid.xy] = 0.0f;
            return;
        }
    }
    if (!proven && v_loc_len > 1.25f && grad_len > 1e-4f)
    {
        float2 g_dir = float2(gx, gy) / grad_len;
        float2 v_dir = v_loc / v_loc_len;
        float align = abs(dot(g_dir, v_dir));
        if (align < 0.20f)
        {
            // Preserve 1-2px thin HUD strokes/borders (crosshairs, glyphs, 2px box frames) which are
            // brighter or darker than both sides at +/-1px or +/-2px across the edge.
            float y_u2 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 0, -2), full_size), 0)).rgb);
            float y_d2 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 0,  2), full_size), 0)).rgb);
            float y_l2 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2(-2,  0), full_size), 0)).rgb);
            float y_r2 = Rec709Luma(FCurrTex.Load(int3(ClampCoord(px + int2( 2,  0), full_size), 0)).rgb);
            float r_thresh = hud_edge_thresh * 0.45f;
            bool is_ridge_h = (((yc - y10) * (yc - y12) > 0.0f) && (min(abs(yc - y10), abs(yc - y12)) > r_thresh))
                           || (((yc - y_u2) * (yc - y_d2) > 0.0f) && (min(abs(yc - y_u2), abs(yc - y_d2)) > r_thresh));
            bool is_ridge_v = (((yc - y01) * (yc - y21) > 0.0f) && (min(abs(yc - y01), abs(yc - y21)) > r_thresh))
                           || (((yc - y_l2) * (yc - y_r2) > 0.0f) && (min(abs(yc - y_l2), abs(yc - y_r2)) > r_thresh));
            if (!is_ridge_h && !is_ridge_v)
            {
                float3 prev_warped = FPrev1Tex.SampleLevel(LinearClamp, (pos - v_loc) * inv_full, 0.0f).rgb;
                if (MaxChannelDiff(c2_rgb, prev_warped) < hud_diff_thresh * 2.0f)
                {
                    OutHudMask[dtid.xy] = not_seed;
                    return;
                }
            }
        }
    }

    // Sample outer neighborhood ring in flow field to verify moving background nearby
    static const float2 ring[8] = {
        float2( 16.0f,   0.0f), float2(-16.0f,   0.0f),
        float2(  0.0f,  16.0f), float2(  0.0f, -16.0f),
        float2( 12.0f,  12.0f), float2(-12.0f,  12.0f),
        float2( 12.0f, -12.0f), float2(-12.0f, -12.0f)
    };

    float max_bg_motion = v_loc_len;
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 v = FlowQtrTex.SampleLevel(LinearClamp, uv + ring[i] * inv_full, 0.0f);
        max_bg_motion = max(max_bg_motion, length(v));
    }

    OutHudMask[dtid.xy] = (max_bg_motion > (see_through ? kSeeThroughMinMotion : 0.85f)) ? 1.0f : not_seed;
}

[numthreads(16, 16, 1)]
void CSHudMask(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    // Compiled as two separate copies. HLSL runs both sides of &&, so "quality_mode < 2u && UpdateEdgeMemory(px)" still
    // costs Performance the work, and branching inside one copy makes the other presets slower.
    [branch]
    if (quality_mode < 2u)
        WriteSeed(dtid, true);
    else
        WriteSeed(dtid, false);
}

// 20x20 shared tile (16x16 workgroup + 2px halo on each side) holds 2-bit state from HudSeedTex:
//   0 = moving, 1 = static non-seed, 2 = HUD seed
groupshared uint s_tile[20][20];
groupshared uint s_any_seed;

uint DecodeSeedState(float v)
{
    return (v > 0.75f) ? 2u : ((v > 0.25f) ? 1u : 0u);
}

[numthreads(16, 16, 1)]
void CSHudDilate(
    uint3 dtid : SV_DispatchThreadID,
    uint3 gtid : SV_GroupThreadID,
    uint3 gid  : SV_GroupID)
{
    if (all(gtid == 0u))
        s_any_seed = 0u;
    GroupMemoryBarrierWithGroupSync();
    int2 group_origin = int2(gid.xy) * 16 - int2(2, 2);
    uint flat_id = gtid.y * 16u + gtid.x;

    // 256 threads cooperatively load 400 texels (20x20 tile)
    [unroll]
    for (uint pass_idx = 0u; pass_idx < 2u; ++pass_idx)
    {
        uint idx = flat_id + pass_idx * 256u;
        if (idx < 400u)
        {
            uint ty = idx / 20u;
            uint tx = idx - ty * 20u;
            int2 p = ClampCoord(group_origin + int2(int(tx), int(ty)), full_size);
            uint st = DecodeSeedState(HudSeedTex.Load(int3(p, 0)));
            s_tile[ty][tx] = st;
            if (st == 2u)
                InterlockedOr(s_any_seed, 1u);
        }
    }
    GroupMemoryBarrierWithGroupSync();

    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    // Without a seed in the tile nothing below can set the mask. That is most of the screen.
    [branch]
    if (s_any_seed == 0u)
    {
        OutHudMask[dtid.xy] = 0.0f;
        return;
    }

    uint cx = gtid.x + 2u;
    uint cy = gtid.y + 2u;
    uint state = s_tile[cy][cx];

    if (state == 2u)
    {
        OutHudMask[dtid.xy] = 1.0f;
        return;
    }

    if (state == 0u)
    {
        if (quality_mode >= 2u)
        {
            OutHudMask[dtid.xy] = 0.0f;
            return;
        }
        // Protect 1px anti-aliased HUD fringes directly adjacent to static HUD seeds
        uint seed_cnt = 0u;
        [unroll]
        for (int oy = -1; oy <= 1; ++oy)
        {
            [unroll]
            for (int ox = -1; ox <= 1; ++ox)
            {
                if (ox == 0 && oy == 0) continue;
                seed_cnt += (s_tile[int(cy) + oy][int(cx) + ox] == 2u) ? 1u : 0u;
            }
        }
        OutHudMask[dtid.xy] = saturate(float(seed_cnt) * 0.40f);
        return;
    }

    // Temporally static non-seed pixel: dilate nearby seeds within radius 1 (Perf) or 2 (Quality/Balanced)
    int radius = (quality_mode >= 2u) ? 1 : 2;
    float best = 0.0f;
    for (int oy = -radius; oy <= radius; ++oy)
    {
        for (int ox = -radius; ox <= radius; ++ox)
        {
            if (s_tile[int(cy) + oy][int(cx) + ox] == 2u)
            {
                float dist = sqrt(float(ox * ox + oy * oy));
                float w = (dist <= 1.5f) ? 1.0f : saturate(1.0f - (dist - 1.5f) / 1.5f);
                best = max(best, w);
            }
        }
    }

    OutHudMask[dtid.xy] = best;
}
