#include <metal_stdlib>
using namespace metal;

struct FrameParams {
    uint2 full_size;
    uint2 src_level_size;
    uint2 dst_level_size;
    uint  pyramid_level;
    float alpha;
    float cut_mad_thresh;
    float occ_thresh;
    float hud_diff_thresh;
    float hud_edge_thresh;
    float cut_hist_thresh;
    uint  quality_mode;
    float flow_to_luma_scale;
    float _pad2;
};

struct FpsOverlayParams {
    uint2 target_size;
    uint2 box_origin;
    uint2 box_size;
    uint  char_count;
    uint  scale;
    uint4 packed_chars[3];
};

constexpr sampler kLinearClamp(coord::normalized, address::clamp_to_edge, filter::linear);

inline float Rec709Luma(float3 rgb) {
    return dot(rgb, float3(0.2126f, 0.7152f, 0.0722f));
}

inline uint2 ClampCoord(int2 p, uint2 size) {
    int2 clamped = clamp(p, int2(0, 0), int2(int(size.x) - 1, int(size.y) - 1));
    return uint2(clamped);
}

kernel void CSLumaHalf(
    texture2d<float, access::read> SrcColorTex [[texture(0)]],
    texture2d<float, access::write> OutLumaTex [[texture(1)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    int2 base = int2(dtid) * 2;
    float3 c00 = SrcColorTex.read(ClampCoord(base + int2(0, 0), params.src_level_size)).rgb;
    float3 c10 = SrcColorTex.read(ClampCoord(base + int2(1, 0), params.src_level_size)).rgb;
    float3 c01 = SrcColorTex.read(ClampCoord(base + int2(0, 1), params.src_level_size)).rgb;
    float3 c11 = SrcColorTex.read(ClampCoord(base + int2(1, 1), params.src_level_size)).rgb;

    float y = 0.25f * (Rec709Luma(c00) + Rec709Luma(c10) + Rec709Luma(c01) + Rec709Luma(c11));
    OutLumaTex.write(float4(y, 0.0f, 0.0f, 1.0f), dtid);
}

kernel void CSDownsample2x(
    texture2d<float, access::read> SrcLumaTex [[texture(0)]],
    texture2d<float, access::write> OutLumaTex [[texture(1)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    int2 base = int2(dtid) * 2;
    float y00 = SrcLumaTex.read(ClampCoord(base + int2(0, 0), params.src_level_size)).r;
    float y10 = SrcLumaTex.read(ClampCoord(base + int2(1, 0), params.src_level_size)).r;
    float y01 = SrcLumaTex.read(ClampCoord(base + int2(0, 1), params.src_level_size)).r;
    float y11 = SrcLumaTex.read(ClampCoord(base + int2(1, 1), params.src_level_size)).r;

    float y = 0.25f * (y00 + y10 + y01 + y11);
    OutLumaTex.write(float4(y, 0.0f, 0.0f, 1.0f), dtid);
}

kernel void CSSceneCut(
    texture2d<float, access::read> PrevCoarseTex [[texture(0)]],
    texture2d<float, access::read> CurrCoarseTex [[texture(1)]],
    device uint* CutFlagOut [[buffer(0)]],
    constant FrameParams& params [[buffer(1)]],
    uint gtid [[thread_index_in_threadgroup]])
{
    threadgroup float s_abs_sum[256];
    threadgroup atomic_uint s_hist_prev[64];
    threadgroup atomic_uint s_hist_curr[64];

    uint w = max(params.src_level_size.x, 1u);
    uint h = max(params.src_level_size.y, 1u);
    uint total = w * h;

    if (gtid < 64u) {
        atomic_store_explicit(&s_hist_prev[gtid], 0u, memory_order_relaxed);
        atomic_store_explicit(&s_hist_curr[gtid], 0u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    float local_sum = 0.0f;
    for (uint idx = gtid; idx < total; idx += 256u) {
        uint2 p = uint2(idx % w, idx / w);
        float a = PrevCoarseTex.read(p).r;
        float b = CurrCoarseTex.read(p).r;
        local_sum += abs(a - b);

        uint bin_a = min(uint(saturate(a) * 63.99f), 63u);
        uint bin_b = min(uint(saturate(b) * 63.99f), 63u);
        atomic_fetch_add_explicit(&s_hist_prev[bin_a], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&s_hist_curr[bin_b], 1u, memory_order_relaxed);
    }

    s_abs_sum[gtid] = local_sum;
    threadgroup_barrier(mem_flags::mem_threadgroup);

    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (gtid < stride) {
            s_abs_sum[gtid] += s_abs_sum[gtid + stride];
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }

    if (gtid == 0u) {
        float mad = s_abs_sum[0] / float(total);

        uint hist_abs = 0u;
        for (uint b = 0u; b < 64u; ++b) {
            uint pa = atomic_load_explicit(&s_hist_prev[b], memory_order_relaxed);
            uint pb = atomic_load_explicit(&s_hist_curr[b], memory_order_relaxed);
            hist_abs += (pa > pb) ? (pa - pb) : (pb - pa);
        }
        float hist_l1 = float(hist_abs) / float(2u * total);

        bool mad_cut = (mad > params.cut_mad_thresh);
        bool hist_cut = (hist_l1 > params.cut_hist_thresh) && (mad > 0.12f);
        CutFlagOut[0] = (mad_cut || hist_cut) ? 1u : 0u;
    }
}

inline float EvalPatchCost(
    texture2d<float, access::sample> PrevLumaTex,
    texture2d<float, access::sample> CurrLumaTex,
    float2 pos_lvl,
    float2 v_lvl,
    float2 inv_size)
{
    float cost = 0.0f;
    for (int oy = -2; oy <= 2; ++oy) {
        for (int ox = -2; ox <= 2; ++ox) {
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float l0 = PrevLumaTex.sample(kLinearClamp, uv_prev, level(0.0f)).r;
            float l1 = CurrLumaTex.sample(kLinearClamp, uv_curr, level(0.0f)).r;
            cost += abs(l0 - l1);
        }
    }
    return cost + 0.0005f * length(v_lvl);
}

inline float EvalPatchCostSparse5x5(
    texture2d<float, access::sample> PrevLumaTex,
    texture2d<float, access::sample> CurrLumaTex,
    float2 pos_lvl,
    float2 v_lvl,
    float2 inv_size)
{
    float cost = 0.0f;
    for (int oy = -2; oy <= 2; ++oy) {
        for (int ox = -2; ox <= 2; ++ox) {
            if (((ox + oy) & 1) != 0)
                continue;
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float l0 = PrevLumaTex.sample(kLinearClamp, uv_prev, level(0.0f)).r;
            float l1 = CurrLumaTex.sample(kLinearClamp, uv_curr, level(0.0f)).r;
            cost += abs(l0 - l1);
        }
    }
    return cost + 0.00025f * length(v_lvl);
}

kernel void CSFlowLevel(
    texture2d<float, access::sample> PrevLumaTex [[texture(0)]],
    texture2d<float, access::sample> CurrLumaTex [[texture(1)]],
    texture2d<float, access::sample> CoarseFlowTex [[texture(2)]],
    texture2d<float, access::write> OutFlowTex [[texture(3)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    float level_scale = float(1u << (params.pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(params.dst_level_size);
    float2 pos_lvl = float2(dtid) + 0.5f;

    float2 pred_lvl = float2(0.0f, 0.0f);
    if (params.pyramid_level < 3u) {
        pred_lvl = CoarseFlowTex.sample(kLinearClamp, pos_lvl * inv_size, level(0.0f)).xy / level_scale;
    }

    float2 best_v = float2(0.0f, 0.0f);
    float best_cost = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, best_v, inv_size);

    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            float2 cand = pred_lvl + float2(float(dx), float(dy));
            float c = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            if (c < best_cost) {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    float2 half_center = best_v;
    for (int hy = -1; hy <= 1; ++hy) {
        for (int hx = -1; hx <= 1; ++hx) {
            if (hx == 0 && hy == 0)
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            if (c < best_cost) {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    if (params.pyramid_level == 1u) {
        const float h = 0.25f;
        float cx_m = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_cost + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchCost(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_cost + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    float2 out_flow = best_v * level_scale;
    OutFlowTex.write(float4(out_flow.x, out_flow.y, 0.0f, 1.0f), dtid);
}

kernel void CSFlowLevelBalanced(
    texture2d<float, access::sample> PrevLumaTex [[texture(0)]],
    texture2d<float, access::sample> CurrLumaTex [[texture(1)]],
    texture2d<float, access::sample> CoarseFlowTex [[texture(2)]],
    texture2d<float, access::write> OutFlowTex [[texture(3)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    float level_scale = float(1u << (params.pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(params.dst_level_size);
    float2 pos_lvl = float2(dtid) + 0.5f;

    float2 pred_lvl = float2(0.0f, 0.0f);
    if (params.pyramid_level < 3u) {
        pred_lvl = CoarseFlowTex.sample(kLinearClamp, pos_lvl * inv_size, level(0.0f)).xy / level_scale;
    }

    float2 best_v = float2(0.0f, 0.0f);
    float best_cost = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, best_v, inv_size);

    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            float2 cand = pred_lvl + float2(float(dx), float(dy));
            float c = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            if (c < best_cost) {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    float2 half_center = best_v;
    for (int hy = -1; hy <= 1; ++hy) {
        for (int hx = -1; hx <= 1; ++hx) {
            if (hx == 0 && hy == 0)
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            if (c < best_cost) {
                best_cost = c;
                best_v = cand;
            }
        }
    }

    if (params.pyramid_level == 1u) {
        const float h = 0.25f;
        float cx_m = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_cost + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchCostSparse5x5(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_cost + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    float2 out_flow = best_v * level_scale;
    OutFlowTex.write(float4(out_flow.x, out_flow.y, 0.0f, 1.0f), dtid);
}

inline void Sort9(thread float a[9]) {
    for (int i = 0; i < 8; ++i) {
        for (int j = i + 1; j < 9; ++j) {
            if (a[j] < a[i]) {
                float tmp = a[i];
                a[i] = a[j];
                a[j] = tmp;
            }
        }
    }
}

kernel void CSFlowMedian(
    texture2d<float, access::read> FlowInTex [[texture(0)]],
    texture2d<float, access::write> OutFlowTex [[texture(1)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    float vx[9];
    float vy[9];
    int k = 0;
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            uint2 p = ClampCoord(int2(dtid) + int2(ox, oy), params.dst_level_size);
            float2 f = FlowInTex.read(p).xy;
            vx[k] = f.x;
            vy[k] = f.y;
            ++k;
        }
    }
    Sort9(vx);
    Sort9(vy);
    OutFlowTex.write(float4(vx[4], vy[4], 0.0f, 1.0f), dtid);
}

kernel void CSDisocclusion(
    texture2d<float, access::sample> PrevLumaQtr [[texture(0)]],
    texture2d<float, access::sample> CurrLumaQtr [[texture(1)]],
    texture2d<float, access::read> FlowQtr [[texture(2)]],
    texture2d<float, access::write> OutConfTex [[texture(3)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    int2 px = int2(dtid);
    float2 v_c = FlowQtr.read(dtid).xy;

    float max_jump = 0.0f;
    float best_div = 0.0f;
    float best_abs_div = 0.0f;

    for (int r = 1; r <= 4; ++r) {
        float2 v_l = FlowQtr.read(ClampCoord(px + int2(-r, 0), params.dst_level_size)).xy;
        float2 v_r = FlowQtr.read(ClampCoord(px + int2( r, 0), params.dst_level_size)).xy;
        float2 v_u = FlowQtr.read(ClampCoord(px + int2(0, -r), params.dst_level_size)).xy;
        float2 v_d = FlowQtr.read(ClampCoord(px + int2(0,  r), params.dst_level_size)).xy;

        float jump = max(
            max(length(v_l - v_c), length(v_r - v_c)),
            max(length(v_u - v_c), length(v_d - v_c))
        );
        max_jump = max(max_jump, jump);

        float div = (v_r.x - v_l.x) + (v_d.y - v_u.y);
        float abs_div = abs(div);
        if (abs_div > best_abs_div) {
            best_abs_div = abs_div;
            best_div = div;
        }
    }

    float2 inv_q = 1.0f / float2(params.dst_level_size);
    float2 pos = float2(px) + 0.5f;
    float scale_f = (params.flow_to_luma_scale > 0.0f) ? params.flow_to_luma_scale : 0.25f;
    float2 v_q = v_c * scale_f;

    float p_warp = PrevLumaQtr.sample(kLinearClamp, (pos - 0.5f * v_q) * inv_q, level(0.0f)).r;
    float c_warp = CurrLumaQtr.sample(kLinearClamp, (pos + 0.5f * v_q) * inv_q, level(0.0f)).r;
    float p_stay = PrevLumaQtr.sample(kLinearClamp, pos * inv_q, level(0.0f)).r;
    float c_stay = CurrLumaQtr.sample(kLinearClamp, pos * inv_q, level(0.0f)).r;

    float warp_err = abs(p_warp - c_warp);
    float occ_signal = max(max_jump / max(params.occ_thresh, 0.25f) - 1.0f, 0.0f);

    float c_prev = 1.0f;
    float c_curr = 1.0f;
    if (occ_signal > 0.0f && warp_err > 0.04f) {
        float w = saturate(occ_signal);
        if (best_div > 1.0f) {
            c_prev = mix(1.0f, 0.05f, w);
        } else if (best_div < -1.0f) {
            c_curr = mix(1.0f, 0.05f, w);
        } else {
            float err_prev_bias = abs(p_warp - c_stay);
            float err_curr_bias = abs(c_warp - p_stay);
            if (err_prev_bias < err_curr_bias)
                c_curr = mix(1.0f, 0.15f, w);
            else
                c_prev = mix(1.0f, 0.15f, w);
        }
    }

    OutConfTex.write(float4(c_prev, c_curr, 0.0f, 1.0f), dtid);
}

inline float MaxChannelDiff(float3 a, float3 b) {
    float3 d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}

inline bool IsTemporallyStatic(
    texture2d<float, access::read> FPrev2Tex,
    texture2d<float, access::read> FPrev1Tex,
    texture2d<float, access::read> FCurrTex,
    int2 p,
    uint2 full_size,
    float hud_diff_thresh)
{
    uint2 cp = ClampCoord(p, full_size);
    float3 c0 = FPrev2Tex.read(cp).rgb;
    float3 c1 = FPrev1Tex.read(cp).rgb;
    float3 c2 = FCurrTex.read(cp).rgb;
    return (MaxChannelDiff(c2, c1) < hud_diff_thresh) && (MaxChannelDiff(c1, c0) < hud_diff_thresh);
}

kernel void CSHudMask(
    texture2d<float, access::read> FPrev2Tex [[texture(0)]],
    texture2d<float, access::read> FPrev1Tex [[texture(1)]],
    texture2d<float, access::read> FCurrTex [[texture(2)]],
    texture2d<float, access::sample> FlowQtrTex [[texture(3)]],
    texture2d<float, access::write> OutHudMask [[texture(4)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.full_size.x || dtid.y >= params.full_size.y)
        return;

    int2 px = int2(dtid);
    if (!IsTemporallyStatic(FPrev2Tex, FPrev1Tex, FCurrTex, px, params.full_size, params.hud_diff_thresh)) {
        OutHudMask.write(float4(0.0f), dtid);
        return;
    }

    float yc  = Rec709Luma(FCurrTex.read(dtid).rgb);
    float y00 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2(-1, -1), params.full_size)).rgb);
    float y10 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 0, -1), params.full_size)).rgb);
    float y20 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 1, -1), params.full_size)).rgb);
    float y01 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2(-1,  0), params.full_size)).rgb);
    float y21 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 1,  0), params.full_size)).rgb);
    float y02 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2(-1,  1), params.full_size)).rgb);
    float y12 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 0,  1), params.full_size)).rgb);
    float y22 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 1,  1), params.full_size)).rgb);

    float gx = (-y00 + y20) + 2.0f * (-y01 + y21) + (-y02 + y22);
    float gy = (-y00 - 2.0f * y10 - y20) + (y02 + 2.0f * y12 + y22);
    float sobel = 0.25f * sqrt(gx * gx + gy * gy);
    float ridge = max(
        max(max(abs(yc - y10), abs(yc - y12)), max(abs(yc - y01), abs(yc - y21))),
        max(max(abs(yc - y00), abs(yc - y20)), max(abs(yc - y02), abs(yc - y22)))
    );
    float edge = max(sobel, ridge);

    if (edge < params.hud_edge_thresh) {
        OutHudMask.write(float4(0.0f), dtid);
        return;
    }

    float2 inv_full = 1.0f / float2(params.full_size);
    float2 uv = (float2(px) + 0.5f) * inv_full;
    const float2 ring[8] = {
        float2( 16.0f,   0.0f), float2(-16.0f,   0.0f),
        float2(  0.0f,  16.0f), float2(  0.0f, -16.0f),
        float2( 12.0f,  12.0f), float2(-12.0f,  12.0f),
        float2( 12.0f, -12.0f), float2(-12.0f, -12.0f)
    };

    float max_bg_motion = 0.0f;
    for (int i = 0; i < 8; ++i) {
        float2 v = FlowQtrTex.sample(kLinearClamp, uv + ring[i] * inv_full, level(0.0f)).xy;
        max_bg_motion = max(max_bg_motion, length(v));
    }

    OutHudMask.write(float4((max_bg_motion > 0.75f) ? 1.0f : 0.0f), dtid);
}

