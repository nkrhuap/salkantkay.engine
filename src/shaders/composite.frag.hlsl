#include "common.hlsli"

struct VSOutput {
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

struct CompositePush {
    float exposure;
    float _pad0;
    float _pad1;
    float _pad2;
};

[[vk::push_constant]]
CompositePush pc;

[[vk::binding(0, 0)]] Texture2D<float4> g_hdr_color;
[[vk::binding(1, 0)]] SamplerState g_linear_clamp;

float4 main(VSOutput input) : SV_Target0 {
    float3 hdr = g_hdr_color.Sample(g_linear_clamp, input.UV).rgb;
    float3 mapped = nk_tonemap_aces_approx(max(hdr * pc.exposure, 0.0));
    return float4(mapped, 1.0);
}
