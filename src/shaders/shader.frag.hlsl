struct VSOutput {
    float4 Position : SV_Position;
    float3 Color    : COLOR0;
    float3 WorldPos : TEXCOORD0;
    float FadeFactor : TEXCOORD1;
};

// Pure opaque pass: zero `discard` preserves hardware Early-Z / Hi-Z culling.
float4 main(VSOutput input) : SV_Target0 {
    return float4(input.Color, 1.0);
}