kernel void CSHudDilate(
    texture2d<float, access::read> FPrev2Tex [[texture(0)]],
    texture2d<float, access::read> FPrev1Tex [[texture(1)]],
    texture2d<float, access::read> FCurrTex [[texture(2)]],
    texture2d<float, access::read> HudSeedTex [[texture(3)]],
    texture2d<float, access::write> OutHudMask [[texture(4)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.full_size.x || dtid.y >= params.full_size.y)
        return;

    int2 px = int2(dtid);
    if (!IsTemporallyStatic(FPrev2Tex, FPrev1Tex, FCurrTex, px, params.full_size, params.hud_diff_thresh)) {
        OutHudMask.write(float4(0.0f), dtid);
        return;
    }

    if (HudSeedTex.read(dtid).r > 0.5f) {
        OutHudMask.write(float4(1.0f), dtid);
        return;
    }

    int radius = (params.quality_mode >= 2u) ? 2 : 3;
    float best = 0.0f;
    for (int oy = -radius; oy <= radius; ++oy) {
        for (int ox = -radius; ox <= radius; ++ox) {
            uint2 p = ClampCoord(px + int2(ox, oy), params.full_size);
            float s = HudSeedTex.read(p).r;
            if (s > 0.5f) {
                float dist = sqrt(float(ox * ox + oy * oy));
                float w = (dist <= 2.25f) ? 1.0f : saturate(1.0f - (dist - 2.25f) / 1.75f);
                best = max(best, w);
            }
        }
    }

    OutHudMask.write(float4(best), dtid);
}

inline float4 SampleCatmullRom5Tap(
    texture2d<float, access::sample> tex,
    float2 pos_px,
    uint2 tex_size)
{
    float2 inv_size = 1.0f / float2(tex_size);
    float2 sample_pos = pos_px;
    float2 tc = floor(sample_pos - 0.5f) + 0.5f;
    float2 f = sample_pos - tc;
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

    float4 result = float4(0.0f);
    result += tex.sample(kLinearClamp, float2(tc12.x, tc0.y),  level(0.0f)) * (w12.x * w0.y);
    result += tex.sample(kLinearClamp, float2(tc0.x,  tc12.y), level(0.0f)) * (w0.x  * w12.y);
    result += tex.sample(kLinearClamp, float2(tc12.x, tc12.y), level(0.0f)) * (w12.x * w12.y);
    result += tex.sample(kLinearClamp, float2(tc3.x,  tc12.y), level(0.0f)) * (w3.x  * w12.y);
    result += tex.sample(kLinearClamp, float2(tc12.x, tc3.y),  level(0.0f)) * (w12.x * w3.y);

    float norm = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
    return saturate(result / max(norm, 1e-5f));
}

kernel void CSWarpComposite(
    texture2d<float, access::sample> PrevTex [[texture(0)]],
    texture2d<float, access::sample> CurrTex [[texture(1)]],
    texture2d<float, access::sample> FlowTex [[texture(2)]],
    texture2d<float, access::sample> OccTex [[texture(3)]],
    texture2d<float, access::read> HudMaskTex [[texture(4)]],
    texture2d<float, access::write> OutTex [[texture(5)]],
    device const uint* CutFlag [[buffer(0)]],
    constant FrameParams& params [[buffer(1)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.full_size.x || dtid.y >= params.full_size.y)
        return;

    if (CutFlag[0] != 0u || params.alpha >= 0.999f) {
        OutTex.write(CurrTex.read(dtid), dtid);
        return;
    }

    if (params.alpha <= 0.001f) {
        OutTex.write(PrevTex.read(dtid), dtid);
        return;
    }

    float2 inv_full = 1.0f / float2(params.full_size);
    float2 pos = float2(dtid) + 0.5f;
    float2 uv = pos * inv_full;

    float2 v = FlowTex.sample(kLinearClamp, uv, level(0.0f)).xy;
    float2 conf = OccTex.sample(kLinearClamp, uv, level(0.0f)).xy;

    float4 c0;
    float4 c1;
    if (params.quality_mode >= 2u) {
        c0 = PrevTex.sample(kLinearClamp, (pos - params.alpha * v) * inv_full, level(0.0f));
        c1 = CurrTex.sample(kLinearClamp, (pos + (1.0f - params.alpha) * v) * inv_full, level(0.0f));
    } else {
        c0 = SampleCatmullRom5Tap(PrevTex, pos - params.alpha * v, params.full_size);
        c1 = SampleCatmullRom5Tap(CurrTex, pos + (1.0f - params.alpha) * v, params.full_size);
    }

    float w0 = (1.0f - params.alpha) * max(conf.x, 0.05f);
    float w1 = params.alpha * max(conf.y, 0.05f);
    float4 warped = (w0 * c0 + w1 * c1) / max(w0 + w1, 1e-5f);

    float hud = HudMaskTex.read(dtid).r;
    float4 ui_src = (params.alpha < 0.5f) ? PrevTex.read(dtid) : CurrTex.read(dtid);
    OutTex.write(mix(warped, ui_src, hud), dtid);
}

inline uint GlyphBits(uint ch) {
    if (ch >= 97u && ch <= 122u && ch != 109u && ch != 115u && ch != 120u)
        ch -= 32u;

    switch (ch) {
    case 48u: return 0x699996u;
    case 49u: return 0x262227u;
    case 50u: return 0x69248Fu;
    case 51u: return 0xE1611Eu;
    case 52u: return 0x99F111u;
    case 53u: return 0xF8E11Eu;
    case 54u: return 0x78E996u;
    case 55u: return 0xF12444u;
    case 56u: return 0x696996u;
    case 57u: return 0x69711Eu;
    case 65u: return 0x699F99u;
    case 66u: return 0xE9E99Eu;
    case 67u: return 0x788887u;
    case 68u: return 0xE9999Eu;
    case 69u: return 0xF8E88Fu;
    case 70u: return 0xF8E888u;
    case 71u: return 0x78B997u;
    case 72u: return 0x99F999u;
    case 73u: return 0xE4444Eu;
    case 74u: return 0x7222A4u;
    case 75u: return 0x9ACAA9u;
    case 76u: return 0x88888Fu;
    case 77u: return 0x9FF999u;
    case 78u: return 0x9DB999u;
    case 79u: return 0x699996u;
    case 80u: return 0xE99E88u;
    case 81u: return 0x699B61u;
    case 82u: return 0xE99EA9u;
    case 83u: return 0x78611Eu;
    case 84u: return 0xF44444u;
    case 85u: return 0x999996u;
    case 86u: return 0x999966u;
    case 87u: return 0x999FF9u;
    case 88u: return 0x996699u;
    case 89u: return 0x996222u;
    case 90u: return 0xF1248Fu;
    case 109u: return 0x00F999u;
    case 115u: return 0x07861Eu;
    case 120u: return 0x009669u;
    case 46u:  return 0x000004u;
    case 58u:  return 0x004040u;
    case 45u:  return 0x000E00u;
    case 62u:  return 0x084248u;
    case 47u:  return 0x112248u;
    case 124u: return 0x444444u;
    case 40u:  return 0x244442u;
    case 41u:  return 0x422224u;
    case 43u:  return 0x04E400u;
    case 37u:  return 0x912489u;
    default:   return 0u;
    }
}

inline uint ReadChar(constant FpsOverlayParams& params, uint idx) {
    uint vec_idx = idx >> 4u;
    uint word_idx = (idx >> 2u) & 3u;
    uint byte_idx = idx & 3u;
    uint4 v = params.packed_chars[vec_idx];
    uint word = (word_idx == 0u) ? v.x : ((word_idx == 1u) ? v.y : ((word_idx == 2u) ? v.z : v.w));
    return (word >> (byte_idx * 8u)) & 0xFFu;
}

kernel void CSFpsOverlay(
    texture2d<float, access::read_write> OutTex [[texture(0)]],
    constant FpsOverlayParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.box_size.x || dtid.y >= params.box_size.y)
        return;

    uint2 px = params.box_origin + dtid;
    if (px.x >= params.target_size.x || px.y >= params.target_size.y)
        return;

    float4 bg = OutTex.read(px);
    bool is_border = (dtid.x == 0u || dtid.y == 0u || dtid.x + 1u == params.box_size.x || dtid.y + 1u == params.box_size.y);

    float4 pill_color = is_border ? float4(0.24f, 0.56f, 0.85f, 1.0f) : float4(0.05f, 0.07f, 0.11f, 1.0f);
    float pill_alpha = is_border ? 0.85f : 0.78f;
    float3 out_rgb = mix(bg.rgb, pill_color.rgb, pill_alpha);

    uint s = max(params.scale, 1u);
    uint pad_x = 5u * s;
    uint pad_y = 3u * s;
    if (dtid.x >= pad_x && dtid.y >= pad_y) {
        uint lx = (dtid.x - pad_x) / s;
        uint ly = (dtid.y - pad_y) / s;
        uint char_idx = lx / 5u;
        uint gx = lx % 5u;
        if (char_idx < params.char_count && gx < 4u && ly < 6u) {
            uint ch = ReadChar(params, char_idx);
            uint bits = GlyphBits(ch);
            uint bit_pos = (5u - ly) * 4u + (3u - gx);
            if (((bits >> bit_pos) & 1u) != 0u) {
                float3 text_col = (char_idx < 3u) ? float3(0.45f, 0.85f, 1.0f) : float3(0.95f, 0.97f, 1.0f);
                out_rgb = text_col;
            }
        }
    }

    OutTex.write(float4(out_rgb, 1.0f), px);
}
