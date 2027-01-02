#include "common.hlsli"

struct VSOutput {
    float4 Position : SV_Position;
    float3 Normal   : NORMAL0;
    float3 Color    : COLOR0;
    float2 UV       : TEXCOORD0;
    float3 WorldPos : TEXCOORD1;
    float FadeFactor : TEXCOORD2;
};

// Pure opaque pass: zero `discard` preserves hardware Early-Z / Hi-Z culling.
float4 main(VSOutput input) : SV_Target0 {
    return float4(input.Color, 1.0);
}
