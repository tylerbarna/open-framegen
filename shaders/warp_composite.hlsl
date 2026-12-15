#include "common.hlsli"

Texture2D<float4> PrevTex    : register(t0);
Texture2D<float4> CurrTex    : register(t1);
Texture2D<float2> FlowTex    : register(t2);
Texture2D<float2> OccTex     : register(t3);
Texture2D<float>  HudMaskTex : register(t4);
StructuredBuffer<uint> CutFlag : register(t5);

RWTexture2D<unorm float4> OutTex : register(u0);

// 5-tap Catmull-Rom bicubic sampling using bilinear hardware taps
float4 SampleCatmullRom5Tap(Texture2D<float4> tex, float2 pos_px, uint2 tex_size)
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

    float4 result = 0.0f;
    result += tex.SampleLevel(LinearClamp, float2(tc12.x, tc0.y),  0.0f) * (w12.x * w0.y);
    result += tex.SampleLevel(LinearClamp, float2(tc0.x,  tc12.y), 0.0f) * (w0.x  * w12.y);
    result += tex.SampleLevel(LinearClamp, float2(tc12.x, tc12.y), 0.0f) * (w12.x * w12.y);
    result += tex.SampleLevel(LinearClamp, float2(tc3.x,  tc12.y), 0.0f) * (w3.x  * w12.y);
    result += tex.SampleLevel(LinearClamp, float2(tc12.x, tc3.y),  0.0f) * (w12.x * w3.y);

    float norm = (w12.x * w0.y) + (w0.x * w12.y) + (w12.x * w12.y) + (w3.x * w12.y) + (w12.x * w3.y);
    return saturate(result / max(norm, 1e-5f));
}

[numthreads(16, 16, 1)]
void CSWarpComposite(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    uint2 px = dtid.xy;

    if (CutFlag[0] != 0u || alpha >= 0.999f)
    {
        OutTex[px] = CurrTex.Load(int3(px, 0));
        return;
    }

    if (alpha <= 0.001f)
    {
        OutTex[px] = PrevTex.Load(int3(px, 0));
        return;
    }

    float2 inv_full = 1.0f / float2(full_size);
    float2 pos = float2(px) + 0.5f;
    float2 uv = pos * inv_full;

    float2 v = FlowTex.SampleLevel(LinearClamp, uv, 0.0f);
    float2 conf = OccTex.SampleLevel(LinearClamp, uv, 0.0f);

    float4 c0;
    float4 c1;
    if (quality_mode >= 2u)
    {
        c0 = PrevTex.SampleLevel(LinearClamp, (pos - alpha * v) * inv_full, 0.0f);
        c1 = CurrTex.SampleLevel(LinearClamp, (pos + (1.0f - alpha) * v) * inv_full, 0.0f);
    }
    else
    {
        c0 = SampleCatmullRom5Tap(PrevTex, pos - alpha * v, full_size);
        c1 = SampleCatmullRom5Tap(CurrTex, pos + (1.0f - alpha) * v, full_size);
    }

    float w0 = (1.0f - alpha) * max(conf.x, 0.05f);
    float w1 = alpha * max(conf.y, 0.05f);
    float4 warped = (w0 * c0 + w1 * c1) / max(w0 + w1, 1e-5f);

    float hud = HudMaskTex.Load(int3(px, 0));
    float4 ui_src = (alpha < 0.5f) ? PrevTex.Load(int3(px, 0)) : CurrTex.Load(int3(px, 0));
    OutTex[px] = lerp(warped, ui_src, hud);
}
