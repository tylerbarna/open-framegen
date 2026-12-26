#ifndef OFG_NEURAL_COMMON_HLSLI
#define OFG_NEURAL_COMMON_HLSLI

// Shared by the generated network passes. Levels are 1/8, 1/16, 1/32 and 1/64 of the frame size.
cbuffer NeuralParams : register(b0)
{
    uint2 level_size;   // size of the level this pass writes
    uint2 coarse_size;  // size of the next coarser level
    uint2 fine_size;    // 1/4 of the frame size, where the app's motion lives
    float phase;        // moment of the generated frame, 0 to 1
    float neural_pad;
};

SamplerState LinearClamp : register(s0);

float4 Leaky(float4 x)
{
    return max(x, 0.1f * x);
}

float Sigmoid(float x)
{
    return 1.0f / (1.0f + exp(-x));
}

int2 ClampTo(uint2 p, uint2 size)
{
    return int2(min(p, size - 1u));
}

// Motion between the frames -> where to look in the frame before (xy) and after (zw)
float4 Split(float2 v)
{
    return float4(-phase * v, (1.0f - phase) * v);
}

// The app's motion at 1/8 size, in pixels of that size.
float2 HardwareAt(Texture2D<float2> motion, float2 pos)
{
    return motion.SampleLevel(LinearClamp, pos * 2.0f / float2(fine_size), 0.0f) / 8.0f;
}

// Average of the app's motion over one pixel of a level k times coarser than 1/8, in pixels of that level.
float2 HardwareAt(Texture2D<float2> motion, float2 pos, uint k)
{
    float2 corner = (pos - 0.5f) * (2.0f * k);
    float2 sum = 0.0f;
    uint count = k * k;
    for (uint i = 0u; i < count; ++i)
        sum += motion.SampleLevel(LinearClamp, (corner + 2.0f * float2(i % k, i / k) + 1.0f) / float2(fine_size), 0.0f);
    return sum / float(count) / (8.0f * k);
}

#endif
