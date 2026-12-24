#include "common.hlsli"

Texture2D<float4> SrcColorTex   : register(t0);
Texture2D<int2>   RawNvOfTex    : register(t0);
Texture2D<int2>   RawNvOfBwdTex : register(t1);
Texture2D<uint>   SplatFwdTex   : register(t2);
Texture2D<uint>   SplatBwdTex   : register(t3);
Texture2D<float>  PrevLumaQtr   : register(t4);
Texture2D<float>  CurrLumaQtr   : register(t5);

RWTexture2D<unorm float>  OutLumaR8   : register(u0);
RWTexture2D<float2>       OutLumaHalf : register(u1);
RWTexture2D<float2>       OutFlowTex  : register(u0);
RWTexture2D<uint>         SplatFwdOut : register(u0);
RWTexture2D<uint>         SplatBwdOut : register(u1);
RWTexture2D<unorm float4> OutOccTex   : register(u1);

// Fused full-res RGBA8 -> NVOFA R8 + half-res R16F luma pass.
// Each thread processes one 2x2 block of SrcColorTex (dispatched over half-res dst_level_size).
// When _pad2 > 1.5 (half-res NVOFA mode), writes the 2x2 average to both OutLumaR8 and OutLumaHalf.
[numthreads(16, 16, 1)]
void CSPackLumaR8(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    int2 base = int2(dtid.xy) * 2;
    int2 p00 = ClampCoord(base + int2(0, 0), full_size);
    int2 p10 = ClampCoord(base + int2(1, 0), full_size);
    int2 p01 = ClampCoord(base + int2(0, 1), full_size);
    int2 p11 = ClampCoord(base + int2(1, 1), full_size);

    float3 c00 = SrcColorTex.Load(int3(p00, 0)).rgb;
    float3 c10 = SrcColorTex.Load(int3(p10, 0)).rgb;
    float3 c01 = SrcColorTex.Load(int3(p01, 0)).rgb;
    float3 c11 = SrcColorTex.Load(int3(p11, 0)).rgb;
    float y00 = Rec709Luma(c00);
    float y10 = Rec709Luma(c10);
    float y01 = Rec709Luma(c01);
    float y11 = Rec709Luma(c11);
    float y_avg = 0.25f * (y00 + y10 + y01 + y11);

    OutLumaHalf[dtid.xy] = LumaChroma(0.25f * (c00 + c10 + c01 + c11));

    if (_pad2 > 1.5f)
    {
        OutLumaR8[dtid.xy] = saturate(y_avg);
    }
    else
    {
        OutLumaR8[uint2(base)] = saturate(y00);
        if (uint(base.x + 1) < full_size.x)
            OutLumaR8[uint2(base.x + 1, base.y)] = saturate(y10);
        if (uint(base.y + 1) < full_size.y)
            OutLumaR8[uint2(base.x, base.y + 1)] = saturate(y01);
        if (uint(base.x + 1) < full_size.x && uint(base.y + 1) < full_size.y)
            OutLumaR8[uint2(base.x + 1, base.y + 1)] = saturate(y11);
    }
}

[numthreads(16, 16, 1)]
void CSConvertNvOfFlow(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    // NV_OF_FLOW_VECTOR stores S10.5 fixed-point displacements (1/32 OFA-input px units)
    float vec_to_full = ((_pad2 > 1.5f) ? 2.0f : 1.0f) * (1.0f / 32.0f);
    int2 rp = ClampCoord(
        int2(floor((float2(dtid.xy) + 0.5f) / float2(dst_level_size) * float2(src_level_size))),
        src_level_size);
    int2 raw = RawNvOfTex.Load(int3(rp, 0));
    OutFlowTex[dtid.xy] = float2(raw) * vec_to_full;
}

uint PackSplatEntry(uint prio, int2 src_px)
{
    return (prio << 22u) | ((uint(src_px.y) & 0x7FFu) << 11u) | (uint(src_px.x) & 0x7FFu);
}

