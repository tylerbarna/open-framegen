#include "common.hlsli"

Texture2D<float4> SrcColorTex : register(t0);
Texture2D<int2>   RawNvOfTex  : register(t0);

RWTexture2D<unorm float> OutLumaR8  : register(u0);
RWTexture2D<float2>      OutFlowTex : register(u0);

[numthreads(16, 16, 1)]
void CSPackLumaR8(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= full_size.x || dtid.y >= full_size.y)
        return;

    float3 rgb = SrcColorTex.Load(int3(dtid.xy, 0)).rgb;
    OutLumaR8[dtid.xy] = saturate(Rec709Luma(rgb));
}

[numthreads(16, 16, 1)]
void CSConvertNvOfFlow(uint3 dtid : SV_DispatchThreadID)
{
    if (dtid.x >= dst_level_size.x || dtid.y >= dst_level_size.y)
        return;

    // NV_OF_FLOW_VECTOR stores S10.5 fixed-point displacements (1/32 px units)
    int2 raw = RawNvOfTex.Load(int3(dtid.xy, 0));
    OutFlowTex[dtid.xy] = float2(raw) * (1.0f / 32.0f);
}
