struct VSInput {
    float3 Position : POSITION0;
    float3 Color    : COLOR0;
};

struct VSOutput {
    float4 Position : SV_Position;
    float3 Color    : COLOR0;
};

struct NkGpuInstance {
    float4 transform_row0;
    float4 transform_row1;
    float4 transform_row2;
    uint64_t mesh_handle;
    uint material_id;
    uint flags;
};

struct PushConstants {
    uint64_t instance_bda;
    uint64_t reserved;
};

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

    VSOutput output;
    output.Position = float4(world_pos, 1.0);
    output.Color = input.Color;
    return output;
}
