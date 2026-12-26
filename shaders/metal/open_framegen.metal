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

// Matching features: brightness plus a red-blue difference, so surfaces of equal brightness but
// different hue stay distinguishable.
inline float2 LumaChroma(float3 rgb) {
    return float2(Rec709Luma(rgb), 0.5f * (rgb.r - rgb.b));
}

inline float FeatureDiff(float2 a, float2 b) {
    float2 d = abs(a - b);
    return d.x + d.y;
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

    OutLumaTex.write(float4(LumaChroma(0.25f * (c00 + c10 + c01 + c11)), 0.0f, 1.0f), dtid);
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
    float2 y00 = SrcLumaTex.read(ClampCoord(base + int2(0, 0), params.src_level_size)).rg;
    float2 y10 = SrcLumaTex.read(ClampCoord(base + int2(1, 0), params.src_level_size)).rg;
    float2 y01 = SrcLumaTex.read(ClampCoord(base + int2(0, 1), params.src_level_size)).rg;
    float2 y11 = SrcLumaTex.read(ClampCoord(base + int2(1, 1), params.src_level_size)).rg;

    OutLumaTex.write(float4(0.25f * (y00 + y10 + y01 + y11), 0.0f, 1.0f), dtid);
}

kernel void CSSceneCut(
    texture2d<float, access::read> PrevCoarseTex [[texture(0)]],
    texture2d<float, access::read> CurrCoarseTex [[texture(1)]],
    device uint* CutFlagOut [[buffer(0)]],
    constant FrameParams& params [[buffer(1)]],
    uint gtid [[thread_index_in_threadgroup]])
{
    threadgroup float s_abs_sum[256];
    threadgroup float s_signed_sum[256];
    threadgroup atomic_uint s_big_jump;
    threadgroup atomic_uint s_hist_prev[64];
    threadgroup atomic_uint s_hist_curr[64];

    uint w = max(params.src_level_size.x, 1u);
    uint h = max(params.src_level_size.y, 1u);
    uint total = w * h;

    if (gtid == 0u) {
        atomic_store_explicit(&s_big_jump, 0u, memory_order_relaxed);
    }
    if (gtid < 64u) {
        atomic_store_explicit(&s_hist_prev[gtid], 0u, memory_order_relaxed);
        atomic_store_explicit(&s_hist_curr[gtid], 0u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    float local_sum = 0.0f;
    float local_signed = 0.0f;
    uint local_jumps = 0u;
    for (uint idx = gtid; idx < total; idx += 256u) {
        uint2 p = uint2(idx % w, idx / w);
        float a = PrevCoarseTex.read(p).r;
        float b = CurrCoarseTex.read(p).r;
        float signed_d = b - a;
        float abs_d = abs(signed_d);
        local_sum += abs_d;
        local_signed += signed_d;
        if (abs_d > 0.20f) {
            ++local_jumps;
        }

        uint bin_a = min(uint(saturate(a) * 63.99f), 63u);
        uint bin_b = min(uint(saturate(b) * 63.99f), 63u);
        atomic_fetch_add_explicit(&s_hist_prev[bin_a], 1u, memory_order_relaxed);
        atomic_fetch_add_explicit(&s_hist_curr[bin_b], 1u, memory_order_relaxed);
    }

    s_abs_sum[gtid] = local_sum;
    s_signed_sum[gtid] = local_signed;
    if (local_jumps > 0u) {
        atomic_fetch_add_explicit(&s_big_jump, local_jumps, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    for (uint stride = 128u; stride > 0u; stride >>= 1u) {
        if (gtid < stride) {
            s_abs_sum[gtid] += s_abs_sum[gtid + stride];
            s_signed_sum[gtid] += s_signed_sum[gtid + stride];
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }

    if (gtid == 0u) {
        float inv_total = 1.0f / float(total);
        float mad = s_abs_sum[0] * inv_total;
        float mean_shift = abs(s_signed_sum[0]) * inv_total;
        float big_jump_frac = float(atomic_load_explicit(&s_big_jump, memory_order_relaxed)) * inv_total;

        uint hist_abs = 0u;
        for (uint b = 0u; b < 64u; ++b) {
            uint pa = atomic_load_explicit(&s_hist_prev[b], memory_order_relaxed);
            uint pb = atomic_load_explicit(&s_hist_curr[b], memory_order_relaxed);
            hist_abs += (pa > pb) ? (pa - pb) : (pb - pa);
        }
        float hist_l1 = float(hist_abs) / float(2u * total);

        bool mad_cut = (mad > params.cut_mad_thresh);
        bool hist_cut = (hist_l1 > params.cut_hist_thresh) && (mad > 0.12f);
        bool flash_cut = (mean_shift > 0.135f) && (mad > 0.16f);
        bool spread_cut = (big_jump_frac > 0.45f) && (mad > 0.16f);
        CutFlagOut[0] = (mad_cut || hist_cut || flash_cut || spread_cut) ? 1u : 0u;
    }
}

inline bool SameFlowCand(float2 a, float2 b) {
    float2 d = a - b;
    return dot(d, d) < 0.0625f;
}

inline float EvalPatchSAD3x3(
    texture2d<float, access::sample> PrevLumaTex,
    texture2d<float, access::sample> CurrLumaTex,
    float2 pos_lvl,
    float2 v_lvl,
    float2 inv_size)
{
    float cost = 0.0f;
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float2 l0 = PrevLumaTex.sample(kLinearClamp, uv_prev, level(0.0f)).rg;
            float2 l1 = CurrLumaTex.sample(kLinearClamp, uv_curr, level(0.0f)).rg;
            cost += FeatureDiff(l0, l1);
        }
    }
    return cost;
}

inline float EvalPatchSAD17(
    texture2d<float, access::sample> PrevLumaTex,
    texture2d<float, access::sample> CurrLumaTex,
    float2 pos_lvl,
    float2 v_lvl,
    float2 inv_size)
{
    float cost = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, v_lvl, inv_size);
    const float2 kOuter[8] = {
        float2(-2.0f,  0.0f), float2( 2.0f,  0.0f),
        float2( 0.0f, -2.0f), float2( 0.0f,  2.0f),
        float2(-2.0f, -2.0f), float2( 2.0f, -2.0f),
        float2(-2.0f,  2.0f), float2( 2.0f,  2.0f)
    };
    for (int i = 0; i < 8; ++i) {
        float2 p = pos_lvl + kOuter[i];
        float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
        float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
        float2 l0 = PrevLumaTex.sample(kLinearClamp, uv_prev, level(0.0f)).rg;
        float2 l1 = CurrLumaTex.sample(kLinearClamp, uv_curr, level(0.0f)).rg;
        cost += FeatureDiff(l0, l1);
    }
    return cost;
}

// Every other point of a 5x5 patch: enough to rank far candidates.
inline float EvalPatchSparse(
    texture2d<float, access::sample> PrevLumaTex,
    texture2d<float, access::sample> CurrLumaTex,
    float2 pos_lvl,
    float2 v_lvl,
    float2 inv_size)
{
    float cost = 0.0f;
    for (int oy = -2; oy <= 2; oy += 2) {
        for (int ox = -2; ox <= 2; ox += 2) {
            float2 p = pos_lvl + float2(float(ox), float(oy));
            float2 uv_prev = (p - 0.5f * v_lvl) * inv_size;
            float2 uv_curr = (p + 0.5f * v_lvl) * inv_size;
            float2 l0 = PrevLumaTex.sample(kLinearClamp, uv_prev, level(0.0f)).rg;
            float2 l1 = CurrLumaTex.sample(kLinearClamp, uv_curr, level(0.0f)).rg;
            cost += FeatureDiff(l0, l1);
        }
    }
    return cost;
}

// Motion of the last frame at this place, in full-size pixels.
inline float2 LastMotion(texture2d<float, access::sample> LastFlowTex, float2 uv)
{
    uint2 size = uint2(LastFlowTex.get_width(), LastFlowTex.get_height());
    return LastFlowTex.read(ClampCoord(int2(floor(uv * float2(size))), size)).xy;
}

kernel void CSFlowLevel(
    texture2d<float, access::sample> PrevLumaTex [[texture(0)]],
    texture2d<float, access::sample> CurrLumaTex [[texture(1)]],
    texture2d<float, access::sample> CoarseFlowTex [[texture(2)]],
    texture2d<float, access::write> OutFlowTex [[texture(3)]],
    texture2d<float, access::sample> LastFlowTex [[texture(4)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    float level_scale = float(1u << (params.pyramid_level + 1u));
    float2 inv_size = 1.0f / float2(params.dst_level_size);
    float2 pos_lvl = float2(dtid) + 0.5f;

    if (params.pyramid_level >= 3u) {
        const float mag_reg = 0.0038f;
        float2 best_v = float2(0.0f, 0.0f);
        float best_cost = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v, inv_size);

        for (int sy = -1; sy <= 1; ++sy) {
            for (int sx = -1; sx <= 1; ++sx) {
                if (sx == 0 && sy == 0)
                    continue;
                float2 cand = 0.5f * float2(float(sx), float(sy));
                float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size) + mag_reg * length(cand);
                if (c < best_cost) {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }

        for (int dy = -2; dy <= 2; ++dy) {
            for (int dx = -2; dx <= 2; ++dx) {
                if (dx == 0 && dy == 0)
                    continue;
                float2 cand = float2(float(dx), float(dy));
                float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size) + mag_reg * length(cand);
                if (c < best_cost) {
                    best_cost = c;
                    best_v = cand;
                }
            }
        }

        float2 half_center = best_v;
        float best_sad = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v, inv_size);
        for (int hy = -1; hy <= 1; ++hy) {
            for (int hx = -1; hx <= 1; ++hx) {
                if (hx == 0 && hy == 0)
                    continue;
                float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
                float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size) + 0.0010f * length(cand);
                if (c < best_sad) {
                    best_sad = c;
                    best_v = cand;
                }
            }
        }

        // Fast motion: look up to 6 texels (96 px) away. A far match must be clearly better than the near
        // one, or repeating patterns would jump by a period. Where the near match is good, none can be.
        float far_limit = min(0.7f * best_sad, best_sad - 0.8f);
        if (far_limit > 0.0f) {
            float far_cost = 1e9f;
            float2 far_center = float2(0.0f, 0.0f);
            for (int fy = -6; fy <= 6; ++fy) {
                for (int fx = -6; fx <= 6; ++fx) {
                    if (max(abs(fx), abs(fy)) <= 2)
                        continue;
                    float2 cand = float2(float(fx), float(fy));
                    float c = EvalPatchSparse(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size) + mag_reg * length(cand);
                    if (c < far_cost) {
                        far_cost = c;
                        far_center = cand;
                    }
                }
            }

            best_sad = far_limit;
            for (int ry = -1; ry <= 1; ++ry) {
                for (int rx = -1; rx <= 1; ++rx) {
                    float2 cand = far_center + 0.5f * float2(float(rx), float(ry));
                    float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
                    if (c < best_sad) {
                        best_sad = c;
                        best_v = cand;
                    }
                }
            }
        }

        float2 out_flow = best_v * level_scale;
        OutFlowTex.write(float4(out_flow.x, out_flow.y, 0.0f, 1.0f), dtid);
        return;
    }

    uint2 csize = uint2(max(CoarseFlowTex.get_width(), 1u), max(CoarseFlowTex.get_height(), 1u));
    int2 c_base = int2(ClampCoord(int2(floor(pos_lvl * inv_size * float2(csize))), csize));

    float2 pred_center = CoarseFlowTex.read(uint2(c_base)).xy / level_scale;
    // Four direct neighbours. The 1/8 level adds four from three texels (48 px) away, so a good vector can
    // reach a spot where the coarse search found a lookalike.
    const int2 kNear[8] = {
        int2(-1,  0), int2( 1,  0), int2( 0, -1), int2( 0,  1),
        int2(-3,  0), int2( 3,  0), int2( 0, -3), int2( 0,  3)
    };
    const int num_cands = (params.pyramid_level == 2u) ? 10 : 6;
    float2 cands[10];
    cands[0] = float2(0.0f, 0.0f);
    cands[1] = pred_center;
    for (int n = 0; n < 8; ++n)
        cands[n + 2] = CoarseFlowTex.read(ClampCoord(c_base + kNear[n], csize)).xy / level_scale;

    const float mag_reg = (params.pyramid_level == 2u) ? 0.0012f : 0.0002f;
    const float smooth_reg = (params.pyramid_level == 2u) ? 0.0008f : 0.0002f;

    float2 best_v = cands[0];
    float best_sad = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v, inv_size);  // without the penalties
    float best_cost = best_sad + smooth_reg * length(best_v - pred_center);

    for (int i = 1; i < num_cands; ++i) {
        bool dup = false;
        for (int j = 0; j < i; ++j) {
            if (SameFlowCand(cands[i], cands[j]))
                dup = true;
        }
        if (!dup) {
            float sad = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cands[i], inv_size);
            float c = sad
                    + mag_reg * length(cands[i])
                    + smooth_reg * length(cands[i] - pred_center);
            if (c < best_cost) {
                best_cost = c;
                best_sad = sad;
                best_v = cands[i];
            }
        }
    }

    if (params.pyramid_level == 2u && dot(best_v, best_v) > 2.25f) {
        const float2 kZeroProbe[4] = {
            float2( 1.0f,  0.0f), float2(-1.0f,  0.0f),
            float2( 0.0f,  1.0f), float2( 0.0f, -1.0f)
        };
        for (int k = 0; k < 4; ++k) {
            float sad = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, kZeroProbe[k], inv_size);
            float c = sad + mag_reg * length(kZeroProbe[k]);
            if (c < best_cost) {
                best_cost = c;
                best_sad = sad;
                best_v = kZeroProbe[k];
            }
        }
    }

    // A near-perfect match can't be improved: open sky, or a scene that stands still. 0.08 is the sum over all 17 points.
    if (params.pyramid_level == 1u && best_sad < 0.08f) {
        // Most motion goes on from one frame to the next. Try the last frame's motion here and 48 px around, both at the
        // place itself (camera) and where its content came from (objects). It must be clearly better than the search
        // result: an old vector that matches only by chance would otherwise keep itself alive.
        const float2 kAround[5] = {
            float2(0.0f, 0.0f), float2(48.0f, 0.0f), float2(-48.0f, 0.0f), float2(0.0f, 48.0f), float2(0.0f, -48.0f)
        };
        float2 uv = pos_lvl * inv_size;
        float2 to_uv = 1.0f / float2(params.full_size);
        bool from_last = false;
        float last_limit = min(0.9f * best_sad, best_sad - 0.15f);
        for (int t = 0; t < 5; ++t) {
            float2 at = uv + kAround[t] * to_uv;
            float2 last = LastMotion(LastFlowTex, at);
            for (int u = 0; u < 2; ++u) {
                float2 cand = ((u == 0) ? last : LastMotion(LastFlowTex, at - last * to_uv)) / level_scale;
                float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
                if (c < last_limit) {
                    last_limit = c;
                    best_sad = c;
                    best_v = cand;
                    from_last = true;
                }
            }
        }
        if (from_last) {
            float2 last_center = best_v;
            for (uint q = 0u; q < 8u; ++q) {
                uint k = (q < 4u) ? q : q + 1u;
                float2 cand = last_center + 0.5f * float2(float(k % 3u) - 1.0f, float(k / 3u) - 1.0f);
                float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
                if (c < best_sad) {
                    best_sad = c;
                    best_v = cand;
                }
            }
        }

        OutFlowTex.write(float4(best_v * level_scale, 0.0f, 1.0f), dtid);
        return;
    }

    float2 search_center = best_v;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            // The finest level skips the diagonals: the steps below make up for nearly all of it.
            if ((dx == 0 && dy == 0) || (params.pyramid_level == 1u && dx != 0 && dy != 0))
                continue;
            float2 cand = search_center + float2(float(dx), float(dy));
            float sad = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            float c = sad
                    + mag_reg * length(cand)
                    + smooth_reg * length(cand - search_center);
            if (c < best_cost) {
                best_cost = c;
                best_sad = sad;
                best_v = cand;
            }
        }
    }

    float2 half_center = best_v;
    for (int hy = -1; hy <= 1; ++hy) {
        for (int hx = -1; hx <= 1; ++hx) {
            // The finest level skips the diagonals, which gained nothing measurable there.
            if ((hx == 0 && hy == 0) || (params.pyramid_level == 1u && hx != 0 && hy != 0))
                continue;
            float2 cand = half_center + 0.5f * float2(float(hx), float(hy));
            float c = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            if (c < best_sad) {
                best_sad = c;
                best_v = cand;
            }
        }
    }

    if (params.pyramid_level == 1u) {
        const float h = 0.25f;
        float cx_m = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_sad + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchSAD17(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_sad + cy_p);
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

    uint2 csize = uint2(max(CoarseFlowTex.get_width(), 1u), max(CoarseFlowTex.get_height(), 1u));
    int2 c_base = int2(ClampCoord(int2(floor(pos_lvl * inv_size * float2(csize))), csize));

    float2 pred_center = CoarseFlowTex.read(uint2(c_base)).xy / level_scale;
    float2 cands[6];
    cands[0] = float2(0.0f, 0.0f);
    cands[1] = pred_center;
    cands[2] = CoarseFlowTex.read(ClampCoord(c_base + int2(-1,  0), csize)).xy / level_scale;
    cands[3] = CoarseFlowTex.read(ClampCoord(c_base + int2( 1,  0), csize)).xy / level_scale;
    cands[4] = CoarseFlowTex.read(ClampCoord(c_base + int2( 0, -1), csize)).xy / level_scale;
    cands[5] = CoarseFlowTex.read(ClampCoord(c_base + int2( 0,  1), csize)).xy / level_scale;

    const float mag_reg = 0.0005f;
    const float smooth_reg = 0.0010f;

    float2 best_v = cands[0];
    float best_sad = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, best_v, inv_size);  // without the penalties
    float best_cost = best_sad + smooth_reg * length(best_v - pred_center);

    for (int i = 1; i < 6; ++i) {
        bool dup = false;
        for (int j = 0; j < i; ++j) {
            if (SameFlowCand(cands[i], cands[j]))
                dup = true;
        }
        if (!dup) {
            float sad = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, cands[i], inv_size);
            float c = sad
                    + mag_reg * length(cands[i])
                    + smooth_reg * length(cands[i] - pred_center);
            if (c < best_cost) {
                best_cost = c;
                best_sad = sad;
                best_v = cands[i];
            }
        }
    }

    float2 search_center = best_v;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if ((dx == 0) == (dy == 0))  // 4 directions: the half-texel step makes up for the diagonals
                continue;
            float2 cand = search_center + float2(float(dx), float(dy));
            float sad = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
            float c = sad
                    + mag_reg * length(cand)
                    + smooth_reg * length(cand - search_center);
            if (c < best_cost) {
                best_cost = c;
                best_sad = sad;
                best_v = cand;
            }
        }
    }

    float2 half_center = best_v;
    const float2 kHalfDiamond[4] = {
        float2( 0.5f,  0.0f), float2(-0.5f,  0.0f),
        float2( 0.0f,  0.5f), float2( 0.0f, -0.5f)
    };
    for (int k = 0; k < 4; ++k) {
        float2 cand = half_center + kHalfDiamond[k];
        float c = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, cand, inv_size);
        if (c < best_sad) {
            best_sad = c;
            best_v = cand;
        }
    }

    if (params.pyramid_level == 1u) {
        const float h = 0.25f;
        float cx_m = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(h, 0.0f), inv_size);
        float cx_p = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(h, 0.0f), inv_size);
        float dx_den = 2.0f * (cx_m - 2.0f * best_sad + cx_p);
        float dx_sub = (dx_den > 1e-5f) ? clamp((cx_m - cx_p) / dx_den, -1.0f, 1.0f) * h : 0.0f;

        float cy_m = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, best_v - float2(0.0f, h), inv_size);
        float cy_p = EvalPatchSAD3x3(PrevLumaTex, CurrLumaTex, pos_lvl, best_v + float2(0.0f, h), inv_size);
        float dy_den = 2.0f * (cy_m - 2.0f * best_sad + cy_p);
        float dy_sub = (dy_den > 1e-5f) ? clamp((cy_m - cy_p) / dy_den, -1.0f, 1.0f) * h : 0.0f;

        best_v += float2(dx_sub, dy_sub);
    }

    float2 out_flow = best_v * level_scale;
    OutFlowTex.write(float4(out_flow.x, out_flow.y, 0.0f, 1.0f), dtid);
}