// Dispatched over src_level_size (raw OFA 4x4 grid size).
// All displacements inside this pass are in OFA-input pixels (1 grid cell = 4 OFA-input pixels).
[numthreads(16, 16, 1)]
void CSSplatNvOfMidpoint(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= src_level_size.x || dtid.y >= src_level_size.y)
        return;

    int2 p = int2(dtid.xy);
    int2 max_coord = int2(src_level_size) - int2(1, 1);

    float2 v_fwd = float2(RawNvOfTex.Load(int3(p, 0))) * (1.0f / 32.0f);
    int2 q_f = clamp(int2(round(float2(p) + v_fwd * 0.25f)), int2(0, 0), max_coord);
    float2 vb_at_qf = float2(RawNvOfBwdTex.Load(int3(q_f, 0))) * (1.0f / 32.0f);
    float err_f = length(v_fwd + vb_at_qf);
    float tol_f = 1.5f + 0.12f * length(v_fwd);
    if (err_f <= tol_f * 2.5f)
    {
        uint cons_f = (err_f <= tol_f) ? 15u : clamp(15u - min(14u, uint((err_f - tol_f) * 2.0f)), 1u, 15u);
        uint prio_f = 1u + cons_f * 60u + min(59u, uint(length(v_fwd) * 1.5f));
        int2 mid_f = int2(round(float2(p) + 0.5f * v_fwd * 0.25f));
        if (mid_f.x >= 0 && mid_f.y >= 0 && mid_f.x <= max_coord.x && mid_f.y <= max_coord.y)
        {
            InterlockedMax(SplatFwdOut[uint2(mid_f)], PackSplatEntry(prio_f, p));
        }
    }

    float2 v_bwd = float2(RawNvOfBwdTex.Load(int3(p, 0))) * (1.0f / 32.0f);
    int2 q_b = clamp(int2(round(float2(p) + v_bwd * 0.25f)), int2(0, 0), max_coord);
    float2 vf_at_qb = float2(RawNvOfTex.Load(int3(q_b, 0))) * (1.0f / 32.0f);
    float err_b = length(v_bwd + vf_at_qb);
    float tol_b = 1.5f + 0.12f * length(v_bwd);
    if (err_b <= tol_b * 2.5f)
    {
        uint cons_b = (err_b <= tol_b) ? 15u : clamp(15u - min(14u, uint((err_b - tol_b) * 2.0f)), 1u, 15u);
        uint prio_b = 1u + cons_b * 60u + min(59u, uint(length(v_bwd) * 1.5f));
        int2 mid_b = int2(round(float2(p) + 0.5f * v_bwd * 0.25f));
        if (mid_b.x >= 0 && mid_b.y >= 0 && mid_b.x <= max_coord.x && mid_b.y <= max_coord.y)
        {
            InterlockedMax(SplatBwdOut[uint2(mid_b)], PackSplatEntry(prio_b, p));
        }
    }
}

bool SameFlowVec(float2 a, float2 b)
{
    float2 d = a - b;
    return dot(d, d) < 0.5625f;
}

