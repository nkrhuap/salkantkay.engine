#ifndef NKRHUAP_COMMON_HLSLI
#define NKRHUAP_COMMON_HLSLI

#include "common_abi.hlsli"

struct NkPushConstants {
    uint64_t instance_bda;
    uint64_t frame_constants_bda;
};

struct DrawIndexedIndirectCommand {
    uint indexCount;
    uint instanceCount;
    uint firstIndex;
    int  vertexOffset;
    uint firstInstance;
};

struct CullPushConstants {
    uint64_t instance_bda;
    uint64_t frame_constants_bda;
    uint64_t mesh_meta_bda;
    uint instance_count;
    uint max_commands;
};

float3 nk_transform_point_affine(NkGpuInstance inst, float3 p) {
    float4 p4 = float4(p, 1.0);
    return float3(
        dot(inst.transform_row0, p4),
        dot(inst.transform_row1, p4),
        dot(inst.transform_row2, p4)
    );
}

float4 nk_mul_view_proj(NkFrameConstants fc, float3 world_pos) {
    float4 wp4 = float4(world_pos, 1.0);
    return float4(
        dot(fc.view_proj_r0, wp4),
        dot(fc.view_proj_r1, wp4),
        dot(fc.view_proj_r2, wp4),
        dot(fc.view_proj_r3, wp4)
    );
}

float4 nk_mul_prev_view_proj(NkFrameConstants fc, float3 prev_world_pos) {
    float4 wp4 = float4(prev_world_pos, 1.0);
    return float4(
        dot(fc.prev_view_proj_r0, wp4),
        dot(fc.prev_view_proj_r1, wp4),
        dot(fc.prev_view_proj_r2, wp4),
        dot(fc.prev_view_proj_r3, wp4)
    );
}

NkFrameAuxConstants nk_load_frame_aux(uint64_t frame_constants_bda) {
    return vk::RawBufferLoad<NkFrameAuxConstants>(
        frame_constants_bda + NK_FRAME_CONSTANTS_SIZE
    );
}

float nk_camera_fade(float3 world_pos, NkFrameConstants fc) {
    if (fc.fade_params.y <= fc.fade_params.x) {
        return 1.0;
    }
    float dist = distance(world_pos, fc.camera_pos_exposure.xyz);
    return saturate((dist - fc.fade_params.x) /
                    (fc.fade_params.y - fc.fade_params.x));
}

// ACES-inspired filmic curve for initial HDR -> swapchain composition.
float3 nk_tonemap_aces_approx(float3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

#endif // NKRHUAP_COMMON_HLSLI
