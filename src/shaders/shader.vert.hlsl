#include "common.hlsli"

struct VSInput {
    float3 Position : POSITION0;
    float3 Normal   : NORMAL0;
    float3 Color    : COLOR0;
    float2 UV       : TEXCOORD0;
};

struct VSOutput {
    float4 Position : SV_Position;
    float3 Normal   : NORMAL0;
    float3 Color    : COLOR0;
    float2 UV       : TEXCOORD0;
    float3 WorldPos : TEXCOORD1;
    float FadeFactor : TEXCOORD2;
};

[[vk::push_constant]]
NkPushConstants pc;

VSOutput main(VSInput input, uint instId : SV_InstanceID) {
    NkGpuInstance inst = vk::RawBufferLoad<NkGpuInstance>(
        pc.instance_bda + (uint64_t)instId * NK_GPU_INSTANCE_SIZE
    );

    float3 world_pos = nk_transform_point_affine(inst, input.Position);
    float3 world_normal = normalize(float3(
        dot(inst.transform_row0.xyz, input.Normal),
        dot(inst.transform_row1.xyz, input.Normal),
        dot(inst.transform_row2.xyz, input.Normal)
    ));

    float4 clip_pos = float4(world_pos, 1.0);
    float fade = 1.0;

    if (pc.frame_constants_bda != 0) {
        NkFrameConstants fc = vk::RawBufferLoad<NkFrameConstants>(pc.frame_constants_bda);
        clip_pos = nk_mul_view_proj(fc, world_pos);
        if ((inst.flags & NK_INSTANCE_FLAG_CAMERA_FADE_ENABLED) != 0) {
            fade = nk_camera_fade(world_pos, fc);
        }
    }

    VSOutput output;
    output.Position = clip_pos;
    output.Normal = world_normal;
    output.Color = input.Color;
    output.UV = input.UV;
    output.WorldPos = world_pos;
    output.FadeFactor = fade;
    return output;
}
