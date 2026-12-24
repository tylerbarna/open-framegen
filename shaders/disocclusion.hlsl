#include "common.hlsli"

Texture2D<float>  PrevLumaQtr : register(t0);
Texture2D<float>  CurrLumaQtr : register(t1);
Texture2D<float2> FlowQtr     : register(t2);
Texture2D<float4> PriorOccTex : register(t3);

RWTexture2D<unorm float4> OutConfTex : register(u0);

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
