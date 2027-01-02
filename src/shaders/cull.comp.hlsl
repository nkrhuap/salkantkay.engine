#include "common.hlsli"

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
            pc.instance_bda + (uint64_t)idx * NK_GPU_INSTANCE_SIZE
        );
        if (inst.mesh_handle != 0) {
            uint mesh_idx = (uint)(inst.mesh_handle & 0xFFFFFFFFull);
            rec = vk::RawBufferLoad<GpuMeshRecord>(
                pc.mesh_meta_bda + (uint64_t)mesh_idx * GPU_MESH_RECORD_SIZE
            );
            visible = (rec.index_count > 0);

            if (visible && pc.frame_constants_bda != 0) {
                NkFrameConstants fc = vk::RawBufferLoad<NkFrameConstants>(pc.frame_constants_bda);
                if (fc.fade_params.w > 0.5) {
                    float3 world_center = nk_transform_point_affine(inst, rec.bound_center);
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
