#include "common.hlsli"

Texture2D<float2> PrevLumaTex   : register(t0);
Texture2D<float2> CurrLumaTex   : register(t1);
Texture2D<float2> CoarseFlowTex : register(t2);
Texture2D<float2> FlowInTex     : register(t0);
Texture2D<float2> LastFlowTex   : register(t3);  // the last frame's motion, or the flow hardware's for this frame

RWTexture2D<float2> OutFlowTex  : register(u0);
RWTexture2D<unorm float4> OutOccTex : register(u1);

// Difference of LumaChroma features.
float FeatureDiff(float2 a, float2 b)
{
    float2 d = abs(a - b);
    return d.x + d.y;
}

bool SameFlowCand(float2 a, float2 b)
{
    float2 d = a - b;
    return dot(d, d) < 0.0625f;
}

float EvalPatchSAD3x3(float2 pos_lvl, float2 v_lvl, float2 inv_size)
{
    float cost = 0.0f;
    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float2 l0 = PrevLumaTex.SampleLevel(LinearClamp, uv_prev, 0.0f);
            float2 l1 = CurrLumaTex.SampleLevel(LinearClamp, uv_curr, 0.0f);
            cost += FeatureDiff(l0, l1);
        }
    }
    return cost;
}

// 17-tap dense-3x3 + full 5x5 outer ring: eliminates quincunx holes on thin edges while
// keeping full 5x5 corner leverage at 32% fewer fetches than 25-tap 5x5.
float EvalPatchSAD17(float2 pos_lvl, float2 v_lvl, float2 inv_size)
{
    float cost = EvalPatchSAD3x3(pos_lvl, v_lvl, inv_size);
    static const float2 kOuter[8] = {
        float2(-2.0f,  0.0f), float2( 2.0f,  0.0f),
        float2( 0.0f, -2.0f), float2( 0.0f,  2.0f),
        float2(-2.0f, -2.0f), float2( 2.0f, -2.0f),
        float2(-2.0f,  2.0f), float2( 2.0f,  2.0f)
    };
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        float2 p = pos_lvl + kOuter[i];
        float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
        float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
        float2 l0 = PrevLumaTex.SampleLevel(LinearClamp, uv_prev, 0.0f);
        float2 l1 = CurrLumaTex.SampleLevel(LinearClamp, uv_curr, 0.0f);
        cost += FeatureDiff(l0, l1);
    }
    return cost;
}

// Every other point of a 5x5 patch: enough to rank far candidates.
float EvalPatchSparse(float2 pos_lvl, float2 v_lvl, float2 inv_size)
{
    float cost = 0.0f;
    [unroll]
    for (int oy = -2; oy <= 2; oy += 2)
    {
        [unroll]
        for (int ox = -2; ox <= 2; ox += 2)
        {
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float2 l0 = PrevLumaTex.SampleLevel(LinearClamp, uv_prev, 0.0f);
            float2 l1 = CurrLumaTex.SampleLevel(LinearClamp, uv_curr, 0.0f);
            cost += FeatureDiff(l0, l1);
        }
    }
    return cost;
}

// Motion in LastFlowTex at this place, in full-size pixels.
float2 LastMotion(float2 uv)
{
    uint w = 1u;
    uint h = 1u;
    LastFlowTex.GetDimensions(w, h);
    return LastFlowTex.Load(int3(ClampCoord(int2(floor(uv * float2(uint2(w, h)))), uint2(w, h)), 0));
}

// Shared by the 64 threads that search for one texel of the 1/32 level
groupshared uint s_go;
groupshared uint s_near;
groupshared uint s_far;
groupshared uint s_known;

// Cost in the high bits and index in the low ones, so that a plain minimum finds the best candidate.
uint PackCost(float cost, uint index)
{
    return (uint(min(cost, 31.0f) * 65536.0f) << 10u) | index;
}

float2 WideCandidate(uint index, int2 reach)
{
    uint across = uint(2 * reach.x + 1);
    return float2(float(index % across) - float(reach.x), float(index / across) - float(reach.y));
}

