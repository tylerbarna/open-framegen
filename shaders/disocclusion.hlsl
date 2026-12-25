#include "common.hlsli"

Texture2D<float>  PrevLumaQtr : register(t0);
Texture2D<float>  CurrLumaQtr : register(t1);
Texture2D<float2> FlowQtr     : register(t2);
Texture2D<float4> PriorOccTex : register(t3);

Texture2D<float4> CellTex     : register(t3);

RWTexture2D<unorm float4> OutConfTex : register(u0);
RWTexture2D<float4>       OutCellTex : register(u0);

[numthreads(16, 16, 1)]
void CSDisocclusion(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    int2 px = int2(dtid.xy);
    float2 v_c = FlowQtr.Load(int3(px, 0));

    float max_jump = 0.0f;
    float best_div = 0.0f;
    float best_abs_div = 0.0f;
    float chaos_jump = 0.0f;
    float confetti_score = 0.0f;
    float min_dn_r2 = 1e9f;
    float chaos3_score = 0.0f;

    // Sample 1..4 quarter-res texels (4..16 full-res px) to catch wide occlusion/disocclusion wakes
    [unroll]
    for (int r = 1; r <= 4; ++r)
    {
        float2 v_l = FlowQtr.Load(int3(ClampCoord(px + int2(-r, 0), dst_level_size), 0));
        float2 v_r = FlowQtr.Load(int3(ClampCoord(px + int2( r, 0), dst_level_size), 0));
        float2 v_u = FlowQtr.Load(int3(ClampCoord(px + int2(0, -r), dst_level_size), 0));
        float2 v_d = FlowQtr.Load(int3(ClampCoord(px + int2(0,  r), dst_level_size), 0));

        if (r <= 2)
        {
            float jx = length(v_l - v_r);
            float jy = length(v_u - v_d);
            chaos_jump = max(chaos_jump, max(jx, jy));
            float diag1 = max(length(v_l - v_u), length(v_r - v_d));
            float diag2 = max(length(v_l - v_d), length(v_r - v_u));
            float c_r = min(min(jx, jy), min(diag1, diag2));
            confetti_score = max(confetti_score, c_r);
            if (r == 2)
            {
                min_dn_r2 = min(
                    min(length(v_l - v_c), length(v_r - v_c)),
                    min(length(v_u - v_c), length(v_d - v_c)));
            }
        }
        if (r == 2 || (r == 4 && dst_level_size.x >= 200u))
        {
            // Segment-bimodal residual: 0 on any clean 2-region edge/corner or monotonic transition,
            // large when >=3 non-collinear flow vectors coexist.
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
        if (abs_div > best_abs_div)
        {
            best_abs_div = abs_div;
            best_div = div;
        }
    }

    float2 inv_q = 1.0f / float2(dst_level_size);
    float2 pos = float2(px) + 0.5f;
    float scale_f = (flow_to_luma_scale > 0.0f) ? flow_to_luma_scale : 0.25f;
    float2 v_q = v_c * scale_f;

    float p_warp = PrevLumaQtr.SampleLevel(LinearClamp, (pos - 0.5f * v_q) * inv_q, 0.0f);
    float c_warp = CurrLumaQtr.SampleLevel(LinearClamp, (pos + 0.5f * v_q) * inv_q, 0.0f);
    float p_stay = PrevLumaQtr.SampleLevel(LinearClamp, pos * inv_q, 0.0f);
    float c_stay = CurrLumaQtr.SampleLevel(LinearClamp, pos * inv_q, 0.0f);

    float warp_err = abs(p_warp - c_warp);
    float stay_err = abs(p_stay - c_stay);
    float occ_signal = max(max_jump / max(occ_thresh, 0.25f) - 1.0f, 0.0f);

    float c_prev = 1.0f;
    float c_curr = 1.0f;
    if (occ_signal > 0.0f && warp_err > 0.04f)
    {
        float w = saturate(occ_signal);
        if (best_div > 1.0f)
        {
            // Positive divergence = trailing disocclusion wake (newly revealed in Curr)
            c_prev = lerp(1.0f, 0.05f, w);
        }
        else if (best_div < -1.0f)
        {
            // Negative divergence = leading occlusion zone (still visible in Prev)
            c_curr = lerp(1.0f, 0.05f, w);
        }
        else
        {
            // Pure tangential shear fallback
            float err_prev_bias = abs(p_warp - c_stay);
            float err_curr_bias = abs(c_warp - p_stay);
            if (err_prev_bias < err_curr_bias)
                c_curr = lerp(1.0f, 0.15f, w);
            else
                c_prev = lerp(1.0f, 0.15f, w);
        }
    }

    float chaos_tol = max(occ_thresh * 1.4f, 4.0f);
    float chaos3_tol = max(occ_thresh * 2.2f, 7.5f);
    float rel_confetti = 1.0f;
    if (confetti_score > chaos_tol && min_dn_r2 > 2.0f && (warp_err > 0.035f || chaos_jump > chaos_tol * 1.6f))
    {
        rel_confetti = 1.0f - saturate((confetti_score - chaos_tol) / max(chaos_tol * 0.7f, 2.5f));
    }
    if (chaos3_score > chaos3_tol && (warp_err > 0.040f || chaos3_score > chaos3_tol * 1.5f))
    {
        float rel_c3 = 1.0f - saturate((chaos3_score - chaos3_tol) / max(chaos3_tol * 0.6f, 3.0f));
        rel_confetti = min(rel_confetti, rel_c3);
    }

    float flow_rel = rel_confetti;
    if (c_prev > 0.35f && c_curr > 0.35f && length(v_c) > 2.0f)
    {
        float rel_warp = 1.0f;
        if (warp_err > 0.24f || (warp_err > 0.14f && warp_err > stay_err * 1.10f))
        {
            rel_warp = 1.0f - saturate((warp_err - 0.14f) / 0.16f);
        }
        float rel_chaos = 1.0f;
        if (chaos_jump > occ_thresh * 3.0f && warp_err > 0.05f)
        {
            rel_chaos = 1.0f - saturate((chaos_jump - occ_thresh * 3.0f) / max(occ_thresh * 2.5f, 5.0f));
        }
        flow_rel = min(flow_rel, min(rel_warp, rel_chaos));
    }

    if (_pad2 > 0.5f)
    {
        float4 prior = PriorOccTex.Load(int3(px, 0));
        c_prev = min(c_prev, prior.x);
        c_curr = min(c_curr, prior.y);
        flow_rel = min(flow_rel, prior.z);

        // If an entire 2D neighborhood of NVOFA blocks fails bidirectional consistency (chaotic combat),
        // attenuate coherence directly rather than letting 1-sided occlusion heuristics emit shredded blocks.
        float p_l = PriorOccTex.Load(int3(ClampCoord(px + int2(-2,  0), dst_level_size), 0)).z;
        float p_r = PriorOccTex.Load(int3(ClampCoord(px + int2( 2,  0), dst_level_size), 0)).z;
        float p_u = PriorOccTex.Load(int3(ClampCoord(px + int2( 0, -2), dst_level_size), 0)).z;
        float p_d = PriorOccTex.Load(int3(ClampCoord(px + int2( 0,  2), dst_level_size), 0)).z;
        float avg_prior_rel = 0.2f * (prior.z + p_l + p_r + p_u + p_d);
        if (avg_prior_rel < 0.70f)
        {
            rel_confetti = min(rel_confetti, saturate(avg_prior_rel / 0.70f));
        }
    }

    OutConfTex[dtid.xy] = float4(c_prev, c_curr, flow_rel, rel_confetti);
}

// The flags above judge single texels. In fast fights the motion of a whole area can be noise, and deciding pixel by pixel
// then leaves shards. The two passes below find such areas, and the warp mixes both frames there instead.

// Pass 1: how bad the motion is in each 16x16 px cell, from 4 points.
// src_level_size is the size of the flow texture, dst_level_size the number of cells.
[numthreads(8, 8, 1)]
void CSMotionCells(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    float2 fsize = float2(full_size);
    float2 inv_full = 1.0f / fsize;
    float2 to_flow = float2(src_level_size) * inv_full;
    int reach = max(1, int(8.0f * to_flow.x + 0.5f));  // 8 px
    float bad = 0.0f;
    float2 v_sum = 0.0f;

    [unroll]
    for (int k = 0; k < 4; ++k)
    {
        float2 pos = float2(dtid.xy) * 16.0f + float2((k & 1) ? 12.0f : 4.0f, (k & 2) ? 12.0f : 4.0f);
        int2 p = ClampCoord(int2(pos * to_flow), src_level_size);
        float2 v = FlowQtr.Load(int3(p, 0));

        // The frames still differ after moving, and moving did not clearly help.
        float2 p0 = pos - 0.5f * v;
        float2 p1 = pos + 0.5f * v;
        float moved = abs(PrevLumaQtr.SampleLevel(LinearClamp, p0 * inv_full, 0.0f)
                        - CurrLumaQtr.SampleLevel(LinearClamp, p1 * inv_full, 0.0f));
        float still = abs(PrevLumaQtr.SampleLevel(LinearClamp, pos * inv_full, 0.0f)
                        - CurrLumaQtr.SampleLevel(LinearClamp, pos * inv_full, 0.0f));
        bool inside = all(p0 >= 0.0f) && all(p1 >= 0.0f) && all(p0 <= fsize) && all(p1 <= fsize);
        float mismatch = inside
            ? saturate((moved - 0.05f) / 0.05f) * saturate((moved / max(still, 0.001f) - 0.30f) / 0.40f)
            : 0.0f;

        // Three or more motions around one point. A clean edge between two objects has only two.
        float2 l = FlowQtr.Load(int3(ClampCoord(p + int2(-reach, 0), src_level_size), 0));
        float2 r = FlowQtr.Load(int3(ClampCoord(p + int2( reach, 0), src_level_size), 0));
        float2 u = FlowQtr.Load(int3(ClampCoord(p + int2(0, -reach), src_level_size), 0));
        float2 d = FlowQtr.Load(int3(ClampCoord(p + int2(0,  reach), src_level_size), 0));
        float chaos = min(
            min(length(l - r), length(u - d)),
            min(max(length(l - u), length(r - d)), max(length(l - d), length(r - u))));

        float b = max(mismatch, saturate((chaos - 8.0f) / 12.0f));
        bad += b;
        v_sum += v * (1.0f - b);
    }
    // Sum of the trusted vectors, how bad the cell is, and how many vectors were trusted
    OutCellTex[dtid.xy] = float4(v_sum, 0.25f * bad, 4.0f - bad);
}

// Pass 2: average over 5x5 cells (80x80 px), so that thin wakes and single edges don't count.
[numthreads(8, 8, 1)]
void CSMotionRegions(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    float sum = 0.0f;
    [unroll]
    for (int y = -2; y <= 2; ++y)
    {
        [unroll]
        for (int x = -2; x <= 2; ++x)
            sum += CellTex.Load(int3(ClampCoord(int2(dtid.xy) + int2(x, y), dst_level_size), 0)).z;
    }
    float region = saturate((sum / 25.0f - 0.15f) / 0.20f);
    if (region <= 0.0f)
    {
        OutCellTex[dtid.xy] = 0.0f;
        return;
    }

    // The motion around the area, about 400 px wide: a mean of the trusted vectors that drops outliers step by step.
    float2 v = 0.0f;
    float limit = 1e6f;
    [loop]
    for (int it = 0; it < 4; ++it)
    {
        float3 acc = 0.0f;
        [loop]
        for (int j = -6; j <= 6; ++j)
        {
            [loop]
            for (int i = -6; i <= 6; ++i)
            {
                float4 c = CellTex.Load(int3(ClampCoord(int2(dtid.xy) + int2(i, j) * 2, dst_level_size), 0));
                float2 d = c.xy / max(c.w, 0.01f) - v;
                acc += float3(c.xy, c.w) / (1.0f + dot(d, d) / limit);
            }
        }
        v = acc.xy / max(acc.z, 0.01f);
        limit = (it == 0) ? 1600.0f : 100.0f;
    }

    // Use it only where it lines the two frames up better than leaving them in place.
    float2 inv_full = 1.0f / float2(full_size);
    float moved = 0.0f;
    float still = 0.0f;
    [loop]
    for (uint n = 0u; n < 49u; ++n)
    {
        float2 pos = (float2(dtid.xy) + 0.5f + (float2(n % 7u, n / 7u) - 3.0f) * 0.7f) * 16.0f;
        float2 p0 = (pos - 0.5f * v) * inv_full;
        float2 p1 = (pos + 0.5f * v) * inv_full;
        moved += abs(PrevLumaQtr.SampleLevel(LinearClamp, p0, 0.0f) - CurrLumaQtr.SampleLevel(LinearClamp, p1, 0.0f));
        still += abs(PrevLumaQtr.SampleLevel(LinearClamp, pos * inv_full, 0.0f)
                   - CurrLumaQtr.SampleLevel(LinearClamp, pos * inv_full, 0.0f));
    }
    float use_v = saturate((1.05f - moved / max(still, 0.05f)) / 0.20f);
    // Weighted by trust, so that neighbours without a usable motion don't shorten it when the warp interpolates.
    OutCellTex[dtid.xy] = float4(v * use_v, region, use_v);
}

// Score of the coming generated frames, 0 to 100: the share of the picture whose motion can be trusted. It follows
// visible tearing closely. Input: the result of CSMotionRegions.
RWStructuredBuffer<uint> OutScore : register(u0);  // [0] = 1: repeat the last frame instead, [1] = score * 100, [2] = good frames in a row
groupshared float s_doubt[256];

[numthreads(256, 1, 1)]
void CSFrameScore(uint3 gtid : SV_GroupThreadID)
{
    uint total = dst_level_size.x * dst_level_size.y;
    float sum = 0.0f;
    for (uint idx = gtid.x; idx < total; idx += 256u)
        sum += CellTex.Load(int3(idx % dst_level_size.x, idx / dst_level_size.x, 0)).z;
    s_doubt[gtid.x] = sum;
    GroupMemoryBarrierWithGroupSync();

    [unroll]
    for (uint stride = 128u; stride > 0u; stride >>= 1u)
    {
        if (gtid.x < stride)
            s_doubt[gtid.x] += s_doubt[gtid.x + stride];
        GroupMemoryBarrierWithGroupSync();
    }

    if (gtid.x == 0u)
    {
        float score = 100.0f * saturate(1.0f - s_doubt[0] / float(max(total, 1u)));
        // _pad2 = lowest score to show, 0 = show all. Going back to generated frames takes 5 points more, twice in a
        // row: single generated frames between repeats would look like stutter.
        uint good = (score >= min(_pad2 + 5.0f, 100.0f)) ? min(OutScore[2] + 1u, 2u) : 0u;
        bool repeating = (OutScore[0] != 0u) ? (good < 2u) : (score < _pad2);
        OutScore[0] = (_pad2 > 0.0f && repeating) ? 1u : 0u;
        OutScore[2] = good;
        OutScore[1] = uint(score * 100.0f + 0.5f);
    }
}