inline void CmpSwap(thread float& a, thread float& b) {
    float lo = min(a, b);
    float hi = max(a, b);
    a = lo;
    b = hi;
}

inline float Median9(thread float a[9]) {
    CmpSwap(a[1], a[2]); CmpSwap(a[4], a[5]); CmpSwap(a[7], a[8]);
    CmpSwap(a[0], a[1]); CmpSwap(a[3], a[4]); CmpSwap(a[6], a[7]);
    CmpSwap(a[1], a[2]); CmpSwap(a[4], a[5]); CmpSwap(a[7], a[8]);
    CmpSwap(a[0], a[3]); CmpSwap(a[3], a[6]);
    CmpSwap(a[5], a[8]); CmpSwap(a[2], a[5]);
    CmpSwap(a[4], a[7]); CmpSwap(a[1], a[4]); CmpSwap(a[4], a[7]);
    CmpSwap(a[2], a[4]); CmpSwap(a[4], a[6]); CmpSwap(a[2], a[4]);
    return a[4];
}

kernel void CSFlowMedian(
    texture2d<float, access::read> FlowInTex [[texture(0)]],
    texture2d<float, access::write> OutFlowTex [[texture(1)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    const float kSpatialW[9] = {
        0.5f, 1.0f, 0.5f,
        1.0f, 1.0f, 1.0f,
        0.5f, 1.0f, 0.5f
    };

    float2 fv[9];
    float vx[9];
    float vy[9];
    int k = 0;
    for (int oy = -1; oy <= 1; ++oy) {
        for (int ox = -1; ox <= 1; ++ox) {
            uint2 p = ClampCoord(int2(dtid) + int2(ox, oy), params.dst_level_size);
            float2 f = FlowInTex.read(p).xy;
            fv[k] = f;
            vx[k] = f.x;
            vy[k] = f.y;
            ++k;
        }
    }
    float2 f_med = float2(Median9(vx), Median9(vy));
    float2 acc = float2(0.0f, 0.0f);
    float w_sum = 0.0f;
    for (int i = 0; i < 9; ++i) {
        float2 d = fv[i] - f_med;
        float w = kSpatialW[i] * exp(-dot(d, d) / 12.5f);
        acc += fv[i] * w;
        w_sum += w;
    }
    float2 out_f = (w_sum > 1e-4f) ? (acc / w_sum) : f_med;
    OutFlowTex.write(float4(out_f, 0.0f, 1.0f), dtid);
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
    float chaos_jump = 0.0f;
    float confetti_score = 0.0f;
    float min_dn_r2 = 1e9f;
    float chaos3_score = 0.0f;

    for (int r = 1; r <= 4; ++r) {
        float2 v_l = FlowQtr.read(ClampCoord(px + int2(-r, 0), params.dst_level_size)).xy;
        float2 v_r = FlowQtr.read(ClampCoord(px + int2( r, 0), params.dst_level_size)).xy;
        float2 v_u = FlowQtr.read(ClampCoord(px + int2(0, -r), params.dst_level_size)).xy;
        float2 v_d = FlowQtr.read(ClampCoord(px + int2(0,  r), params.dst_level_size)).xy;

        if (r <= 2) {
            float jx = length(v_l - v_r);
            float jy = length(v_u - v_d);
            chaos_jump = max(chaos_jump, max(jx, jy));
            float diag1 = max(length(v_l - v_u), length(v_r - v_d));
            float diag2 = max(length(v_l - v_d), length(v_r - v_u));
            float c_r = min(min(jx, jy), min(diag1, diag2));
            confetti_score = max(confetti_score, c_r);
            if (r == 2) {
                min_dn_r2 = min(
                    min(length(v_l - v_c), length(v_r - v_c)),
                    min(length(v_u - v_c), length(v_d - v_c)));
            }
        }
        if (r == 2 || (r == 4 && params.dst_level_size.x >= 200u)) {
            float2 ba = v_l;
            float2 bb = v_r;
            float max_d = length(v_l - v_r);
            float d_ud = length(v_u - v_d);
            if (d_ud > max_d) { max_d = d_ud; ba = v_u; bb = v_d; }
            float d_lu = length(v_l - v_u);
            if (d_lu > max_d) { max_d = d_lu; ba = v_l; bb = v_u; }
            float d_ld = length(v_l - v_d);
            if (d_ld > max_d) { max_d = d_ld; ba = v_l; bb = v_d; }
            float d_ru = length(v_r - v_u);
            if (d_ru > max_d) { max_d = d_ru; ba = v_r; bb = v_u; }
            float d_rd = length(v_r - v_d);
            if (d_rd > max_d) { max_d = d_rd; ba = v_r; bb = v_d; }

            float2 ab = bb - ba;
            float inv_ab2 = 1.0f / max(dot(ab, ab), 1e-4f);
            float rc = length(v_c - (ba + saturate(dot(v_c - ba, ab) * inv_ab2) * ab));
            float rl = length(v_l - (ba + saturate(dot(v_l - ba, ab) * inv_ab2) * ab));
            float rr = length(v_r - (ba + saturate(dot(v_r - ba, ab) * inv_ab2) * ab));
            float ru = length(v_u - (ba + saturate(dot(v_u - ba, ab) * inv_ab2) * ab));
            float rd = length(v_d - (ba + saturate(dot(v_d - ba, ab) * inv_ab2) * ab));
            chaos3_score = max(chaos3_score, max(rc, max(max(rl, rr), max(ru, rd))));
        }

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
    float stay_err = abs(p_stay - c_stay);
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

    float chaos_tol = max(params.occ_thresh * 1.4f, 4.0f);
    float chaos3_tol = max(params.occ_thresh * 2.2f, 7.5f);
    float rel_confetti = 1.0f;
    if (confetti_score > chaos_tol && min_dn_r2 > 2.0f && (warp_err > 0.035f || chaos_jump > chaos_tol * 1.6f)) {
        rel_confetti = 1.0f - saturate((confetti_score - chaos_tol) / max(chaos_tol * 0.7f, 2.5f));
    }
    if (chaos3_score > chaos3_tol && (warp_err > 0.040f || chaos3_score > chaos3_tol * 1.5f)) {
        float rel_c3 = 1.0f - saturate((chaos3_score - chaos3_tol) / max(chaos3_tol * 0.6f, 3.0f));
        rel_confetti = min(rel_confetti, rel_c3);
    }

    float flow_rel = rel_confetti;
    if (c_prev > 0.35f && c_curr > 0.35f && length(v_c) > 2.0f) {
        float rel_warp = 1.0f;
        if (warp_err > 0.24f || (warp_err > 0.14f && warp_err > stay_err * 1.10f)) {
            rel_warp = 1.0f - saturate((warp_err - 0.14f) / 0.16f);
        }
        float rel_chaos = 1.0f;
        if (chaos_jump > params.occ_thresh * 3.0f && warp_err > 0.05f) {
            rel_chaos = 1.0f - saturate((chaos_jump - params.occ_thresh * 3.0f) / max(params.occ_thresh * 2.5f, 5.0f));
        }
        flow_rel = min(flow_rel, min(rel_warp, rel_chaos));
    }

    OutConfTex.write(float4(c_prev, c_curr, flow_rel, rel_confetti), dtid);
}

// The flags above judge single texels. In fast fights the motion of a whole area can be noise, and deciding pixel by pixel
// then leaves shards. The two passes below find such areas, and the warp mixes both frames there instead.

// Pass 1: how bad the motion is in each 16x16 px cell, from 4 points.
// src_level_size is the size of the flow texture, dst_level_size the number of cells.
kernel void CSMotionCells(
    texture2d<float, access::sample> PrevLumaQtr [[texture(0)]],
    texture2d<float, access::sample> CurrLumaQtr [[texture(1)]],
    texture2d<float, access::read> FlowQtr [[texture(2)]],
    texture2d<float, access::write> OutCellTex [[texture(3)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    float2 fsize = float2(params.full_size);
    float2 inv_full = 1.0f / fsize;
    float2 to_flow = float2(params.src_level_size) * inv_full;
    int reach = max(1, int(8.0f * to_flow.x + 0.5f));  // 8 px
    float bad = 0.0f;
    float2 v_sum = float2(0.0f);

    for (int k = 0; k < 4; ++k) {
        float2 pos = float2(dtid) * 16.0f + float2((k & 1) ? 12.0f : 4.0f, (k & 2) ? 12.0f : 4.0f);
        int2 p = int2(ClampCoord(int2(pos * to_flow), params.src_level_size));
        float2 v = FlowQtr.read(uint2(p)).xy;

        // The frames still differ after moving, and moving did not clearly help.
        float2 p0 = pos - 0.5f * v;
        float2 p1 = pos + 0.5f * v;
        float moved = abs(PrevLumaQtr.sample(kLinearClamp, p0 * inv_full, level(0.0f)).r
                        - CurrLumaQtr.sample(kLinearClamp, p1 * inv_full, level(0.0f)).r);
        float still = abs(PrevLumaQtr.sample(kLinearClamp, pos * inv_full, level(0.0f)).r
                        - CurrLumaQtr.sample(kLinearClamp, pos * inv_full, level(0.0f)).r);
        bool inside = all(p0 >= 0.0f) && all(p1 >= 0.0f) && all(p0 <= fsize) && all(p1 <= fsize);
        float mismatch = inside
            ? saturate((moved - 0.05f) / 0.05f) * saturate((moved / max(still, 0.001f) - 0.30f) / 0.40f)
            : 0.0f;

        // Three or more motions around one point. A clean edge between two objects has only two.
        float2 l = FlowQtr.read(ClampCoord(p + int2(-reach, 0), params.src_level_size)).xy;
        float2 r = FlowQtr.read(ClampCoord(p + int2( reach, 0), params.src_level_size)).xy;
        float2 u = FlowQtr.read(ClampCoord(p + int2(0, -reach), params.src_level_size)).xy;
        float2 d = FlowQtr.read(ClampCoord(p + int2(0,  reach), params.src_level_size)).xy;
        float chaos = min(
            min(length(l - r), length(u - d)),
            min(max(length(l - u), length(r - d)), max(length(l - d), length(r - u))));

        float b = max(mismatch, saturate((chaos - 8.0f) / 12.0f));
        bad += b;
        v_sum += v * (1.0f - b);
    }
    // Sum of the trusted vectors, how bad the cell is, and how many vectors were trusted
    OutCellTex.write(float4(v_sum, 0.25f * bad, 4.0f - bad), dtid);
}

// Pass 2: average over 5x5 cells (80x80 px), so that thin wakes and single edges don't count.
kernel void CSMotionRegions(
    texture2d<float, access::sample> PrevLumaQtr [[texture(0)]],
    texture2d<float, access::sample> CurrLumaQtr [[texture(1)]],
    texture2d<float, access::read> CellTex [[texture(2)]],
    texture2d<float, access::write> OutCellTex [[texture(3)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.dst_level_size.x || dtid.y >= params.dst_level_size.y)
        return;

    float sum = 0.0f;
    for (int y = -2; y <= 2; ++y) {
        for (int x = -2; x <= 2; ++x)
            sum += CellTex.read(ClampCoord(int2(dtid) + int2(x, y), params.dst_level_size)).z;
    }
    float region = saturate((sum / 25.0f - 0.15f) / 0.20f);
    if (region <= 0.0f) {
        OutCellTex.write(float4(0.0f), dtid);
        return;
    }

    // The motion around the area, about 400 px wide: a mean of the trusted vectors that drops outliers step by step.
    float2 v = float2(0.0f);
    float limit = 1e6f;
    for (int it = 0; it < 4; ++it) {
        float3 acc = float3(0.0f);
        for (int j = -6; j <= 6; ++j) {
            for (int i = -6; i <= 6; ++i) {
                float4 c = CellTex.read(ClampCoord(int2(dtid) + int2(i, j) * 2, params.dst_level_size));
                float2 d = c.xy / max(c.w, 0.01f) - v;
                acc += float3(c.xy, c.w) / (1.0f + dot(d, d) / limit);
            }
        }
        v = acc.xy / max(acc.z, 0.01f);
        limit = (it == 0) ? 1600.0f : 100.0f;
    }

    // Use it only where it lines the two frames up better than leaving them in place.
    float2 inv_full = 1.0f / float2(params.full_size);
    float moved = 0.0f;
    float still = 0.0f;
    for (uint n = 0u; n < 49u; ++n) {
        float2 pos = (float2(dtid) + 0.5f + (float2(float(n % 7u), float(n / 7u)) - 3.0f) * 0.7f) * 16.0f;
        float2 p0 = (pos - 0.5f * v) * inv_full;
        float2 p1 = (pos + 0.5f * v) * inv_full;
        moved += abs(PrevLumaQtr.sample(kLinearClamp, p0, level(0.0f)).r - CurrLumaQtr.sample(kLinearClamp, p1, level(0.0f)).r);
        still += abs(PrevLumaQtr.sample(kLinearClamp, pos * inv_full, level(0.0f)).r
                   - CurrLumaQtr.sample(kLinearClamp, pos * inv_full, level(0.0f)).r);
    }
    float use_v = saturate((1.05f - moved / max(still, 0.05f)) / 0.20f);
    // Weighted by trust, so that neighbours without a usable motion don't shorten it when the warp interpolates.
    OutCellTex.write(float4(v * use_v, region, use_v), dtid);
}

inline float MaxChannelDiff(float3 a, float3 b) {
    float3 d = abs(a - b);
    return max(d.r, max(d.g, d.b));
}

inline bool IsTemporallyStatic(
    texture2d<float, access::sample> FPrev2Tex,
    texture2d<float, access::sample> FPrev1Tex,
    texture2d<float, access::sample> FCurrTex,
    int2 p,
    uint2 full_size,
    float hud_diff_thresh,
    thread float3& out_c2)
{
    uint2 cp = ClampCoord(p, full_size);
    float3 c0 = FPrev2Tex.read(cp).rgb;
    float3 c1 = FPrev1Tex.read(cp).rgb;
    float3 c2 = FCurrTex.read(cp).rgb;
    out_c2 = c2;
    return (MaxChannelDiff(c2, c1) < hud_diff_thresh) && (MaxChannelDiff(c1, c0) < hud_diff_thresh);
}

inline float AxialRidge4(
    texture2d<float, access::sample> tex,
    int2 px,
    uint2 full_size)
{
    float yc = Rec709Luma(tex.read(ClampCoord(px, full_size)).rgb);
    float yl = Rec709Luma(tex.read(ClampCoord(px + int2(-1,  0), full_size)).rgb);
    float yr = Rec709Luma(tex.read(ClampCoord(px + int2( 1,  0), full_size)).rgb);
    float yu = Rec709Luma(tex.read(ClampCoord(px + int2( 0, -1), full_size)).rgb);
    float yd = Rec709Luma(tex.read(ClampCoord(px + int2( 0,  1), full_size)).rgb);
    return max(max(abs(yc - yl), abs(yc - yr)), max(abs(yc - yu), abs(yc - yd)));
}

inline float2 LumaGrad(texture2d<float, access::sample> tex, int2 px, uint2 full_size) {
    float yl = Rec709Luma(tex.read(ClampCoord(px + int2(-1,  0), full_size)).rgb);
    float yr = Rec709Luma(tex.read(ClampCoord(px + int2( 1,  0), full_size)).rgb);
    float yu = Rec709Luma(tex.read(ClampCoord(px + int2( 0, -1), full_size)).rgb);
    float yd = Rec709Luma(tex.read(ClampCoord(px + int2( 0,  1), full_size)).rgb);
    return float2(yr - yl, yd - yu);
}

constant float kSeeThroughTolerance = 0.35f;  // of the edge's own strength
constant float kSeeThroughMinMotion = 2.0f;   // px; slow scenery edges can look fixed

// See-through HUD (outlines, labels, round buttons) changes colour with the scene behind it, but its edges keep their
// place, direction and strength. Moving scenery does not do that for three frames in a row.
inline bool IsSeeThroughHudEdge(
    texture2d<float, access::sample> FPrev2Tex, texture2d<float, access::sample> FPrev1Tex, texture2d<float, access::sample> FCurrTex,
    int2 px, uint2 full_size, float hud_edge_thresh) {
    float2 g2 = LumaGrad(FCurrTex, px, full_size);
    float len2 = dot(g2, g2);
    float min_len = 0.5f * hud_edge_thresh;
    if (len2 < min_len * min_len)
        return false;
    float max_d2 = kSeeThroughTolerance * kSeeThroughTolerance * len2;
    float2 d1 = LumaGrad(FPrev1Tex, px, full_size) - g2;
    if (dot(d1, d1) > max_d2)
        return false;
    float2 d0 = LumaGrad(FPrev2Tex, px, full_size) - g2;
    return dot(d0, d0) <= max_d2;
}

constant float kEdgeMemoryRate = 0.08f;   // running average over about 12 frames
constant float kEdgeMemorySteady = 0.90f; // averaged edge against typical edge strength: 1 = fixed, ~0.2 = clutter
constant float kEdgeMemoryMin = 0.20f;    // of hud_edge_thresh
constant float kEdgeMemoryMargin = 0.03f; // colour difference by which standing still must beat moving along
constant float kEdgeMemoryMatch = 0.6f;   // the current edge must still hold this much of the average
constant float kProvenStep = 8.0f;       // px of motion per step, at most one step per frame
constant uint kProvenSteps = 4u;          // of at most 7
constant float kProvenVisible = 0.06f;   // colour difference from which moving along would have shown
constant float kScrollMatch = 0.16f;      // colour difference up to which a pixel follows the motion
constant float kScrollChange = 0.20f;     // colour difference from which a place clearly does not stand still

// Average gradient (10 bits per axis, up to half of black to white), average gradient length (9 bits), steps moved (3 bits).
inline uint PackEdges(float3 e, uint moved) {
    uint x = uint(round(saturate(e.x + 0.5f) * 1022.0f));
    uint y = uint(round(saturate(e.y + 0.5f) * 1022.0f));
    return x | (y << 10) | (uint(round(saturate(e.z / 0.7072f) * 511.0f)) << 20) | (moved << 29);
}

inline float3 UnpackEdges(uint p) {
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
inline bool UpdateEdgeMemory(texture2d<float, access::sample> FPrev1Tex, texture2d<float, access::sample> FCurrTex,
    texture2d<float, access::sample> FlowQtrTex, texture2d<uint, access::read_write> EdgeMemory, int2 px,
    constant FrameParams& params, thread bool& proven) {
    uint frames = params.pyramid_level & 255u;           // counted from the start, capped at 255
    float tick = float(params.pyramid_level >> 8);       // counted on, to spread slow motion over several frames
    float3 here = FCurrTex.read(uint2(px)).rgb;
    float yc = Rec709Luma(here);
    float yl = Rec709Luma(FCurrTex.read(uint2(ClampCoord(px + int2(-1,  0), params.full_size))).rgb);
    float yr = Rec709Luma(FCurrTex.read(uint2(ClampCoord(px + int2( 1,  0), params.full_size))).rgb);
    float yu = Rec709Luma(FCurrTex.read(uint2(ClampCoord(px + int2( 0, -1), params.full_size))).rgb);
    float yd = Rec709Luma(FCurrTex.read(uint2(ClampCoord(px + int2( 0,  1), params.full_size))).rgb);
    float2 g = clamp(float2(yr - yl, yd - yu), -0.5f, 0.5f);
    float3 e = float3(g, length(g));
    uint moved = 0u;
    if (frames > 2u) {
        uint last = EdgeMemory.read(uint2(px)).r;
        e = mix(UnpackEdges(last), e, max(kEdgeMemoryRate, 1.0f / float(frames)));
        moved = last >> 29;
    }

    float len2 = dot(e.xy, e.xy);
    float min_len = kEdgeMemoryMin * params.hud_edge_thresh;
    bool remembered = frames >= 6u
        && len2 > min_len * min_len
        && len2 > kEdgeMemorySteady * kEdgeMemorySteady * e.z * e.z
        && dot(g, e.xy) > kEdgeMemoryMatch * len2;

    float2 flow = FlowQtrTex.sample(kLinearClamp, (float2(px) + 0.5f) / float2(params.full_size), level(0.0f)).xy;
    float v = length(flow);
    float step = v > 1.25f ? min(v / kProvenStep, 1.0f) : 0.0f;
    uint add = uint(floor((tick + 1.0f) * step) - floor(tick * step));
    bool visible = MaxChannelDiff(here, FPrev1Tex.sample(kLinearClamp, (float2(px) + 0.5f - flow) / float2(params.full_size), level(0.0f)).rgb) >= kProvenVisible;
    float contrast = max(max(abs(yc - yl), abs(yc - yr)), max(abs(yc - yu), abs(yc - yd)));
    if (MaxChannelDiff(here, FPrev1Tex.read(uint2(px)).rgb) >= params.hud_diff_thresh)
        moved = 0u;
    else if (contrast > 0.5f * params.hud_edge_thresh)
        moved = visible ? min(moved + add, 7u) : moved;
    else
        moved -= min(moved, add);
    proven = moved >= kProvenSteps;
    EdgeMemory.write(uint4(PackEdges(e, moved)), uint2(px));
    return remembered;
}

// Scrolling text: letters often land on the pixels of other letters and look fixed for a few frames, above all where the
// edge memory still holds the text from before it moved. The surroundings give them away: they all follow the motion, and
// some of the ink or paper around was not there one frame ago. HUD in front of moving scenery does not follow it itself.
bool IsScrollingContent(int2 px, float3 here, float2 v, bool only_remembered, uint2 full_size,
                        texture2d<float, access::sample> FPrev1Tex, texture2d<float, access::sample> FCurrTex) {
    const int2 near[16] = {
        int2(4, 0), int2(-4, 0), int2(0, 4), int2(0, -4), int2(3, 3), int2(-3, 3), int2(3, -3), int2(-3, -3),
        int2(9, 2), int2(-9, -2), int2(-2, 9), int2(2, -9), int2(6, 7), int2(-7, 6), int2(7, -6), int2(-6, -7)
    };
    float2 inv_full = 1.0f / float2(full_size);
    // Remembered pixels are often the soft rim of a letter, which follows less exactly.
    float match = only_remembered ? 0.40f : kScrollMatch;
    int allowed = only_remembered ? 4 : 2;
    if (MaxChannelDiff(here, FPrev1Tex.sample(kLinearClamp, (float2(px) + 0.5f - v) * inv_full, level(0.0f)).rgb) >= match)
        return false;
    // That alone is weak evidence: one arm of a crosshair lands on the other when the camera turns at the right speed. So
    // the same colour must also be found one step further on. Two steps back would assume an even speed.
    if (MaxChannelDiff(here, FCurrTex.sample(kLinearClamp, (float2(px) + 0.5f + v) * inv_full, level(0.0f)).rgb) >= 0.40f)
        return false;
    float changed = 0.0f;
    int misses = 0;
    for (int k = 0; k < 16 && misses <= allowed; ++k) {
        uint2 q = uint2(ClampCoord(px + near[k], full_size));
        float3 c = FCurrTex.read(q).rgb;
        float3 moved = FPrev1Tex.sample(kLinearClamp, (float2(q) + 0.5f - v) * inv_full, level(0.0f)).rgb;
        misses += (MaxChannelDiff(c, moved) < kScrollMatch) ? 0 : 1;
        // Only places in the pixel's own colour count, now or one frame ago. Around scrolling text some paper turns into ink
        // and some ink into paper, while a still HUD stays as it is. Scenery in its colour can still
        // fool this.
        float3 was = FPrev1Tex.read(q).rgb;
        if (min(MaxChannelDiff(c, here), MaxChannelDiff(was, here)) < kScrollMatch) changed = max(changed, MaxChannelDiff(c, was));
    }
    return misses <= allowed && changed > kScrollChange;
}

kernel void CSHudMask(
    texture2d<float, access::sample> FPrev2Tex [[texture(0)]],
    texture2d<float, access::sample> FPrev1Tex [[texture(1)]],
    texture2d<float, access::sample> FCurrTex [[texture(2)]],
    texture2d<float, access::sample> FlowQtrTex [[texture(3)]],
    texture2d<float, access::write> OutHudMask [[texture(4)]],
    texture2d<uint, access::read_write> EdgeMemory [[texture(5)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]])
{
    if (dtid.x >= params.full_size.x || dtid.y >= params.full_size.y)
        return;

    int2 px = int2(dtid);
    float3 c2_rgb;
    bool see_through = false;
    bool only_remembered = false;
    bool proven = false;
    bool remembered = params.quality_mode < 2u && UpdateEdgeMemory(FPrev1Tex, FCurrTex, FlowQtrTex, EdgeMemory, px, params, proven);
    if (!IsTemporallyStatic(FPrev2Tex, FPrev1Tex, FCurrTex, px, params.full_size, params.hud_diff_thresh, c2_rgb)) {
        see_through = params.quality_mode < 2u && IsSeeThroughHudEdge(FPrev2Tex, FPrev1Tex, FCurrTex, px, params.full_size, params.hud_edge_thresh);
        only_remembered = remembered && !see_through;
        see_through = see_through || remembered;
        if (!see_through) {
            OutHudMask.write(float4(0.0f), dtid);
            return;
        }
    }
    float not_seed = see_through ? 0.0f : 0.5f;

    float yc  = Rec709Luma(c2_rgb);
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
    float grad_len = sqrt(gx * gx + gy * gy);
    float sobel = 0.25f * grad_len;
    float ridge = max(
        max(max(abs(yc - y10), abs(yc - y12)), max(abs(yc - y01), abs(yc - y21))),
        max(max(abs(yc - y00), abs(yc - y20)), max(abs(yc - y02), abs(yc - y22)))
    );
    float edge = max(sobel, ridge);

    if (!see_through && !proven && edge < params.hud_edge_thresh) {
        OutHudMask.write(float4(not_seed), dtid);
        return;
    }

    float prev_edge_min = min(AxialRidge4(FPrev2Tex, px, params.full_size), AxialRidge4(FPrev1Tex, px, params.full_size));
    if (!see_through && !proven && prev_edge_min < params.hud_edge_thresh * 0.70f) {
        OutHudMask.write(float4(not_seed), dtid);
        return;
    }

    float2 inv_full = 1.0f / float2(params.full_size);
    float2 pos = float2(px) + 0.5f;
    float2 uv = pos * inv_full;

    float2 v_loc = FlowQtrTex.sample(kLinearClamp, uv, level(0.0f)).xy;
    float v_loc_len = length(v_loc);

    // A straight scenery edge sliding along itself also looks fixed to the edge memory. Keep only pixels that
    // standing still explains better than moving with the scenery does.
    if (only_remembered && v_loc_len > 0.5f) {
        float3 moved = FPrev1Tex.sample(kLinearClamp, (pos - v_loc) * inv_full, level(0.0f)).rgb;
        float still_err = MaxChannelDiff(c2_rgb, FPrev1Tex.read(uint2(px)).rgb);
        if (MaxChannelDiff(c2_rgb, moved) < still_err + kEdgeMemoryMargin) {
            OutHudMask.write(float4(0.0f), dtid);
            return;
        }
    }
    if (!proven && v_loc_len > 1.25f && IsScrollingContent(px, c2_rgb, v_loc, only_remembered, params.full_size, FPrev1Tex, FCurrTex)) {
        OutHudMask.write(float4(0.0f), dtid);
        return;
    }
    if (!proven && v_loc_len > 1.25f && grad_len > 1e-4f) {
        float2 g_dir = float2(gx, gy) / grad_len;
        float2 v_dir = v_loc / v_loc_len;
        float align = abs(dot(g_dir, v_dir));
        if (align < 0.20f) {
            float y_u2 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 0, -2), params.full_size)).rgb);
            float y_d2 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 0,  2), params.full_size)).rgb);
            float y_l2 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2(-2,  0), params.full_size)).rgb);
            float y_r2 = Rec709Luma(FCurrTex.read(ClampCoord(px + int2( 2,  0), params.full_size)).rgb);
            float r_thresh = params.hud_edge_thresh * 0.45f;
            bool is_ridge_h = (((yc - y10) * (yc - y12) > 0.0f) && (min(abs(yc - y10), abs(yc - y12)) > r_thresh))
                           || (((yc - y_u2) * (yc - y_d2) > 0.0f) && (min(abs(yc - y_u2), abs(yc - y_d2)) > r_thresh));
            bool is_ridge_v = (((yc - y01) * (yc - y21) > 0.0f) && (min(abs(yc - y01), abs(yc - y21)) > r_thresh))
                           || (((yc - y_l2) * (yc - y_r2) > 0.0f) && (min(abs(yc - y_l2), abs(yc - y_r2)) > r_thresh));
            if (!is_ridge_h && !is_ridge_v) {
                float3 prev_warped = FPrev1Tex.sample(kLinearClamp, (pos - v_loc) * inv_full, level(0.0f)).rgb;
                if (MaxChannelDiff(c2_rgb, prev_warped) < params.hud_diff_thresh * 2.0f) {
                    OutHudMask.write(float4(not_seed), dtid);
                    return;
                }
            }
        }
    }

    const float2 ring[8] = {
        float2( 16.0f,   0.0f), float2(-16.0f,   0.0f),
        float2(  0.0f,  16.0f), float2(  0.0f, -16.0f),
        float2( 12.0f,  12.0f), float2(-12.0f,  12.0f),
        float2( 12.0f, -12.0f), float2(-12.0f, -12.0f)
    };

    float max_bg_motion = v_loc_len;
    for (int i = 0; i < 8; ++i) {
        float2 v = FlowQtrTex.sample(kLinearClamp, uv + ring[i] * inv_full, level(0.0f)).xy;
        max_bg_motion = max(max_bg_motion, length(v));
    }

    OutHudMask.write(float4((max_bg_motion > (see_through ? kSeeThroughMinMotion : 0.85f)) ? 1.0f : not_seed), dtid);
}