// 1/32 level: finds motion of up to 384 px sideways and 256 px up or down, for fast camera turns. The next level only
// takes it as a suggestion. One group per texel: there are few texels with hundreds of candidates each, so threads that
// tried them one after another would leave most of the GPU waiting.
[numthreads(64, 1, 1)]
void CSFlowWide(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
    float level_scale = float(1u << (pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(dst_level_size);
    float2 pos_lvl = float2(gid.xy) + 0.5f;

    // Nothing to search where standing still fits.
    if (gi == 0u)
    {
        s_near = 0xFFFFFFFFu;
        s_far = 0xFFFFFFFFu;
        s_known = 0u;
        s_go = (EvalPatchSAD17(pos_lvl, float2(0.0f, 0.0f), inv_size) > 0.4f) ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    // Within the reach of the next level first. Where that fits, the wide search is not needed.
    const int2 near_reach = int2(3, 3);
    const int2 far_reach = int2(12, 8);
    bool go = s_go != 0u;
    [branch]
    if (go && gi < 49u)
    {
        float2 cand = WideCandidate(gi, near_reach);
        InterlockedMin(s_near, PackCost(EvalPatchSparse(pos_lvl, cand, inv_size) + 0.0038f * length(cand), gi));
    }
    // The flow hardware's own result, if there is one: where it fits, there is nothing to repair.
    [branch]
    if (go && gi == 49u && _pad2 > 0.5f)
    {
        float2 known = LastMotion(pos_lvl * inv_size) / level_scale;
        if (EvalPatchSparse(pos_lvl, known, inv_size) < 0.7f)
            InterlockedAdd(s_known, 1u);
    }
    GroupMemoryBarrierWithGroupSync();

    uint near_best = s_near;
    bool is_known = s_known != 0u;
    bool search_far = go && !is_known && float(near_best >> 10u) > 0.5f * 65536.0f;
    [branch]
    if (search_far)
    {
        uint best = 0xFFFFFFFFu;
        [unroll]
        for (uint n = 0u; n < 7u; ++n)
        {
            uint index = gi + 64u * n;
            float2 cand = WideCandidate(min(index, 424u), far_reach);
            best = min(best, PackCost(EvalPatchSparse(pos_lvl, cand, inv_size) + 0.0038f * length(cand), min(index, 424u)));
        }
        InterlockedMin(s_far, best);
    }
    GroupMemoryBarrierWithGroupSync();

    if (gi == 0u)
    {
        float2 best_v = float2(0.0f, 0.0f);
        [branch]
        if (is_known)
        {
            best_v = LastMotion(pos_lvl * inv_size) / level_scale;
        }
        else if (go)
        {
            uint far_best = s_far;
            best_v = (search_far && (far_best >> 10u) < (near_best >> 10u))
                ? WideCandidate(far_best & 1023u, far_reach)
                : WideCandidate(near_best & 1023u, near_reach);
            float best_cost = EvalPatchSAD17(pos_lvl, best_v, inv_size);
            float2 center = best_v;
            [unroll]
            for (uint q = 0u; q < 8u; ++q)
            {
                uint k = (q < 4u) ? q : q + 1u;
                float2 cand = center + 0.5f * float2(float(k % 3u) - 1.0f, float(k / 3u) - 1.0f);
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                if (c < best_cost)
                {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }
        OutFlowTex[gid.xy] = best_v * level_scale;
    }
}

static const float kNoRescue = 30000.0f;  // stands for "keep what the hardware found"

// NVIDIA flow only, 1/8: the wide motion where it fits clearly better than what the hardware found, else kNoRescue.
// Group size must match kFlowGroup in frame_interpolator.cpp.
[numthreads(8, 8, 1)]
void CSFlowRescue(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    float level_scale = float(1u << (pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(dst_level_size);
    float2 pos_lvl = float2(dtid.xy) + 0.5f;
    float2 uv = pos_lvl * inv_size;
    float2 result = float2(kNoRescue, kNoRescue);

    uint ww = 1u;
    uint wh = 1u;
    CoarseFlowTex.GetDimensions(ww, wh);
    uint2 wsize = uint2(ww, wh);
    int2 w_base = int2(floor(uv * float2(wsize)));
    float2 wide = CoarseFlowTex.Load(int3(ClampCoord(w_base, wsize), 0));
    // The hardware handles motion of up to 64 px well by itself.
    [branch]
    if (dot(wide, wide) >= 4096.0f)
    {
        // The same vote as in CSFlowLevel: the blocks around must agree, to within 32 px
        float votes = 0.0f;
        [unroll]
        for (int g = 0; g < 25; ++g)
        {
            float2 e = CoarseFlowTex.Load(int3(ClampCoord(w_base + int2(g % 5 - 2, g / 5 - 2), wsize), 0)) - wide;
            votes += (dot(e, e) <= 1024.0f) ? 1.0f : 0.0f;
        }
        float now = min(EvalPatchSAD17(pos_lvl, LastMotion(uv) / level_scale, inv_size), EvalPatchSAD17(pos_lvl, float2(0.0f, 0.0f), inv_size));
        float limit = min(0.9f * now, now - 0.15f);
        [branch]
        if (votes >= 19.0f && limit > 0.0f)
        {
            float2 center = wide / level_scale;
            float2 best_v = center;
            float best = 1e9f;
            [loop]
            for (int y = -2; y <= 2; ++y)
            {
                [unroll]
                for (int x = -2; x <= 2; ++x)
                {
                    float2 cand = center + float2(float(x), float(y));
                    float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                    if (c < best)
                    {
                        best = c;
                        best_v = cand;
                    }
                }
            }
            center = best_v;
            [unroll]
            for (uint q = 0u; q < 8u; ++q)
            {
                uint k = (q < 4u) ? q : q + 1u;
                float2 cand = center + 0.5f * float2(float(k % 3u) - 1.0f, float(k / 3u) - 1.0f);
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                if (c < best)
                {
                    best = c;
                    best_v = cand;
                }
            }
            if (best < limit)
                result = best_v * level_scale;
        }
    }
    OutFlowTex[dtid.xy] = result;
}

// NVIDIA flow only, 1/4: refines the rescued motion and writes it over the hardware's. Leaves everything else alone.
// Group size must match kFlowGroup in frame_interpolator.cpp.
[numthreads(8, 8, 1)]
void CSFlowRescueFine(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    float level_scale = float(1u << (pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(dst_level_size);
    float2 pos_lvl = float2(dtid.xy) + 0.5f;
    uint cw = 1u;
    uint ch = 1u;
    CoarseFlowTex.GetDimensions(cw, ch);
    uint2 csize = uint2(cw, ch);
    float2 rescue = CoarseFlowTex.Load(int3(ClampCoord(int2(floor(pos_lvl * inv_size * float2(csize))), csize), 0));
    [branch]
    if (rescue.x < kNoRescue * 0.5f)
    {
        float2 best_v = rescue / level_scale;
        float best = EvalPatchSAD17(pos_lvl, best_v, inv_size);
        float step = 1.0f;
        [unroll]
        for (int i = 0; i < 3; ++i)
        {
            float2 center = best_v;
            [unroll]
            for (uint q = 0u; q < 8u; ++q)
            {
                uint k = (q < 4u) ? q : q + 1u;
                float2 cand = center + step * float2(float(k % 3u) - 1.0f, float(k / 3u) - 1.0f);
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                if (c < best)
                {
                    best = c;
                    best_v = cand;
                }
            }
            step *= 0.5f;
        }
        OutFlowTex[dtid.xy] = best_v * level_scale;
        OutOccTex[dtid.xy] = float4(1.0f, 1.0f, 1.0f, 1.0f);
    }
}

// Group size must match kFlowGroup in frame_interpolator.cpp.
[numthreads(8, 8, 1)]
void CSFlowLevel(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    // Level L in {1,2,3} corresponds to resolution 1 / 2^(L+1) = {1/4, 1/8, 1/16}
    float level_scale = float(1u << (pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(dst_level_size);
    float2 pos_lvl = float2(dtid.xy) + 0.5f;

    if (pyramid_level >= 3u)
    {
        // Coarsest 1/16 level: 17 points of a 5x5 patch (80x80 full-res px). A 3x3 patch finds too many lookalikes.
        // Probe +/-0.5 texel (+/-8 px) in initial search so mid-speed periodic patterns
        // do not alias onto +/-2 texel (+/-32 px) shifts.
        const float mag_reg = 0.0038f;
        float2 best_v = float2(0.0f, 0.0f);
        float best_cost = EvalPatchSAD17(pos_lvl, best_v, inv_size);

        [loop]
        for (int sy = -1; sy <= 1; ++sy)
        {
            [unroll]
            for (int sx = -1; sx <= 1; ++sx)
            {
                if (sx == 0 && sy == 0)
                    continue;
                float2 cand = 0.5f * float2(float(sx), float(sy));
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size) + mag_reg * length(cand);
                if (c < best_cost)
                {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }

        for (int dy = -2; dy <= 2; ++dy)
        {
            [unroll]
            for (int dx = -2; dx <= 2; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                float2 cand = float2(float(dx), float(dy));
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size) + mag_reg * length(cand);
                if (c < best_cost)
                {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }

        float2 half_center = best_v;
        float best_sad = EvalPatchSAD17(pos_lvl, best_v, inv_size);
        [loop]
        for (int hy = -1; hy <= 1; ++hy)
        {
            [unroll]
            for (int hx = -1; hx <= 1; ++hx)
            {
                if (hx == 0 && hy == 0)
                    continue;
                float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size) + 0.0010f * length(cand);
                if (c < best_sad)
                {
                    best_sad = c;
                    best_v = cand;
                }
            }
        }

        // Fast motion: look up to 6 texels (96 px) away. A far match must be clearly better than the near
        // one, or repeating patterns would jump by a period. Where the near match is good, none can be.
        float far_limit = min(0.7f * best_sad, best_sad - 0.8f);
        [branch]
        if (far_limit > 0.0f)
        {
            // Whole rows are unrolled so that the GPU works on many candidates at once instead of waiting for each.
            float far_cost = 1e9f;
            float2 far_center = float2(0.0f, 0.0f);
            [loop]
            for (int row = 0; row < 8; ++row)
            {
                float y = float((row < 4) ? row - 6 : row - 1);
                [unroll]
                for (int fx = 0; fx < 13; ++fx)
                {
                    float2 cand = float2(float(fx - 6), y);
                    float c = EvalPatchSparse(pos_lvl, cand, inv_size) + mag_reg * length(cand);
                    if (c < far_cost)
                    {
                        far_cost = c;
                        far_center = cand;
                    }
                }
            }
            [loop]
            for (int side = 0; side < 5; ++side)
            {
                float y = float(side - 2);
                [unroll]
                for (int fx = 0; fx < 8; ++fx)
                {
                    float2 cand = float2(float((fx < 4) ? fx - 6 : fx - 1), y);
                    float c = EvalPatchSparse(pos_lvl, cand, inv_size) + mag_reg * length(cand);
                    if (c < far_cost)
                    {
                        far_cost = c;
                        far_center = cand;
                    }
                }
            }

            best_sad = far_limit;
            [loop]
            for (int ry = -1; ry <= 1; ++ry)
            {
                [unroll]
                for (int rx = -1; rx <= 1; ++rx)
                {
                    float2 cand = far_center + 0.5f * float2(float(rx), float(ry));
                    float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                    if (c < best_sad)
                    {
                        best_sad = c;
                        best_v = cand;
                    }
                }
            }
        }

        // Most motion goes on from one frame to the next. Try the last frame's motion here and 48 px around, both at the
        // place itself (camera) and where its content came from (objects). It must be clearly better than the search
        // result: an old vector that matches only by chance would otherwise keep itself alive.
        static const float2 kAround[5] = {
            float2(0.0f, 0.0f), float2(48.0f, 0.0f), float2(-48.0f, 0.0f), float2(0.0f, 48.0f), float2(0.0f, -48.0f)
        };
        float2 uv = pos_lvl * inv_size;
        float2 to_uv = 1.0f / float2(full_size);
        bool refine = false;
        float last_limit = min(0.9f * best_sad, best_sad - 0.15f);
        [loop]
        for (int t = 0; t < 5; ++t)
        {
            float2 at = uv + kAround[t] * to_uv;
            float2 last = LastMotion(at);
            [unroll]
            for (int u = 0; u < 2; ++u)
            {
                float2 cand = ((u == 0) ? last : LastMotion(at - last * to_uv)) / level_scale;
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                if (c < last_limit)
                {
                    last_limit = c;
                    best_sad = c;
                    best_v = cand;
                    refine = true;
                }
            }
        }
        // Motion beyond the reach of this level, from the 1/32 search. That fast is nearly always the camera, so most of
        // the 5x5 blocks around must report the same motion, to within 2 texels. A lookalike stands alone.
        float wide_limit = min(0.9f * best_sad, best_sad - 0.15f);
        [branch]
        if (wide_limit > 0.0f)
        {
            uint ww = 1u;
            uint wh = 1u;
            CoarseFlowTex.GetDimensions(ww, wh);
            uint2 wsize = uint2(ww, wh);
            int2 w_base = int2(floor(uv * float2(wsize)));
            float2 wide[25];
            [unroll]
            for (int f = 0; f < 25; ++f)
                wide[f] = CoarseFlowTex.Load(int3(ClampCoord(w_base + int2(f % 5 - 2, f / 5 - 2), wsize), 0)) / level_scale;

            static const int kCenterAndSides[5] = { 12, 11, 13, 7, 17 };
            [unroll]
            for (int w = 0; w < 5; ++w)
            {
                float2 cand = wide[kCenterAndSides[w]];
                float votes = 0.0f;
                [unroll]
                for (int g = 0; g < 25; ++g)
                    votes += (dot(wide[g] - cand, wide[g] - cand) <= 4.0f) ? 1.0f : 0.0f;
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                if (votes >= 19.0f && c < wide_limit)
                {
                    wide_limit = c;
                    best_sad = c;
                    best_v = cand;
                    refine = true;
                }
            }
        }

        [branch]
        if (refine)
        {
            float2 refine_center = best_v;
            [unroll]
            for (uint q = 0u; q < 8u; ++q)
            {
                uint k = (q < 4u) ? q : q + 1u;
                float2 cand = refine_center + 0.5f * float2(float(k % 3u) - 1.0f, float(k / 3u) - 1.0f);
                float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
                if (c < best_sad)
                {
                    best_sad = c;
                    best_v = cand;
                }
            }
        }

        OutFlowTex[dtid.xy] = best_v * level_scale;
        return;
    }

    // Discrete coarse candidate propagation (preserves sharp object boundaries)
    uint cw = 1u;
    uint ch = 1u;
    CoarseFlowTex.GetDimensions(cw, ch);
    uint2 csize = uint2(cw, ch);
    int2 c_base = ClampCoord(int2(floor(pos_lvl * inv_size * float2(csize))), csize);

    float2 pred_center = CoarseFlowTex.Load(int3(c_base, 0)) / level_scale;
    // Four direct neighbours. The 1/8 level adds four from three texels (48 px) away, so a good vector can
    // reach a spot where the coarse search found a lookalike.
    static const int2 kNear[8] = {
        int2(-1,  0), int2( 1,  0), int2( 0, -1), int2( 0,  1),
        int2(-3,  0), int2( 3,  0), int2( 0, -3), int2( 0,  3)
    };
    const int num_cands = (pyramid_level == 2u) ? 10 : 6;
    float2 cands[10];
    cands[0] = float2(0.0f, 0.0f);
    cands[1] = pred_center;
    [unroll]
    for (int n = 0; n < 8; ++n)
        cands[n + 2] = CoarseFlowTex.Load(int3(ClampCoord(c_base + kNear[n], csize), 0)) / level_scale;

    const float mag_reg = (pyramid_level == 2u) ? 0.0012f : 0.0002f;
    const float smooth_reg = (pyramid_level == 2u) ? 0.0008f : 0.0002f;

    float2 best_v = cands[0];
    float best_sad = EvalPatchSAD17(pos_lvl, best_v, inv_size);  // without the penalties
    float best_cost = best_sad + smooth_reg * length(best_v - pred_center);

    [loop]
    for (int i = 1; i < num_cands; ++i)
    {
        bool dup = false;
        [loop]
        for (int j = 0; j < i; ++j)
        {
            if (SameFlowCand(cands[i], cands[j]))
                dup = true;
        }
        if (!dup)
        {
            float sad = EvalPatchSAD17(pos_lvl, cands[i], inv_size);
            float c = sad
                    + mag_reg * length(cands[i])
                    + smooth_reg * length(cands[i] - pred_center);
            if (c < best_cost)
            {
                best_cost = c;
                best_sad = sad;
                best_v = cands[i];
            }
        }
    }

    // At 1/8 level, also probe +/-1 around zero before local search to break coarse periodic aliasing
    if (pyramid_level == 2u && dot(best_v, best_v) > 2.25f)
    {
        static const float2 kZeroProbe[4] = {
            float2( 1.0f,  0.0f), float2(-1.0f,  0.0f),
            float2( 0.0f,  1.0f), float2( 0.0f, -1.0f)
        };
        [loop]
        for (int k = 0; k < 4; ++k)
        {
            float sad = EvalPatchSAD17(pos_lvl, kZeroProbe[k], inv_size);
            float c = sad + mag_reg * length(kZeroProbe[k]);
            if (c < best_cost)
            {
                best_cost = c;
                best_sad = sad;
                best_v = kZeroProbe[k];
            }
        }
    }

    // A near-perfect match can't be improved: open sky, or a scene that stands still. 0.08 is the sum over all 17 points.
    if (pyramid_level == 1u && best_sad < 0.08f)
    {
        OutFlowTex[dtid.xy] = best_v * level_scale;
        return;
    }

    // Integer 3x3 local search around winning candidate
    float2 search_center = best_v;
    [loop]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [loop]
        for (int dx = -1; dx <= 1; ++dx)
        {
            // The finest level skips the diagonals: the steps below make up for nearly all of it.
            if ((dx == 0 && dy == 0) || (pyramid_level == 1u && dx != 0 && dy != 0))
                continue;
            float2 cand = search_center + float2(float(dx), float(dy));
            float sad = EvalPatchSAD17(pos_lvl, cand, inv_size);
            float c = sad
                    + mag_reg * length(cand)
                    + smooth_reg * length(cand - search_center);
            if (c < best_cost)
            {
                best_cost = c;
                best_sad = sad;
                best_v = cand;
            }
        }
    }

    // Unbiased half-texel refinement around integer winner. The finest level skips the diagonals here too.
    float2 half_center = best_v;
    [loop]
    for (int hy = -1; hy <= 1; ++hy)
    {
        [loop]
        for (int hx = -1; hx <= 1; ++hx)
        {
            if ((hx == 0 && hy == 0) || (pyramid_level == 1u && hx != 0 && hy != 0))
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchSAD17(pos_lvl, cand, inv_size);
            if (c < best_sad)
            {
                best_sad = c;
                best_v = cand;
            }
        }
    }

    // Sub-texel parabolic fit at finest level
    if (pyramid_level == 1u)
    {
        const float h = 0.25f;
        float cx_m = EvalPatchSAD17(pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchSAD17(pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_sad + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchSAD17(pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchSAD17(pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_sad + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    OutFlowTex[dtid.xy] = best_v * level_scale;
}

// Group size must match kFlowGroup in frame_interpolator.cpp.
[numthreads(8, 8, 1)]
void CSFlowLevelBalanced(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    float level_scale = float(1u << (pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(dst_level_size);
    float2 pos_lvl = float2(dtid.xy) + 0.5f;

    uint cw = 1u;
    uint ch = 1u;
    CoarseFlowTex.GetDimensions(cw, ch);
    uint2 csize = uint2(cw, ch);
    int2 c_base = ClampCoord(int2(floor(pos_lvl * inv_size * float2(csize))), csize);

    float2 pred_center = CoarseFlowTex.Load(int3(c_base, 0)) / level_scale;
    float2 cands[6];
    cands[0] = float2(0.0f, 0.0f);
    cands[1] = pred_center;
    cands[2] = CoarseFlowTex.Load(int3(ClampCoord(c_base + int2(-1,  0), csize), 0)) / level_scale;
    cands[3] = CoarseFlowTex.Load(int3(ClampCoord(c_base + int2( 1,  0), csize), 0)) / level_scale;
    cands[4] = CoarseFlowTex.Load(int3(ClampCoord(c_base + int2( 0, -1), csize), 0)) / level_scale;
    cands[5] = CoarseFlowTex.Load(int3(ClampCoord(c_base + int2( 0,  1), csize), 0)) / level_scale;

    const float mag_reg = 0.0005f;
    const float smooth_reg = 0.0010f;

    float2 best_v = cands[0];
    float best_sad = EvalPatchSAD3x3(pos_lvl, best_v, inv_size);  // without the penalties
    float best_cost = best_sad + smooth_reg * length(best_v - pred_center);

    [unroll]
    for (int i = 1; i < 6; ++i)
    {
        bool dup = false;
        [unroll]
        for (int j = 0; j < i; ++j)
        {
            if (SameFlowCand(cands[i], cands[j]))
                dup = true;
        }
        if (!dup)
        {
            float sad = EvalPatchSAD3x3(pos_lvl, cands[i], inv_size);
            float c = sad
                    + mag_reg * length(cands[i])
                    + smooth_reg * length(cands[i] - pred_center);
            if (c < best_cost)
            {
                best_cost = c;
                best_sad = sad;
                best_v = cands[i];
            }
        }
    }

    float2 search_center = best_v;
    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if ((dx == 0) == (dy == 0))  // 4 directions: the half-texel step makes up for the diagonals
                continue;
            float2 cand = search_center + float2(float(dx), float(dy));
            float sad = EvalPatchSAD3x3(pos_lvl, cand, inv_size);
            float c = sad
                    + mag_reg * length(cand)
                    + smooth_reg * length(cand - search_center);
            if (c < best_cost)
            {
                best_cost = c;
                best_sad = sad;
                best_v = cand;
            }
        }
    }

    // Unbiased half-texel 4-point diamond refinement
    float2 half_center = best_v;
    static const float2 kHalfDiamond[4] = {
        float2( 0.5f,  0.0f), float2(-0.5f,  0.0f),
        float2( 0.0f,  0.5f), float2( 0.0f, -0.5f)
    };
    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        float2 cand = half_center + kHalfDiamond[k];
        float c = EvalPatchSAD3x3(pos_lvl, cand, inv_size);
        if (c < best_sad)
        {
            best_sad = c;
            best_v = cand;
        }
    }

    if (pyramid_level == 1u)
    {
        const float h = 0.25f;
        float cx_m = EvalPatchSAD3x3(pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchSAD3x3(pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_sad + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchSAD3x3(pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchSAD3x3(pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_sad + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    OutFlowTex[dtid.xy] = best_v * level_scale;
}

void CmpSwap(inout float a, inout float b)
{
    float lo = min(a, b);
    float hi = max(a, b);
    a = lo;
    b = hi;
}

// 19-comparator median-of-9 network (returns exact median in a[4])
float Median9(float a[9])
{
    CmpSwap(a[1], a[2]); CmpSwap(a[4], a[5]); CmpSwap(a[7], a[8]);
    CmpSwap(a[0], a[1]); CmpSwap(a[3], a[4]); CmpSwap(a[6], a[7]);
    CmpSwap(a[1], a[2]); CmpSwap(a[4], a[5]); CmpSwap(a[7], a[8]);
    CmpSwap(a[0], a[3]); CmpSwap(a[3], a[6]);
    CmpSwap(a[5], a[8]); CmpSwap(a[2], a[5]);
    CmpSwap(a[4], a[7]); CmpSwap(a[1], a[4]); CmpSwap(a[4], a[7]);
    CmpSwap(a[2], a[4]); CmpSwap(a[4], a[6]); CmpSwap(a[2], a[4]);
    return a[4];
}

[numthreads(16, 16, 1)]
void CSFlowMedian(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    static const float kSpatialW[9] = {
        0.5f, 1.0f, 0.5f,
        1.0f, 1.0f, 1.0f,
        0.5f, 1.0f, 0.5f
    };

    float2 fv[9];
    float vx[9];
    float vy[9];
    int k = 0;
    [unroll]
    for (int oy = -1; oy <= 1; ++oy)
    {
        [unroll]
        for (int ox = -1; ox <= 1; ++ox)
        {
            int2 p = ClampCoord(int2(dtid.xy) + int2(ox, oy), dst_level_size);
            float2 f = FlowInTex.Load(int3(p, 0));
            fv[k] = f;
            vx[k] = f.x;
            vy[k] = f.y;
            ++k;
        }
    }

    float2 f_med = float2(Median9(vx), Median9(vy));
    float2 acc = float2(0.0f, 0.0f);
    float w_sum = 0.0f;
    [unroll]
    for (int i = 0; i < 9; ++i)
    {
        float2 d = fv[i] - f_med;
        float w = kSpatialW[i] * exp(-dot(d, d) / 12.5f);
        acc += fv[i] * w;
        w_sum += w;
    }
    OutFlowTex[dtid.xy] = (w_sum > 1e-4f) ? (acc / w_sum) : f_med;
}
