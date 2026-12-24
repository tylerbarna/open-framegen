#include "common.hlsli"

Texture2D<float2> PrevLumaTex   : register(t0);
Texture2D<float2> CurrLumaTex   : register(t1);
Texture2D<float2> CoarseFlowTex : register(t2);
Texture2D<float2> FlowInTex     : register(t0);

RWTexture2D<float2> OutFlowTex  : register(u0);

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

// 17 taps, plus the remaining 8 of the 5x5 patch at the finest level. A real branch: HLSL evaluates
// both sides of ?:, which would sample the extra ring at every level.
float EvalPatchSADFine(float2 pos_lvl, float2 v_lvl, float2 inv_size)
{
    float cost = EvalPatchSAD17(pos_lvl, v_lvl, inv_size);
    [branch]
    if (pyramid_level == 1u)
    {
        static const float2 kMid[8] = {
            float2(-2.0f, -1.0f), float2(-2.0f,  1.0f),
            float2( 2.0f, -1.0f), float2( 2.0f,  1.0f),
            float2(-1.0f, -2.0f), float2( 1.0f, -2.0f),
            float2(-1.0f,  2.0f), float2( 1.0f,  2.0f)
        };
        [unroll]
        for (int i = 0; i < 8; ++i)
        {
            float2 p = pos_lvl + kMid[i];
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float2 l0 = PrevLumaTex.SampleLevel(LinearClamp, uv_prev, 0.0f);
            float2 l1 = CurrLumaTex.SampleLevel(LinearClamp, uv_curr, 0.0f);
            cost += FeatureDiff(l0, l1);
        }
    }
    return cost;
}

[numthreads(16, 16, 1)]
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
        // Coarsest 1/16 level: 3x3 patch (48x48 full-res px).
        // Probe +/-0.5 texel (+/-8 px) in initial search so mid-speed periodic patterns
        // do not alias onto +/-2 texel (+/-32 px) shifts.
        const float mag_reg = 0.0020f;
        float2 best_v = float2(0.0f, 0.0f);
        float best_cost = EvalPatchSAD3x3(pos_lvl, best_v, inv_size);

        [loop]
        for (int sy = -1; sy <= 1; ++sy)
        {
            [loop]
            for (int sx = -1; sx <= 1; ++sx)
            {
                if (sx == 0 && sy == 0)
                    continue;
                float2 cand = 0.5f * float2(float(sx), float(sy));
                float c = EvalPatchSAD3x3(pos_lvl, cand, inv_size) + mag_reg * length(cand);
                if (c < best_cost)
                {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }

        for (int dy = -2; dy <= 2; ++dy)
        {
            for (int dx = -2; dx <= 2; ++dx)
            {
                if (dx == 0 && dy == 0)
                    continue;
                float2 cand = float2(float(dx), float(dy));
                float c = EvalPatchSAD3x3(pos_lvl, cand, inv_size) + mag_reg * length(cand);
                if (c < best_cost)
                {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }

        float2 half_center = best_v;
        float best_sad = EvalPatchSAD3x3(pos_lvl, best_v, inv_size);
        [loop]
        for (int hy = -1; hy <= 1; ++hy)
        {
            [loop]
            for (int hx = -1; hx <= 1; ++hx)
            {
                if (hx == 0 && hy == 0)
                    continue;
                float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
                float c = EvalPatchSAD3x3(pos_lvl, cand, inv_size) + 0.0005f * length(cand);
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

    // Discrete 5-neighbor coarse candidate propagation (preserves sharp object boundaries)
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

    const float mag_reg = (pyramid_level == 2u) ? 0.0012f : 0.0002f;
    const float smooth_reg = (pyramid_level == 2u) ? 0.0008f : 0.0002f;

    float2 best_v = cands[0];
    float best_cost = EvalPatchSADFine(pos_lvl, best_v, inv_size) + smooth_reg * length(best_v - pred_center);

    [loop]
    for (int i = 1; i < 6; ++i)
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
            float c = EvalPatchSADFine(pos_lvl, cands[i], inv_size)
                    + mag_reg * length(cands[i])
                    + smooth_reg * length(cands[i] - pred_center);
            if (c < best_cost)
            {
                best_cost = c;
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
            float c = EvalPatchSADFine(pos_lvl, kZeroProbe[k], inv_size) + mag_reg * length(kZeroProbe[k]);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = kZeroProbe[k];
            }
        }
    }

    // Integer 3x3 local search around winning candidate
    float2 search_center = best_v;
    [loop]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [loop]
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (dx == 0 && dy == 0)
                continue;
            float2 cand = search_center + float2(float(dx), float(dy));
            float c = EvalPatchSADFine(pos_lvl, cand, inv_size)
                    + mag_reg * length(cand)
                    + smooth_reg * length(cand - search_center);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    // Unbiased half-texel refinement around integer winner
    float2 half_center = best_v;
    float best_sad = EvalPatchSADFine(pos_lvl, best_v, inv_size);
    [loop]
    for (int hy = -1; hy <= 1; ++hy)
    {
        [loop]
        for (int hx = -1; hx <= 1; ++hx)
        {
            if (hx == 0 && hy == 0)
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchSADFine(pos_lvl, cand, inv_size);
            if (c < best_sad)
            {
                best_sad = c;
                best_v = cand;
            }
        }
    }

    // Quarter-texel diamond + sub-texel parabolic fit at finest level (0.5 px step precision)
    if (pyramid_level == 1u)
    {
        float2 qtr_center = best_v;
        static const float2 kQtrDiamond[4] = {
            float2( 0.25f,  0.0f), float2(-0.25f,  0.0f),
            float2( 0.0f,  0.25f), float2( 0.0f, -0.25f)
        };
        [loop]
        for (int q = 0; q < 4; ++q)
        {
            float2 cand = qtr_center + kQtrDiamond[q];
            float c = EvalPatchSADFine(pos_lvl, cand, inv_size);
            if (c < best_sad)
            {
                best_sad = c;
                best_v = cand;
            }
        }

        const float h = 0.125f;
        float cx_m = EvalPatchSADFine(pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchSADFine(pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_sad + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchSADFine(pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchSADFine(pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_sad + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    OutFlowTex[dtid.xy] = best_v * level_scale;
}

[numthreads(16, 16, 1)]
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
    float best_cost = EvalPatchSAD3x3(pos_lvl, best_v, inv_size) + smooth_reg * length(best_v - pred_center);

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
            float c = EvalPatchSAD3x3(pos_lvl, cands[i], inv_size)
                    + mag_reg * length(cands[i])
                    + smooth_reg * length(cands[i] - pred_center);
            if (c < best_cost)
            {
                best_cost = c;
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
            if (dx == 0 && dy == 0)
                continue;
            float2 cand = search_center + float2(float(dx), float(dy));
            float c = EvalPatchSAD3x3(pos_lvl, cand, inv_size)
                    + mag_reg * length(cand)
                    + smooth_reg * length(cand - search_center);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    // Unbiased half-texel 4-point diamond refinement
    float2 half_center = best_v;
    float best_sad = EvalPatchSAD3x3(pos_lvl, best_v, inv_size);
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