inline uint DecodeSeedState(float v) {
    return (v > 0.75f) ? 2u : ((v > 0.25f) ? 1u : 0u);
}

kernel void CSHudDilate(
    texture2d<float, access::read> FPrev2Tex [[texture(0)]],
    texture2d<float, access::read> FPrev1Tex [[texture(1)]],
    texture2d<float, access::read> FCurrTex [[texture(2)]],
    texture2d<float, access::read> HudSeedTex [[texture(3)]],
    texture2d<float, access::write> OutHudMask [[texture(4)]],
    constant FrameParams& params [[buffer(0)]],
    uint2 dtid [[thread_position_in_grid]],
    uint2 gtid [[thread_position_in_threadgroup]],
    uint2 gid [[threadgroup_position_in_grid]])
{
    threadgroup uint s_tile[20][20];
    int2 group_origin = int2(gid) * 16 - int2(2, 2);
    uint flat_id = gtid.y * 16u + gtid.x;

    for (uint pass_idx = 0u; pass_idx < 2u; ++pass_idx) {
        uint idx = flat_id + pass_idx * 256u;
        if (idx < 400u) {
            uint ty = idx / 20u;
            uint tx = idx - ty * 20u;
            uint2 p = ClampCoord(group_origin + int2(int(tx), int(ty)), params.full_size);
            s_tile[ty][tx] = DecodeSeedState(HudSeedTex.read(p).r);
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    if (dtid.x >= params.full_size.x || dtid.y >= params.full_size.y)
        return;

    uint cx = gtid.x + 2u;
    uint cy = gtid.y + 2u;
    uint state = s_tile[cy][cx];

    if (state == 2u) {
        OutHudMask.write(float4(1.0f), dtid);
        return;
    }

    if (state == 0u) {
        if (params.quality_mode >= 2u) {
            OutHudMask.write(float4(0.0f), dtid);
            return;
        }
        uint seed_cnt = 0u;
        for (int oy = -1; oy <= 1; ++oy) {
            for (int ox = -1; ox <= 1; ++ox) {
                if (ox == 0 && oy == 0) continue;
                seed_cnt += (s_tile[int(cy) + oy][int(cx) + ox] == 2u) ? 1u : 0u;
            }
        }
        OutHudMask.write(float4(saturate(float(seed_cnt) * 0.40f)), dtid);
        return;
    }

    int radius = (params.quality_mode >= 2u) ? 1 : 2;
    float best = 0.0f;
    for (int oy = -radius; oy <= radius; ++oy) {
        for (int ox = -radius; ox <= radius; ++ox) {
            if (s_tile[int(cy) + oy][int(cx) + ox] == 2u) {
                float dist = sqrt(float(ox * ox + oy * oy));
                float w = (dist <= 1.5f) ? 1.0f : saturate(1.0f - (dist - 1.5f) / 1.5f);
                best = max(best, w);
            }
        }
    }

    OutHudMask.write(float4(best), dtid);
}

inline float4 SampleCatmullRom5Tap(
    texture2d<float, access::sample> tex,
    float2 pos_px,
    float2 inv_size)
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

    float4 result = tex.sample(kLinearClamp, float2(tc12.x, tc0.y),  level(0.0f)) * w_t
                  + tex.sample(kLinearClamp, float2(tc0.x,  tc12.y), level(0.0f)) * w_l
                  + tex.sample(kLinearClamp, float2(tc12.x, tc12.y), level(0.0f)) * w_c
                  + tex.sample(kLinearClamp, float2(tc3.x,  tc12.y), level(0.0f)) * w_r
                  + tex.sample(kLinearClamp, float2(tc12.x, tc3.y),  level(0.0f)) * w_b;

    float norm = w_t + w_l + w_c + w_r + w_b;
    return saturate(result / max(norm, 1e-5f));
}

inline float EvalFlowCandErr(
    texture2d<float, access::sample> PrevTex,
    texture2d<float, access::sample> CurrTex,
    float2 pos,
    float2 v,
    float2 inv_full,
    float2 fsize,
    float alpha)
{
    float2 p0 = pos - alpha * v;
    float2 p1 = pos + (1.0f - alpha) * v;
    bool oob0 = (p0.x < 0.5f || p0.y < 0.5f || p0.x > fsize.x - 0.5f || p0.y > fsize.y - 0.5f);
    bool oob1 = (p1.x < 0.5f || p1.y < 0.5f || p1.x > fsize.x - 0.5f || p1.y > fsize.y - 0.5f);
    const float2 kCross[3] = {
        float2( 0.0f, -1.25f),
        float2( 1.25f, 0.75f), float2(-1.25f, 0.75f)
    };
    float err = 0.0f;
    for (int i = 0; i < 3; ++i) {
        float3 p = PrevTex.sample(kLinearClamp, (p0 + kCross[i]) * inv_full, level(0.0f)).rgb;
        float3 c = CurrTex.sample(kLinearClamp, (p1 + kCross[i]) * inv_full, level(0.0f)).rgb;
        float3 d = abs(p - c);
        err += d.r + d.g + d.b;
    }
    float pen = (oob0 ? 0.15f : 0.0f) + (oob1 ? 0.15f : 0.0f);
    return err / 3.0f + pen;
}

// Solid HUD takes the nearer frame; see-through HUD mixes both, since the scene shows through it.
inline float4 CompositeStationaryHud(float4 p_px, float4 c_px, float alpha, float hud_diff_thresh) {
    float3 d = abs(p_px.rgb - c_px.rgb);
    float ui_diff = max(d.r, max(d.g, d.b));
    float4 ui_near = (alpha < 0.5f) ? p_px : c_px;
    float trans_t = saturate((ui_diff - hud_diff_thresh) / max(hud_diff_thresh * 1.5f, 0.01f));
    return mix(ui_near, mix(p_px, c_px, alpha), trans_t);
}

// True where HUD edges surround this pixel: the mask is found in at least three of four directions.
inline bool IsInsideHud(texture2d<float, access::sample> HudMaskTex, int2 px, uint2 full_size)
{
    const int kSteps[7] = { 3, 5, 8, 12, 17, 23, 30 };
    const int2 kDirs[4] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1) };
    uint4 found = uint4(0u, 0u, 0u, 0u);
    for (int s = 0; s < 7; ++s) {
        for (int d = 0; d < 4; ++d) {
            if (HudMaskTex.read(ClampCoord(px + kDirs[d] * kSteps[s], full_size)).r > 0.5f)
                found[d] = 1u;
        }
    }
    return found.x + found.y + found.z + found.w >= 3u;
}

