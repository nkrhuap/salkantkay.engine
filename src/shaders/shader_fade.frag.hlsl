#include "common.hlsli"

struct VSOutput {
    float4 Position : SV_Position;
    float3 Normal   : NORMAL0;
    float3 Color    : COLOR0;
    float2 UV       : TEXCOORD0;
    float3 WorldPos : TEXCOORD1;
    float FadeFactor : TEXCOORD2;
};

// 4x4 Bayer ordered dither matrix normalized to [0, 1).
static const float bayer4x4[16] = {
     0.0 / 16.0,  8.0 / 16.0,  2.0 / 16.0, 10.0 / 16.0,
    12.0 / 16.0,  4.0 / 16.0, 14.0 / 16.0,  6.0 / 16.0,
     3.0 / 16.0, 11.0 / 16.0,  1.0 / 16.0,  9.0 / 16.0,
    15.0 / 16.0,  7.0 / 16.0, 13.0 / 16.0,  5.0 / 16.0
};

// Separate PSO variant for near-plane / camera-distance fade.
// Isolates `discard` so the main opaque pipeline keeps full Early-Z throughput.
float4 main(VSOutput input) : SV_Target0 {
    uint2 px = uint2(input.Position.xy) & 3u;
    float threshold = bayer4x4[px.y * 4u + px.x];
    if (input.FadeFactor <= threshold) {
        discard;
    }
    return float4(input.Color, 1.0);
}
