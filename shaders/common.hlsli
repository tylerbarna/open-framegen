#ifndef OFG_COMMON_HLSLI
#define OFG_COMMON_HLSLI

cbuffer FrameParams : register(b0)
{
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

SamplerState LinearClamp : register(s0);

float Rec709Luma(float3 rgb)
{
    return dot(rgb, float3(0.2126f, 0.7152f, 0.0722f));
}

// Matching features: brightness plus a red-blue difference, so surfaces of equal brightness but
// different hue stay distinguishable.
float2 LumaChroma(float3 rgb)
{
    return float2(Rec709Luma(rgb), 0.5f * (rgb.r - rgb.b));
}

int2 ClampCoord(int2 p, uint2 size)
{
    return clamp(p, int2(0, 0), int2(int(size.x) - 1, int(size.y) - 1));
}

#endif
