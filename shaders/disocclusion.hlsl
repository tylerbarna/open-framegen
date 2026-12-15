#include "common.hlsli"

Texture2D<float>  PrevLumaQtr : register(t0);
Texture2D<float>  CurrLumaQtr : register(t1);
Texture2D<float2> FlowQtr     : register(t2);

RWTexture2D<unorm float2> OutConfTex : register(u0);

[numthreads(16, 16, 1)]
void CSDisocclusion(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    int2 px = int2(dtid.xy);
    float2 v_c = FlowQtr.Load(int3(px, 0));
    float2 v_l = FlowQtr.Load(int3(ClampCoord(px + int2(-1, 0), dst_level_size), 0));
    float2 v_r = FlowQtr.Load(int3(ClampCoord(px + int2(1, 0), dst_level_size), 0));
    float2 v_u = FlowQtr.Load(int3(ClampCoord(px + int2(0, -1), dst_level_size), 0));
    float2 v_d = FlowQtr.Load(int3(ClampCoord(px + int2(0, 1), dst_level_size), 0));

    float max_jump = max(
        max(length(v_l - v_c), length(v_r - v_c)),
        max(length(v_u - v_c), length(v_d - v_c))
    );

    float2 inv_q = 1.0f / float2(dst_level_size);
    float2 pos = float2(px) + 0.5f;
    float2 v_q = v_c * 0.25f;

    float p_warp = PrevLumaQtr.SampleLevel(LinearClamp, (pos - 0.5f * v_q) * inv_q, 0.0f);
    float c_warp = CurrLumaQtr.SampleLevel(LinearClamp, (pos + 0.5f * v_q) * inv_q, 0.0f);
    float p_stay = PrevLumaQtr.SampleLevel(LinearClamp, pos * inv_q, 0.0f);
    float c_stay = CurrLumaQtr.SampleLevel(LinearClamp, pos * inv_q, 0.0f);

    float warp_err = abs(p_warp - c_warp);
    float occ_signal = max(max_jump / max(occ_thresh, 0.25f) - 1.0f, 0.0f);

    float c_prev = 1.0f;
    float c_curr = 1.0f;
    if (occ_signal > 0.0f && warp_err > 0.05f)
    {
        float err_prev_bias = abs(p_warp - c_stay);
        float err_curr_bias = abs(c_warp - p_stay);
        float w = saturate(occ_signal);
        if (err_prev_bias < err_curr_bias)
            c_curr = lerp(1.0f, 0.15f, w);
        else
            c_prev = lerp(1.0f, 0.15f, w);
    }

    OutConfTex[dtid.xy] = float2(c_prev, c_curr);
}
