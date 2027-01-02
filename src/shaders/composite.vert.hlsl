struct VSOutput {
    float4 Position : SV_Position;
    float2 UV       : TEXCOORD0;
};

// Fullscreen triangle generated solely from SV_VertexID (no vertex buffer).
VSOutput main(uint vertex_id : SV_VertexID) {
    VSOutput output;
    float2 uv = float2((vertex_id << 1) & 2, vertex_id & 2);
    output.UV = uv;
    output.Position = float4(uv * 2.0 - 1.0, 0.0, 1.0);
    return output;
}