float EvalMidpointCost(
    int2 p,
    float2 v_full,
    float2 inv_q,
    float2 raw_scale_from_q,
    float vec_to_full,
    out float out_sad,
    out float out_df,
    out float out_db)
{
    float2 pos = float2(p) + 0.5f;
    float2 v_q = v_full * 0.25f;
    float2 p_prev = pos - 0.5f * v_q;
    float2 p_curr = pos + 0.5f * v_q;

    float sad = 0.0f;
    sad += abs(PrevLumaQtr.SampleLevel(LinearClamp, p_prev * inv_q, 0.0f)
             - CurrLumaQtr.SampleLevel(LinearClamp, p_curr * inv_q, 0.0f));
    sad += abs(PrevLumaQtr.SampleLevel(LinearClamp, (p_prev + float2(1.0f, 0.0f)) * inv_q, 0.0f)
             - CurrLumaQtr.SampleLevel(LinearClamp, (p_curr + float2(1.0f, 0.0f)) * inv_q, 0.0f));
    sad += abs(PrevLumaQtr.SampleLevel(LinearClamp, (p_prev - float2(1.0f, 0.0f)) * inv_q, 0.0f)
             - CurrLumaQtr.SampleLevel(LinearClamp, (p_curr - float2(1.0f, 0.0f)) * inv_q, 0.0f));
    sad += abs(PrevLumaQtr.SampleLevel(LinearClamp, (p_prev + float2(0.0f, 1.0f)) * inv_q, 0.0f)
             - CurrLumaQtr.SampleLevel(LinearClamp, (p_curr + float2(0.0f, 1.0f)) * inv_q, 0.0f));
    sad += abs(PrevLumaQtr.SampleLevel(LinearClamp, (p_prev - float2(0.0f, 1.0f)) * inv_q, 0.0f)
             - CurrLumaQtr.SampleLevel(LinearClamp, (p_curr - float2(0.0f, 1.0f)) * inv_q, 0.0f));
    sad *= 0.2f;

    int2 ip_prev = ClampCoord(int2(floor(p_prev * raw_scale_from_q)), src_level_size);
    int2 ip_curr = ClampCoord(int2(floor(p_curr * raw_scale_from_q)), src_level_size);
    float2 vf_prev = float2(RawNvOfTex.Load(int3(ip_prev, 0))) * vec_to_full;
    float2 vb_curr = -float2(RawNvOfBwdTex.Load(int3(ip_curr, 0))) * vec_to_full;

    out_df = length(vf_prev - v_full);
    out_db = length(vb_curr - v_full);
    out_sad = sad;

    bool oob_p = (p_prev.x < 0.5f || p_prev.y < 0.5f || p_prev.x > float(dst_level_size.x) - 0.5f || p_prev.y > float(dst_level_size.y) - 0.5f);
    bool oob_c = (p_curr.x < 0.5f || p_curr.y < 0.5f || p_curr.x > float(dst_level_size.x) - 0.5f || p_curr.y > float(dst_level_size.y) - 0.5f);
    float oob_pen = (oob_p && oob_c) ? 0.15f : ((oob_p || oob_c) ? 0.008f : 0.0f);

    // At screen borders (one endpoint out of bounds), trust the in-bounds OFA vector rather than clamped SAD.
    float ep_support = (oob_p && !oob_c) ? out_db : ((oob_c && !oob_p) ? out_df : (min(out_df, out_db) + 0.15f * max(out_df, out_db)));
    return sad + oob_pen + 0.014f * min(ep_support, 14.0f) + 0.00015f * min(length(v_full), 16.0f);
}

float EvalPatchContrastQtr(int2 p)
{
    int2 pc = ClampCoord(p, dst_level_size);
    int2 pr = ClampCoord(p + int2( 1,  0), dst_level_size);
    int2 pl = ClampCoord(p + int2(-1,  0), dst_level_size);
    int2 pd = ClampCoord(p + int2( 0,  1), dst_level_size);
    int2 pu = ClampCoord(p + int2( 0, -1), dst_level_size);

    float c0 = CurrLumaQtr.Load(int3(pc, 0));
    float c1 = CurrLumaQtr.Load(int3(pr, 0));
    float c2 = CurrLumaQtr.Load(int3(pl, 0));
    float c3 = CurrLumaQtr.Load(int3(pd, 0));
    float c4 = CurrLumaQtr.Load(int3(pu, 0));
    float c_rng = max(max(c0, max(c1, c2)), max(c3, c4)) - min(min(c0, min(c1, c2)), min(c3, c4));

    float p0 = PrevLumaQtr.Load(int3(pc, 0));
    float p1 = PrevLumaQtr.Load(int3(pr, 0));
    float p2 = PrevLumaQtr.Load(int3(pl, 0));
    float p3 = PrevLumaQtr.Load(int3(pd, 0));
    float p4 = PrevLumaQtr.Load(int3(pu, 0));
    float p_rng = max(max(p0, max(p1, p2)), max(p3, p4)) - min(min(p0, min(p1, p2)), min(p3, p4));

    return max(c_rng, p_rng);
}

void TryCandidate(
    int2 p,
    float2 cand,
    float2 inv_q,
    float2 raw_scale_from_q,
    float vec_to_full,
    float extra_bias,
    inout float2 best_v,
    inout float best_cost,
    inout float best_sad,
    inout float best_df,
    inout float best_db)
{
    float sad = 0.0f;
    float df = 0.0f;
    float db = 0.0f;
    float cost = EvalMidpointCost(p, cand, inv_q, raw_scale_from_q, vec_to_full, sad, df, db) + extra_bias;
    if (cost < best_cost)
    {
        best_cost = cost;
        best_v = cand;
        best_sad = sad;
        best_df = df;
        best_db = db;
    }
}

float Median5(float a, float b, float c, float d, float e)
{
    float lo1 = min(a, b); float hi1 = max(a, b);
    float lo2 = min(c, d); float hi2 = max(c, d);
    float m1 = max(lo1, lo2);
    float m2 = min(hi1, hi2);
    float lo3 = min(m1, e); float hi3 = max(m1, e);
    return min(hi3, max(lo3, m2));
}

