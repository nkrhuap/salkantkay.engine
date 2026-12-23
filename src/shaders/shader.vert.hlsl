struct VSInput {
    float3 Position : POSITION0;
    float3 Color    : COLOR0;
};

struct VSOutput {
    float4 Position : SV_Position;
    float3 Color    : COLOR0;
    float3 WorldPos : TEXCOORD0;
    float FadeFactor : TEXCOORD1;
};

struct NkGpuInstance {
    float4 transform_row0;
    float4 transform_row1;
    float4 transform_row2;
    uint64_t mesh_handle;
    uint material_id;
    uint flags;
};

struct NkWeatherProfile {
    float4 sun_dir_intensity;
    float4 sun_color_fog_density;
    float4 fog_color_cloud_cover;
    float4 wind_dir_speed_wetness;
};

struct NkFrameConstants {
    float4 view_proj_r0;
    float4 view_proj_r1;
    float4 view_proj_r2;
    float4 view_proj_r3;
    float4 frustum_planes[6];
    float4 camera_pos_exposure;
    float4 fade_params; // x=d_min, y=d_max, z=time_sec, w=enable_culling
    NkWeatherProfile weather;
};

struct PushConstants {
    uint64_t instance_bda;
    uint64_t frame_constants_bda;
};

static const uint NK_INSTANCE_FLAG_CAMERA_FADE_ENABLED = 1u << 5;

[[vk::push_constant]]
PushConstants pc;

VSOutput main(VSInput input, uint instId : SV_InstanceID) {
    NkGpuInstance inst = vk::RawBufferLoad<NkGpuInstance>(
        pc.instance_bda + (uint64_t)instId * 64
    );

    float4 local_pos = float4(input.Position, 1.0);
    float3 world_pos = float3(
        dot(inst.transform_row0, local_pos),
        dot(inst.transform_row1, local_pos),
        dot(inst.transform_row2, local_pos)
    );

    float4 clip_pos = float4(world_pos, 1.0);
    float fade = 1.0;

    if (pc.frame_constants_bda != 0) {
        NkFrameConstants fc = vk::RawBufferLoad<NkFrameConstants>(pc.frame_constants_bda);
        float4 wp4 = float4(world_pos, 1.0);
        clip_pos = float4(
            dot(fc.view_proj_r0, wp4),
            dot(fc.view_proj_r1, wp4),
            dot(fc.view_proj_r2, wp4),
            dot(fc.view_proj_r3, wp4)
        );

        if ((inst.flags & NK_INSTANCE_FLAG_CAMERA_FADE_ENABLED) != 0 &&
            fc.fade_params.y > fc.fade_params.x) {
            float dist = distance(world_pos, fc.camera_pos_exposure.xyz);
            fade = saturate((dist - fc.fade_params.x) /
                            (fc.fade_params.y - fc.fade_params.x));
        }
    }

    VSOutput output;
    output.Position = clip_pos;
    output.Color = input.Color;
    output.WorldPos = world_pos;
    output.FadeFactor = fade;
    return output;
}