// 0 where a sample would come from a HUD element, else 1: the pixel does not change between the frames, and a HUD edge lies
// up to 16 px above or below. One edge has to do, because the mask often misses the other edge of a bar.
inline float OutsideStillHud(texture2d<float, access::sample> PrevTex, texture2d<float, access::sample> CurrTex,
                             texture2d<float, access::sample> HudMaskTex, float2 p, float2 inv_full)
{
    float3 d = abs(PrevTex.sample(kLinearClamp, p * inv_full, level(0.0f)).rgb - CurrTex.sample(kLinearClamp, p * inv_full, level(0.0f)).rgb);
    float edge = 0.0f;
    for (int s = 0; s < 4; ++s) {
        float2 step = float2(0.0f, 2.0f + 4.0f * float(s));
        edge = max(edge, HudMaskTex.sample(kLinearClamp, (p - step) * inv_full, level(0.0f)).r);
        edge = max(edge, HudMaskTex.sample(kLinearClamp, (p + step) * inv_full, level(0.0f)).r);
    }
    return (edge > 0.2f && max(d.r, max(d.g, d.b)) < 0.03f) ? 0.0f : 1.0f;
}

kernel void CSWarpComposite(
    texture2d<float, access::sample> PrevTex [[texture(0)]],
    texture2d<float, access::sample> CurrTex [[texture(1)]],
    texture2d<float, access::sample> FlowTex [[texture(2)]],
    texture2d<float, access::sample> OccTex [[texture(3)]],
    texture2d<float, access::sample> HudMaskTex [[texture(4)]],
    texture2d<float, access::write> OutTex [[texture(5)]],
    texture2d<float, access::sample> RegionTex [[texture(6)]],  // xy / w = motion around a failing area, z = 1 where its own motion is noise, w = trust in xy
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

    float hud = HudMaskTex.read(dtid).r;
    if (hud >= 0.995f) {
        OutTex.write(CompositeStationaryHud(PrevTex.read(dtid), CurrTex.read(dtid), params.alpha, params.hud_diff_thresh), dtid);
        return;
    }

    float2 fsize = float2(params.full_size);
    float2 inv_full = 1.0f / fsize;
    float2 pos = float2(dtid) + 0.5f;
    float2 uv = pos * inv_full;

    float4 occ = OccTex.sample(kLinearClamp, uv, level(0.0f));
    float2 conf = occ.xy;
    float flow_rel = occ.z;
    float coh_rel = occ.w;
    float4 region = RegionTex.sample(kLinearClamp, uv, level(0.0f));
    float region_bad = region.z;
    bool mix_only = region_bad > 0.99f;

    float2 v = FlowTex.sample(kLinearClamp, uv, level(0.0f)).xy;
    if (params.quality_mode < 2u && !mix_only && flow_rel > 0.60f && coh_rel > 0.60f) {
        uint2 flsize = uint2(max(FlowTex.get_width(), 1u), max(FlowTex.get_height(), 1u));
        float2 fc = uv * float2(flsize) - 0.5f;
        uint2 f00 = ClampCoord(int2(floor(fc)), flsize);
        uint2 f10 = ClampCoord(int2(f00) + int2(1, 0), flsize);
        uint2 f01 = ClampCoord(int2(f00) + int2(0, 1), flsize);
        uint2 f11 = ClampCoord(int2(f00) + int2(1, 1), flsize);

        float2 v00 = FlowTex.read(f00).xy;
        float2 v10 = FlowTex.read(f10).xy;
        float2 v01 = FlowTex.read(f01).xy;
        float2 v11 = FlowTex.read(f11).xy;

        float2 d0 = v00 - v10;
        float2 d1 = v01 - v11;
        float2 d2 = v00 - v01;
        float2 d3 = v10 - v11;
        float spread_sq = max(max(dot(d0, d0), dot(d1, d1)), max(dot(d2, d2), dot(d3, d3)));
        if (spread_sq > 1.0f) {
            float best_err = EvalFlowCandErr(PrevTex, CurrTex, pos, v, inv_full, fsize, params.alpha) - 0.045f;
            // Candidate errors are never negative, so nothing can win once this is at or below zero.
            if (best_err > 0.0f) {
                // An edge has one motion on each side: try the two corners that differ most.
                float2 far = v10;
                float2 dd = v10 - v00;
                float far_sq = dot(dd, dd);
                dd = v01 - v00;
                if (dot(dd, dd) > far_sq) { far_sq = dot(dd, dd); far = v01; }
                dd = v11 - v00;
                if (dot(dd, dd) > far_sq) { far_sq = dot(dd, dd); far = v11; }
                float e_near = EvalFlowCandErr(PrevTex, CurrTex, pos, v00, inv_full, fsize, params.alpha);
                float e_far = EvalFlowCandErr(PrevTex, CurrTex, pos, far, inv_full, fsize, params.alpha);
                if (e_near < best_err) { best_err = e_near; v = v00; }
                if (e_far < best_err) { best_err = e_far; v = far; }
            }
        }
    }

    float2 p0 = pos - params.alpha * v;
    float2 p1 = pos + (1.0f - params.alpha) * v;
    bool in0 = (p0.x >= 0.5f && p0.y >= 0.5f && p0.x <= fsize.x - 0.5f && p0.y <= fsize.y - 0.5f);
    bool in1 = (p1.x >= 0.5f && p1.y >= 0.5f && p1.x <= fsize.x - 0.5f && p1.y <= fsize.y - 0.5f);

    // What a failing area shows: both frames mixed, moved along with its surroundings where that lines them up better.
    float4 calm = float4(0.0f);
    if (region_bad > 0.005f) {
        calm = mix(PrevTex.read(dtid), CurrTex.read(dtid), params.alpha);
        if (region.w > 0.005f) {
            float2 rv = region.xy / region.w;
            float2 r0 = pos - params.alpha * rv;
            float2 r1 = pos + (1.0f - params.alpha) * rv;
            float rw0 = (all(r0 >= 0.0f) && all(r0 <= fsize)) ? (1.0f - params.alpha) : 0.0f;
            float rw1 = (all(r1 >= 0.0f) && all(r1 <= fsize)) ? params.alpha : 0.0f;
            // Keep HUD pixels out of the scenery.
            float offered = rw0 + rw1;
            rw0 *= 1.0f - HudMaskTex.sample(kLinearClamp, r0 * inv_full, level(0.0f)).r;
            rw1 *= 1.0f - HudMaskTex.sample(kLinearClamp, r1 * inv_full, level(0.0f)).r;
            float4 m0 = PrevTex.sample(kLinearClamp, r0 * inv_full, level(0.0f));
            float4 m1 = CurrTex.sample(kLinearClamp, r1 * inv_full, level(0.0f));
            // The mask covers HUD edges only, so the solid inside of an icon would leave a ghost beside it.
            float3 md = abs(m0.rgb - m1.rgb);
            if (max(md.r, max(md.g, md.b)) > 0.06f) {
                rw0 *= OutsideStillHud(PrevTex, CurrTex, HudMaskTex, r0, inv_full);
                rw1 *= OutsideStillHud(PrevTex, CurrTex, HudMaskTex, r1, inv_full);
            }
            float4 moved = (rw0 * m0 + rw1 * m1) / max(rw0 + rw1, 1e-5f);
            // The less of the two samples is left, the less there is to move: go back to the plain mix.
            float usable = saturate(1.5f * (rw0 + rw1) / max(offered, 1e-5f) - 0.5f);
            // A pixel that did not change at all is HUD the mask missed, or flat: leave it where it is.
            float3 pd = abs(PrevTex.read(dtid).rgb - CurrTex.read(dtid).rgb);
            float changed = saturate((max(pd.r, max(pd.g, pd.b)) - 0.02f) / 0.04f);
            calm = mix(calm, moved, region.w * changed * usable);
        }
    }

    float4 warped;
    if (mix_only) {
        warped = calm;
    } else if (!in0 && !in1) {
        warped = mix(PrevTex.read(dtid), CurrTex.read(dtid), params.alpha);
    } else {
        float4 c0 = float4(0.0f, 0.0f, 0.0f, 1.0f);
        float4 c1 = float4(0.0f, 0.0f, 0.0f, 1.0f);
        if (dot(v, v) < 0.0025f) {
            c0 = PrevTex.read(dtid);
            c1 = CurrTex.read(dtid);
        } else if (params.quality_mode >= 2u) {
            if (in0) c0 = PrevTex.sample(kLinearClamp, p0 * inv_full, level(0.0f));
            if (in1) c1 = CurrTex.sample(kLinearClamp, p1 * inv_full, level(0.0f));
        } else {
            if (in0)
                c0 = (conf.x <= 0.06f) ? PrevTex.sample(kLinearClamp, p0 * inv_full, level(0.0f))
                                       : SampleCatmullRom5Tap(PrevTex, p0, inv_full);
            if (in1)
                c1 = (conf.y <= 0.06f) ? CurrTex.sample(kLinearClamp, p1 * inv_full, level(0.0f))
                                       : SampleCatmullRom5Tap(CurrTex, p1, inv_full);
        }

        float w0 = in0 ? ((1.0f - params.alpha) * max(conf.x, 0.05f)) : 0.0f;
        float w1 = in1 ? (params.alpha * max(conf.y, 0.05f)) : 0.0f;

        // Do not drag HUD pixels into the scenery: prefer the frame whose sample is clear of the HUD.
        float clear0 = 1.0f - HudMaskTex.sample(kLinearClamp, p0 * inv_full, level(0.0f)).r;
        float clear1 = 1.0f - HudMaskTex.sample(kLinearClamp, p1 * inv_full, level(0.0f)).r;
        // Near the screen edge only one sample is left, with nothing to compare it with. Look for solid HUD there as well.
        if (in0 != in1 && dot(v, v) > 1.0f) {
            float outside = OutsideStillHud(PrevTex, CurrTex, HudMaskTex, in0 ? p0 : p1, inv_full);
            clear0 *= outside;
            clear1 *= outside;
        }
        // Nothing but HUD to show: then a plain mix of both frames is better.
        float hud_only = 1.0f - max(in0 ? clear0 : 0.0f, in1 ? clear1 : 0.0f);
        hud_only = saturate((hud_only - 0.3f) / 0.5f) * saturate(dot(v, v) * 0.25f);
        if (in0 && in1 && max(clear0, clear1) > 0.05f) {
            w0 *= max(clear0, 0.02f);
            w1 *= max(clear1, 0.02f);
        }

        float3 cd = abs(c0.rgb - c1.rgb);
        float max_cd = max(cd.r, max(cd.g, cd.b));
        float ambig = saturate((min(conf.x, conf.y) - 0.25f) / 0.50f);

        if (in0 && in1) {
            float mismatch = saturate((max_cd - 0.18f) / 0.30f);
            float g = mismatch * ambig;
            if (g > 0.01f && abs(w1 - w0) > 0.02f) {
                if (w1 > w0)
                    w0 *= (1.0f - 0.90f * g);
                else
                    w1 *= (1.0f - 0.90f * g);
            }
        }

        warped = (w0 * c0 + w1 * c1) / max(w0 + w1, 1e-5f);

        // Where no motion fits, warping tears the picture into fragments and a plain mix of both frames looks calmer.
        // Only where the two warped frames disagree: if they agree the motion was right, however messy its neighbours.
        float unreliable = 1.0f - saturate(mix(1.0f, flow_rel, ambig) * coh_rel);
        float disagree = (in0 && in1) ? saturate((max_cd - 0.06f) / 0.12f) : 1.0f;
        float fade = unreliable * disagree;
        if (fade > 0.005f && in0 && in1) {
            // Next to moving objects the flags above are often wrong. If moving the frames made them agree much better
            // than leaving them in place, the motion does explain this pixel, and a plain mix would blend object and
            // background.
            float3 still_d = abs(PrevTex.read(dtid).rgb - CurrTex.read(dtid).rgb);
            float still = max(still_d.r, max(still_d.g, still_d.b));
            fade *= saturate((max_cd / max(still, 0.001f) - 0.40f) / 0.40f);
        }
        if (fade > 0.005f)
            warped = mix(warped, mix(PrevTex.read(dtid), CurrTex.read(dtid), params.alpha), fade);
        if (hud_only > 0.005f)
            warped = mix(warped, mix(PrevTex.read(dtid), CurrTex.read(dtid), params.alpha), hud_only);
        warped = mix(warped, calm, region_bad);
    }

    // The mask covers HUD edges. The inside of a larger icon stands still too, but the scenery moving behind it would be
    // drawn over it. Keep a pixel that changed far less than the warp wants to change it, if HUD surrounds it. Without
    // that last condition, open sky would hide whatever crosses it between the two frames.
    float3 here = PrevTex.read(dtid).rgb;
    float3 hd = abs(CurrTex.read(dtid).rgb - here);
    float3 wd = abs(warped.rgb - here);
    float wanted = max(wd.r, max(wd.g, wd.b));
    float keep = 1.0f - saturate((max(hd.r, max(hd.g, hd.b)) / max(wanted, 0.01f) - 0.15f) / 0.20f);
    if (keep > hud && wanted > 0.08f)
        hud = IsInsideHud(HudMaskTex, int2(dtid), params.full_size) ? keep : hud;

    if (hud > 0.001f) {
        float4 ui_src = CompositeStationaryHud(PrevTex.read(dtid), CurrTex.read(dtid), params.alpha, params.hud_diff_thresh);
        OutTex.write(mix(warped, ui_src, hud), dtid);
    } else {
        OutTex.write(warped, dtid);
    }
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
