#include "common.hlsli"

Texture2D<float>  PrevLumaTex   : register(t0);
Texture2D<float>  CurrLumaTex   : register(t1);
Texture2D<float2> CoarseFlowTex : register(t2);
Texture2D<float2> FlowInTex     : register(t0);

RWTexture2D<float2> OutFlowTex  : register(u0);

float EvalPatchCost(float2 pos_lvl, float2 v_lvl, float2 inv_size)
{
    float cost = 0.0f;
    [unroll]
    for (int oy = -2; oy <= 2; ++oy)
    {
        [unroll]
        for (int ox = -2; ox <= 2; ++ox)
        {
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float l0 = PrevLumaTex.SampleLevel(LinearClamp, uv_prev, 0.0f);
            float l1 = CurrLumaTex.SampleLevel(LinearClamp, uv_curr, 0.0f);
            cost += abs(l0 - l1);
        }
    }
    return cost + 0.0005f * length(v_lvl);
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

    float2 pred_lvl = float2(0.0f, 0.0f);
    if (pyramid_level < 3u)
    {
        pred_lvl = CoarseFlowTex.SampleLevel(LinearClamp, pos_lvl * inv_size, 0.0f) / level_scale;
    }

    float2 best_v = float2(0.0f, 0.0f);
    float best_cost = EvalPatchCost(pos_lvl, best_v, inv_size);

    for (int dy = -2; dy <= 2; ++dy)
    {
        for (int dx = -2; dx <= 2; ++dx)
        {
            float2 cand = pred_lvl + float2(float(dx), float(dy));
            float c = EvalPatchCost(pos_lvl, cand, inv_size);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    // Half-texel refinement around integer winner
    float2 half_center = best_v;
    [unroll]
    for (int hy = -1; hy <= 1; ++hy)
    {
        [unroll]
        for (int hx = -1; hx <= 1; ++hx)
        {
            if (hx == 0 && hy == 0)
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchCost(pos_lvl, cand, inv_size);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    // Sub-texel 1D parabolic fit in X and Y at finest level
    if (pyramid_level == 1u)
    {
        const float h = 0.25f;
        float cx_m = EvalPatchCost(pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchCost(pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_cost + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchCost(pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchCost(pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_cost + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    OutFlowTex[dtid.xy] = best_v * level_scale;
}

float EvalPatchCostSparse5x5(float2 pos_lvl, float2 v_lvl, float2 inv_size)
{
    float cost = 0.0f;
    [unroll]
    for (int oy = -2; oy <= 2; ++oy)
    {
        [unroll]
        for (int ox = -2; ox <= 2; ++ox)
        {
            if (((ox + oy) & 1) != 0)
                continue;
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float l0 = PrevLumaTex.SampleLevel(LinearClamp, uv_prev, 0.0f);
            float l1 = CurrLumaTex.SampleLevel(LinearClamp, uv_curr, 0.0f);
            cost += abs(l0 - l1);
        }
    }
    return cost + 0.00025f * length(v_lvl);
}

[numthreads(16, 16, 1)]
void CSFlowLevelBalanced(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    float level_scale = float(1u << (pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(dst_level_size);
    float2 pos_lvl = float2(dtid.xy) + 0.5f;

    float2 pred_lvl = float2(0.0f, 0.0f);
    if (pyramid_level < 3u)
    {
        pred_lvl = CoarseFlowTex.SampleLevel(LinearClamp, pos_lvl * inv_size, 0.0f) / level_scale;
    }

    float2 best_v = float2(0.0f, 0.0f);
    float best_cost = EvalPatchCostSparse5x5(pos_lvl, best_v, inv_size);

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            float2 cand = pred_lvl + float2(float(dx), float(dy));
            float c = EvalPatchCostSparse5x5(pos_lvl, cand, inv_size);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    // Half-texel refinement around integer winner
    float2 half_center = best_v;
    [unroll]
    for (int hy = -1; hy <= 1; ++hy)
    {
        [unroll]
        for (int hx = -1; hx <= 1; ++hx)
        {
            if (hx == 0 && hy == 0)
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchCostSparse5x5(pos_lvl, cand, inv_size);
            if (c < best_cost)
            {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    if (pyramid_level == 1u)
    {
        const float h = 0.25f;
        float cx_m = EvalPatchCostSparse5x5(pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchCostSparse5x5(pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_cost + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchCostSparse5x5(pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchCostSparse5x5(pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_cost + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    OutFlowTex[dtid.xy] = best_v * level_scale;
}

void Sort9(inout float a[9])
{
    [unroll]
    for (int i = 0; i < 8; ++i)
    {
        [unroll]
        for (int j = i + 1; j < 9; ++j)
        {
            if (a[j] < a[i])
            {
                float tmp = a[i];
                a[i] = a[j];
                a[j] = tmp;
            }
        }
    }
}

[numthreads(16, 16, 1)]
void CSFlowMedian(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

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
            vx[k] = f.x;
            vy[k] = f.y;
            ++k;
        }
    }
    Sort9(vx);
    Sort9(vy);
    OutFlowTex[dtid.xy] = float2(vx[4], vy[4]);
}