// Dispatched over dst_level_size (quarter-res flow_l1_).
// src_level_size is raw OFA flow size (quarter-res in full-res mode, eighth-res in half-res mode).
[numthreads(16, 16, 1)]
void CSResolveNvOfMidpoint(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    int2 p = int2(dtid.xy);
    float2 inv_q = 1.0f / float2(dst_level_size);
    float2 raw_scale_from_q = float2(src_level_size) * inv_q;
    float vec_to_full = ((_pad2 > 1.5f) ? 2.0f : 1.0f) * (1.0f / 32.0f);
    float2 rpos = (float2(p) + 0.5f) * raw_scale_from_q;
    int2 rp = ClampCoord(int2(floor(rpos)), src_level_size);

    float2 v_zero = float2(0.0f, 0.0f);
    float2 v_loc_f = float2(RawNvOfTex.Load(int3(rp, 0))) * vec_to_full;
    float2 v_loc_b = -float2(RawNvOfBwdTex.Load(int3(rp, 0))) * vec_to_full;

    float2 best_v = v_zero;
    float best_sad = 0.0f;
    float best_df = 0.0f;
    float best_db = 0.0f;
    float best_cost = EvalMidpointCost(p, v_zero, inv_q, raw_scale_from_q, vec_to_full, best_sad, best_df, best_db);
    float zero_sad = best_sad;
    // Restrict the zero-motion static-patch discount to structured static regions (e.g. HUD elements)
    // so low-contrast moving backgrounds with coherent OFA motion are not collapsed to v = 0.
    bool local_dir_agree = (length(v_loc_f) > 1.5f) &&
                           (length(v_loc_f - v_loc_b) < 2.0f + 0.12f * length(v_loc_f));
    if (best_sad < 0.004f && !local_dir_agree && EvalPatchContrastQtr(p) > 0.025f)
    {
        float ep_zero = min(best_df, best_db) + 0.15f * max(best_df, best_db);
        best_cost = min(best_cost, best_sad + 0.002f * min(ep_zero, 8.0f));
    }

    if (!SameFlowVec(v_loc_f, v_zero))
    {
        TryCandidate(p, v_loc_f, inv_q, raw_scale_from_q, vec_to_full, 0.0f, best_v, best_cost, best_sad, best_df, best_db);
    }
    if (!SameFlowVec(v_loc_b, v_zero) && !SameFlowVec(v_loc_b, v_loc_f))
    {
        TryCandidate(p, v_loc_b, inv_q, raw_scale_from_q, vec_to_full, 0.0f, best_v, best_cost, best_sad, best_df, best_db);
    }

    // In smooth regions where local forward/backward vectors agree and match cleanly, only probe
    // center splat (k=0) to avoid importing distant periodic-aliased vectors across large blocks.
    bool local_consistent = SameFlowVec(v_loc_f, v_loc_b) && best_df < 1.25f && best_db < 1.25f && best_sad < 0.020f;

    // In half-res OFA mode, a single raw OFA outlier spans 2x2 quarter-res blocks and can survive
    // quarter-res 3x3 median filtering. Evaluate the 5-tap raw-grid median and, near boundaries,
    // the quadrant-adjacent raw-grid neighbors to reject outliers and sharpen 8x8 block edges.
    if (_pad2 > 1.5f)
    {
        float2 fl = float2(RawNvOfTex.Load(int3(ClampCoord(rp + int2(-1,  0), src_level_size), 0))) * vec_to_full;
        float2 fr = float2(RawNvOfTex.Load(int3(ClampCoord(rp + int2( 1,  0), src_level_size), 0))) * vec_to_full;
        float2 fu = float2(RawNvOfTex.Load(int3(ClampCoord(rp + int2( 0, -1), src_level_size), 0))) * vec_to_full;
        float2 fd = float2(RawNvOfTex.Load(int3(ClampCoord(rp + int2( 0,  1), src_level_size), 0))) * vec_to_full;
        float2 v_med_f = float2(Median5(v_loc_f.x, fl.x, fr.x, fu.x, fd.x),
                                Median5(v_loc_f.y, fl.y, fr.y, fu.y, fd.y));
        if (!SameFlowVec(v_med_f, best_v) && !SameFlowVec(v_med_f, v_zero) && !SameFlowVec(v_med_f, v_loc_f))
        {
            TryCandidate(p, v_med_f, inv_q, raw_scale_from_q, vec_to_full, -0.002f, best_v, best_cost, best_sad, best_df, best_db);
        }

        float2 bl = -float2(RawNvOfBwdTex.Load(int3(ClampCoord(rp + int2(-1,  0), src_level_size), 0))) * vec_to_full;
        float2 br = -float2(RawNvOfBwdTex.Load(int3(ClampCoord(rp + int2( 1,  0), src_level_size), 0))) * vec_to_full;
        float2 bu = -float2(RawNvOfBwdTex.Load(int3(ClampCoord(rp + int2( 0, -1), src_level_size), 0))) * vec_to_full;
        float2 bd = -float2(RawNvOfBwdTex.Load(int3(ClampCoord(rp + int2( 0,  1), src_level_size), 0))) * vec_to_full;
        float2 v_med_b = float2(Median5(v_loc_b.x, bl.x, br.x, bu.x, bd.x),
                                Median5(v_loc_b.y, bl.y, br.y, bu.y, bd.y));
        if (!SameFlowVec(v_med_b, best_v) && !SameFlowVec(v_med_b, v_zero) && !SameFlowVec(v_med_b, v_loc_b))
        {
            TryCandidate(p, v_med_b, inv_q, raw_scale_from_q, vec_to_full, -0.002f, best_v, best_cost, best_sad, best_df, best_db);
        }

        if (!local_consistent)
        {
            float2 rfrac = rpos - (float2(rp) + 0.5f);
            float2 adj_fx = (rfrac.x >= 0.0f) ? fr : fl;
            float2 adj_fy = (rfrac.y >= 0.0f) ? fd : fu;
            float2 adj_bx = (rfrac.x >= 0.0f) ? br : bl;
            float2 adj_by = (rfrac.y >= 0.0f) ? bd : bu;
            if (!SameFlowVec(adj_fx, best_v) && !SameFlowVec(adj_fx, v_zero) && !SameFlowVec(adj_fx, v_loc_f))
            {
                TryCandidate(p, adj_fx, inv_q, raw_scale_from_q, vec_to_full, 0.003f, best_v, best_cost, best_sad, best_df, best_db);
            }
            if (!SameFlowVec(adj_fy, best_v) && !SameFlowVec(adj_fy, v_zero) && !SameFlowVec(adj_fy, v_loc_f) && !SameFlowVec(adj_fy, adj_fx))
            {
                TryCandidate(p, adj_fy, inv_q, raw_scale_from_q, vec_to_full, 0.003f, best_v, best_cost, best_sad, best_df, best_db);
            }
            if (!SameFlowVec(adj_bx, best_v) && !SameFlowVec(adj_bx, v_zero) && !SameFlowVec(adj_bx, v_loc_b) && !SameFlowVec(adj_bx, adj_fx))
            {
                TryCandidate(p, adj_bx, inv_q, raw_scale_from_q, vec_to_full, 0.003f, best_v, best_cost, best_sad, best_df, best_db);
            }
            if (!SameFlowVec(adj_by, best_v) && !SameFlowVec(adj_by, v_zero) && !SameFlowVec(adj_by, v_loc_b) && !SameFlowVec(adj_by, adj_fy) && !SameFlowVec(adj_by, adj_bx))
            {
                TryCandidate(p, adj_by, inv_q, raw_scale_from_q, vec_to_full, 0.003f, best_v, best_cost, best_sad, best_df, best_db);
            }
        }
    }

    int max_k = local_consistent ? 1 : 9;

    float2 prev_tested = v_loc_b;
    static const int2 kOffsets[9] = {
        int2( 0,  0),
        int2( 1,  0), int2(-1,  0), int2( 0,  1), int2( 0, -1),
        int2( 1,  1), int2(-1,  1), int2( 1, -1), int2(-1, -1)
    };
    for (int k = 0; k < max_k; ++k)
    {
        float nb_bias = (k == 0) ? 0.0f : 0.004f;
        int2 np = ClampCoord(rp + kOffsets[k], src_level_size);
        uint pf = SplatFwdTex.Load(int3(np, 0));
        if (pf != 0u)
        {
            int2 sp = ClampCoord(int2(int(pf & 0x7FFu), int((pf >> 11u) & 0x7FFu)), src_level_size);
            float2 vf = float2(RawNvOfTex.Load(int3(sp, 0))) * vec_to_full;
            if (!SameFlowVec(vf, best_v) && !SameFlowVec(vf, prev_tested) &&
                !SameFlowVec(vf, v_zero) && !SameFlowVec(vf, v_loc_f))
            {
                TryCandidate(p, vf, inv_q, raw_scale_from_q, vec_to_full, nb_bias, best_v, best_cost, best_sad, best_df, best_db);
                prev_tested = vf;
            }
        }
        uint pb = SplatBwdTex.Load(int3(np, 0));
        if (pb != 0u)
        {
            int2 sp = ClampCoord(int2(int(pb & 0x7FFu), int((pb >> 11u) & 0x7FFu)), src_level_size);
            float2 vb = -float2(RawNvOfBwdTex.Load(int3(sp, 0))) * vec_to_full;
            if (!SameFlowVec(vb, best_v) && !SameFlowVec(vb, prev_tested) &&
                !SameFlowVec(vb, v_zero) && !SameFlowVec(vb, v_loc_b))
            {
                TryCandidate(p, vb, inv_q, raw_scale_from_q, vec_to_full, nb_bias, best_v, best_cost, best_sad, best_df, best_db);
                prev_tested = vb;
            }
        }
    }

    OutFlowTex[dtid.xy] = best_v;

    // Forward-backward occlusion confidence at midpoint:
    // Prev occluded (trailing wake): best_df high, best_db low -> drop c_prev.
    // Curr occluded (leading zone): best_db high, best_df low -> drop c_curr.
    float tol = max(occ_thresh, 1.5f) + 0.10f * length(best_v);
    float c_prev = 1.0f;
    float c_curr = 1.0f;
    if (best_df > tol && best_df > best_db * 1.5f + 1.0f)
    {
        float w = saturate((best_df - tol) / max(tol * 0.5f, 1.0f));
        c_prev = lerp(1.0f, 0.05f, w);
    }
    else if (best_db > tol && best_db > best_df * 1.5f + 1.0f)
    {
        float w = saturate((best_db - tol) / max(tol * 0.5f, 1.0f));
        c_curr = lerp(1.0f, 0.05f, w);
    }

    // Joint reliability score: drops when BOTH forward and backward OFA disagree with best_v
    // or when motion compensation produces high photometric error against unwarped frame difference.
    float min_fb = min(best_df, best_db);
    float rel_fb = (length(best_v) > 2.0f) ? (1.0f - saturate((min_fb - tol) / max(tol * 1.2f, 2.5f))) : 1.0f;
    float rel_sad = 1.0f;
    if (c_prev > 0.35f && c_curr > 0.35f && length(best_v) > 2.0f &&
        (best_sad > 0.14f || (best_sad > 0.08f && best_sad > zero_sad * 0.85f)))
    {
        rel_sad = 1.0f - saturate((best_sad - 0.08f) / 0.12f);
    }
    float flow_rel = min(rel_fb, rel_sad);
    float2 q_pos = float2(p) + 0.5f;
    float2 q_prev = q_pos - 0.125f * best_v;
    float2 q_curr = q_pos + 0.125f * best_v;
    bool oob_p_best = (q_prev.x < 0.5f || q_prev.y < 0.5f || q_prev.x > float(dst_level_size.x) - 0.5f || q_prev.y > float(dst_level_size.y) - 0.5f);
    bool oob_c_best = (q_curr.x < 0.5f || q_curr.y < 0.5f || q_curr.x > float(dst_level_size.x) - 0.5f || q_curr.y > float(dst_level_size.y) - 0.5f);
    bool oob_both = oob_p_best && oob_c_best;
    if (oob_both)
    {
        flow_rel = 0.0f;
    }
    // Collapse untrackable interior outliers (neither forward nor backward OFA agrees and SAD fails)
    // to zero motion rather than emitting shredded mosaic blocks. Preserve one-sided border pan vectors.
    if (length(best_v) > 2.5f && (oob_both || (!oob_p_best && !oob_c_best && min_fb > tol * 1.25f && best_sad > 0.115f)))
    {
        OutFlowTex[dtid.xy] = v_zero;
        c_prev = 1.0f;
        c_curr = 1.0f;
        flow_rel = 0.0f;
    }
    OutOccTex[dtid.xy] = float4(c_prev, c_curr, flow_rel, 1.0f);
}
