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

struct GpuMeshRecord {
    float3 bound_center;
    float bound_radius;
    uint vertex_offset;
    uint first_index;
    uint index_count;
    uint _pad;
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

[[vk::push_constant]]
CullPushConstants pc;

[[vk::binding(0, 0)]] RWStructuredBuffer<DrawIndexedIndirectCommand> out_commands;
[[vk::binding(1, 0)]] RWStructuredBuffer<uint> out_count;

[numthreads(64, 1, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    uint idx = dtid.x;
    bool visible = false;
    GpuMeshRecord rec = (GpuMeshRecord)0;

    if (idx < pc.instance_count) {
        NkGpuInstance inst = vk::RawBufferLoad<NkGpuInstance>(
            pc.instance_bda + (uint64_t)idx * 64
        );
        if (inst.mesh_handle != 0) {
            uint mesh_idx = (uint)(inst.mesh_handle & 0xFFFFFFFFull);
            rec = vk::RawBufferLoad<GpuMeshRecord>(
                pc.mesh_meta_bda + (uint64_t)mesh_idx * 32
            );
            visible = (rec.index_count > 0);

            if (visible && pc.frame_constants_bda != 0) {
                NkFrameConstants fc = vk::RawBufferLoad<NkFrameConstants>(pc.frame_constants_bda);
                if (fc.fade_params.w > 0.5) {
                    float4 c4 = float4(rec.bound_center, 1.0);
                    float3 world_center = float3(
                        dot(inst.transform_row0, c4),
                        dot(inst.transform_row1, c4),
                        dot(inst.transform_row2, c4)
                    );
                    float sx = length(inst.transform_row0.xyz);
                    float sy = length(inst.transform_row1.xyz);
                    float sz = length(inst.transform_row2.xyz);
                    float world_radius = rec.bound_radius * max(sx, max(sy, sz));

                    [unroll]
                    for (uint p = 0; p < 6; ++p) {
                        float4 plane = fc.frustum_planes[p];
                        if (dot(plane.xyz, world_center) + plane.w < -world_radius) {
                            visible = false;
                        }
                    }
                }
            }
        }
    }

    // Wavefront/subgroup compaction: exactly 1 global atomic per wave.
    uint wave_visible = WaveActiveCountBits(visible);
    uint wave_offset = 0;
    if (WaveIsFirstLane() && wave_visible > 0) {
        InterlockedAdd(out_count[0], wave_visible, wave_offset);
    }
    wave_offset = WaveReadLaneFirst(wave_offset);

    if (visible) {
        uint slot = wave_offset + WavePrefixCountBits(visible);
        if (slot < pc.max_commands) {
            DrawIndexedIndirectCommand cmd;
            cmd.indexCount = rec.index_count;
            cmd.instanceCount = 1;
            cmd.firstIndex = rec.first_index;
            cmd.vertexOffset = (int)rec.vertex_offset;
            cmd.firstInstance = idx;
            out_commands[slot] = cmd;
        }
    }
}
