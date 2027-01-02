// Single-source-of-truth ABI codegen for C++23, Rust, and HLSL.
// Executed directly from build.rs with zero external crate dependencies.

use std::fs;
use std::path::Path;

const FLAGS: &[(&str, u32)] = &[
    ("NK_INSTANCE_FLAG_FOLIAGE_CUTOUT", 1u32 << 0),
    ("NK_INSTANCE_FLAG_DOUBLE_SIDED", 1u32 << 1),
    ("NK_INSTANCE_FLAG_WETNESS_AFFECTED", 1u32 << 2),
    ("NK_INSTANCE_FLAG_WIND_ANIMATED", 1u32 << 3),
    ("NK_INSTANCE_FLAG_CAST_SHADOW", 1u32 << 4),
    ("NK_INSTANCE_FLAG_CAMERA_FADE_ENABLED", 1u32 << 5),
    ("NK_INSTANCE_FLAG_LOCKON_OCCLUDER", 1u32 << 6),
];

#[derive(Clone, Copy)]
enum FieldTy {
    VoidPtr,
    ConstStructPtr(&'static str),
    MutStructPtr(&'static str),
    ConstU32Ptr,
    U32,
    #[allow(dead_code)]
    U64,
    F32,
    MeshHandle,
    F32x2,
    F32x3,
    F32x4,
    F32x16,
    F32x4x6,
    Struct(&'static str),
}

struct Field {
    name: &'static str,
    ty: FieldTy,
    assert_offset: Option<usize>,
}

struct StructDef {
    name: &'static str,
    doc: &'static str,
    cpp_align: Option<usize>,
    size: usize,
    align: Option<usize>,
    emit_hlsl: bool,
    fields: &'static [Field],
}

const STRUCTS: &[StructDef] = &[
    StructDef {
        name: "EngineInitDesc",
        doc: "Native window initialization descriptor passed from Rust frontend.",
        cpp_align: None,
        size: 24,
        align: Some(8),
        emit_hlsl: false,
        fields: &[
            Field { name: "window_handle", ty: FieldTy::VoidPtr, assert_offset: Some(0) },
            Field { name: "display_handle", ty: FieldTy::VoidPtr, assert_offset: Some(8) },
            Field { name: "width", ty: FieldTy::U32, assert_offset: Some(16) },
            Field { name: "height", ty: FieldTy::U32, assert_offset: Some(20) },
        ],
    },
    StructDef {
        name: "NkVertex",
        doc: "Legacy AoS vertex (24 bytes).",
        cpp_align: None,
        size: 24,
        align: Some(4),
        emit_hlsl: false,
        fields: &[
            Field { name: "position", ty: FieldTy::F32x3, assert_offset: Some(0) },
            Field { name: "color", ty: FieldTy::F32x3, assert_offset: Some(12) },
        ],
    },
    StructDef {
        name: "NkVertexPos",
        doc: "SoA position stream (12 bytes/vertex) for depth-only, CSM, and Hi-Z passes.",
        cpp_align: None,
        size: 12,
        align: Some(4),
        emit_hlsl: true,
        fields: &[
            Field { name: "position", ty: FieldTy::F32x3, assert_offset: Some(0) },
        ],
    },
    StructDef {
        name: "NkVertexAttr",
        doc: "SoA attribute stream (32 bytes/vertex): normal + color + uv.",
        cpp_align: None,
        size: 32,
        align: Some(4),
        emit_hlsl: true,
        fields: &[
            Field { name: "normal", ty: FieldTy::F32x3, assert_offset: Some(0) },
            Field { name: "color", ty: FieldTy::F32x3, assert_offset: Some(12) },
            Field { name: "uv", ty: FieldTy::F32x2, assert_offset: Some(24) },
        ],
    },
    StructDef {
        name: "NkGpuInstance",
        doc: "64 bytes exact (1 L1 cache line): 3x4 affine row-major matrix + handle + bindless material + flags.",
        cpp_align: None,
        size: 64,
        align: Some(8),
        emit_hlsl: true,
        fields: &[
            Field { name: "transform_row0", ty: FieldTy::F32x4, assert_offset: Some(0) },
            Field { name: "transform_row1", ty: FieldTy::F32x4, assert_offset: Some(16) },
            Field { name: "transform_row2", ty: FieldTy::F32x4, assert_offset: Some(32) },
            Field { name: "mesh_handle", ty: FieldTy::MeshHandle, assert_offset: Some(48) },
            Field { name: "material_id", ty: FieldTy::U32, assert_offset: Some(56) },
            Field { name: "flags", ty: FieldTy::U32, assert_offset: Some(60) },
        ],
    },
    StructDef {
        name: "NkWeatherProfile",
        doc: "64 bytes exact (1 L1 cache line): interpolatable weather POD uploaded via ReBAR/WC.",
        cpp_align: None,
        size: 64,
        align: Some(4),
        emit_hlsl: true,
        fields: &[
            Field { name: "sun_dir_intensity", ty: FieldTy::F32x4, assert_offset: Some(0) },
            Field { name: "sun_color_fog_density", ty: FieldTy::F32x4, assert_offset: Some(16) },
            Field { name: "fog_color_cloud_cover", ty: FieldTy::F32x4, assert_offset: Some(32) },
            Field { name: "wind_dir_speed_wetness", ty: FieldTy::F32x4, assert_offset: Some(48) },
        ],
    },
    StructDef {
        name: "NkCameraMotion",
        doc: "64 bytes exact (1 L1 cache line): camera angular/linear velocity and camera-relative delta for temporal fog/MLP.",
        cpp_align: None,
        size: 64,
        align: Some(4),
        emit_hlsl: true,
        fields: &[
            Field { name: "angular_vel_linear_speed", ty: FieldTy::F32x4, assert_offset: Some(0) },
            Field { name: "prev_camera_delta_flags", ty: FieldTy::F32x4, assert_offset: Some(16) },
            Field { name: "jitter_and_z", ty: FieldTy::F32x4, assert_offset: Some(32) },
            Field { name: "reserved", ty: FieldTy::F32x4, assert_offset: Some(48) },
        ],
    },
    StructDef {
        name: "NkFrameConstants",
        doc: "256 bytes exact (4 L1 cache lines): camera-relative view_proj, prev_view_proj, frustum planes, exposure, and fade params.",
        cpp_align: None,
        size: 256,
        align: Some(4),
        emit_hlsl: true,
        fields: &[
            Field { name: "view_proj", ty: FieldTy::F32x16, assert_offset: Some(0) },
            Field { name: "prev_view_proj", ty: FieldTy::F32x16, assert_offset: Some(64) },
            Field { name: "frustum_planes", ty: FieldTy::F32x4x6, assert_offset: Some(128) },
            Field { name: "camera_pos_exposure", ty: FieldTy::F32x4, assert_offset: Some(224) },
            Field { name: "fade_params", ty: FieldTy::F32x4, assert_offset: Some(240) },
        ],
    },
    StructDef {
        name: "NkFrameAuxConstants",
        doc: "128 bytes exact (2 L1 cache lines): contiguous weather + camera motion payload placed at frame_constants_bda + 256.",
        cpp_align: None,
        size: 128,
        align: Some(4),
        emit_hlsl: true,
        fields: &[
            Field { name: "weather", ty: FieldTy::Struct("NkWeatherProfile"), assert_offset: Some(0) },
            Field { name: "motion", ty: FieldTy::Struct("NkCameraMotion"), assert_offset: Some(64) },
        ],
    },
    StructDef {
        name: "NkMeshUploadDesc",
        doc: "Legacy AoS mesh upload descriptor (24 bytes, zero padding).",
        cpp_align: None,
        size: 24,
        align: Some(8),
        emit_hlsl: false,
        fields: &[
            Field { name: "vertices", ty: FieldTy::ConstStructPtr("NkVertex"), assert_offset: Some(0) },
            Field { name: "indices", ty: FieldTy::ConstU32Ptr, assert_offset: Some(8) },
            Field { name: "vertex_count", ty: FieldTy::U32, assert_offset: Some(16) },
            Field { name: "index_count", ty: FieldTy::U32, assert_offset: Some(20) },
        ],
    },
    StructDef {
        name: "NkMeshSoaUploadDesc",
        doc: "SoA mesh upload descriptor (32 bytes, zero padding): separate position and attribute streams.",
        cpp_align: None,
        size: 32,
        align: Some(8),
        emit_hlsl: false,
        fields: &[
            Field { name: "positions", ty: FieldTy::ConstStructPtr("NkVertexPos"), assert_offset: Some(0) },
            Field { name: "attributes", ty: FieldTy::ConstStructPtr("NkVertexAttr"), assert_offset: Some(8) },
            Field { name: "indices", ty: FieldTy::ConstU32Ptr, assert_offset: Some(16) },
            Field { name: "vertex_count", ty: FieldTy::U32, assert_offset: Some(24) },
            Field { name: "index_count", ty: FieldTy::U32, assert_offset: Some(28) },
        ],
    },
    StructDef {
        name: "NkDrawBatch",
        doc: "CPU-submitted instanced draw batch (16 bytes).",
        cpp_align: None,
        size: 16,
        align: Some(8),
        emit_hlsl: false,
        fields: &[
            Field { name: "mesh_handle", ty: FieldTy::MeshHandle, assert_offset: Some(0) },
            Field { name: "first_instance", ty: FieldTy::U32, assert_offset: Some(8) },
            Field { name: "instance_count", ty: FieldTy::U32, assert_offset: Some(12) },
        ],
    },
    StructDef {
        name: "NkFrameWriteArena",
        doc: "Zero-copy write-only ReBAR/WC frame instance arena handle (16 bytes).",
        cpp_align: None,
        size: 16,
        align: Some(8),
        emit_hlsl: false,
        fields: &[
            Field { name: "instances", ty: FieldTy::MutStructPtr("NkGpuInstance"), assert_offset: Some(0) },
            Field { name: "max_instances", ty: FieldTy::U32, assert_offset: Some(8) },
            Field { name: "_pad", ty: FieldTy::U32, assert_offset: Some(12) },
        ],
    },
    StructDef {
        name: "GpuMeshRecord",
        doc: "GPU-resident mesh record for compute culling (32 bytes: 2 per cache line).",
        cpp_align: Some(32),
        size: 32,
        align: Some(32),
        emit_hlsl: true,
        fields: &[
            Field { name: "bound_center", ty: FieldTy::F32x3, assert_offset: Some(0) },
            Field { name: "bound_radius", ty: FieldTy::F32, assert_offset: Some(12) },
            Field { name: "vertex_offset", ty: FieldTy::U32, assert_offset: Some(16) },
            Field { name: "first_index", ty: FieldTy::U32, assert_offset: Some(20) },
            Field { name: "index_count", ty: FieldTy::U32, assert_offset: Some(24) },
            Field { name: "_pad", ty: FieldTy::U32, assert_offset: Some(28) },
        ],
    },
];

fn write_if_changed(path: &Path, content: &str) {
    if let Ok(existing) = fs::read_to_string(path)
        && existing == content
    {
        return;
    }
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent).expect("Falha ao criar diretório pai para ABI gerada");
    }
    fs::write(path, content).expect("Falha ao gravar arquivo ABI gerado");
}

fn gen_cpp_header() -> String {
    let mut out = String::new();
    out.push_str("// @generated by salkantkay/abi_codegen.rs — DO NOT EDIT MANUALLY.\n");
    out.push_str("#pragma once\n\n");
    out.push_str("#include <stddef.h>\n#include <stdint.h>\n\n");
    out.push_str("typedef uint64_t NkMeshHandle;\n");
    out.push_str("constexpr NkMeshHandle NK_INVALID_MESH_HANDLE = 0;\n\n");

    for (name, val) in FLAGS {
        out.push_str(&format!("constexpr uint32_t {name} = 0x{val:X}u;\n"));
    }
    out.push('\n');

    out.push_str("extern \"C\" {\n\n");
    for s in STRUCTS {
        out.push_str(&format!("// {}\n", s.doc));
        if let Some(al) = s.cpp_align {
            out.push_str(&format!("struct alignas({al}) {} {{\n", s.name));
        } else {
            out.push_str(&format!("struct {} {{\n", s.name));
        }
        for f in s.fields {
            let line = match f.ty {
                FieldTy::VoidPtr => format!("  void *{};", f.name),
                FieldTy::ConstStructPtr(t) => format!("  const {t} *{};", f.name),
                FieldTy::MutStructPtr(t) => format!("  {t} *{};", f.name),
                FieldTy::ConstU32Ptr => format!("  const uint32_t *{};", f.name),
                FieldTy::U32 => format!("  uint32_t {};", f.name),
                FieldTy::U64 => format!("  uint64_t {};", f.name),
                FieldTy::F32 => format!("  float {};", f.name),
                FieldTy::MeshHandle => format!("  NkMeshHandle {};", f.name),
                FieldTy::F32x2 => format!("  float {}[2];", f.name),
                FieldTy::F32x3 => format!("  float {}[3];", f.name),
                FieldTy::F32x4 => format!("  float {}[4];", f.name),
                FieldTy::F32x16 => format!("  float {}[16];", f.name),
                FieldTy::F32x4x6 => format!("  float {}[6][4];", f.name),
                FieldTy::Struct(t) => format!("  {t} {};", f.name),
            };
            out.push_str(&line);
            out.push('\n');
        }
        out.push_str("};\n");
        out.push_str(&format!(
            "static_assert(sizeof({}) == {}, \"ABI size mismatch for {}\");\n",
            s.name, s.size, s.name
        ));
        if let Some(al) = s.align {
            out.push_str(&format!(
                "static_assert(alignof({}) == {}, \"ABI align mismatch for {}\");\n",
                s.name, al, s.name
            ));
        }
        for f in s.fields {
            if let Some(off) = f.assert_offset {
                out.push_str(&format!(
                    "static_assert(offsetof({}, {}) == {}, \"ABI offset mismatch for {}.{}\");\n",
                    s.name, f.name, off, s.name, f.name
                ));
            }
        }
        out.push('\n');
    }
    out.push_str("} // extern \"C\"\n");
    out
}

fn gen_rust_module() -> String {
    let mut out = String::new();
    out.push_str("// @generated by salkantkay/abi_codegen.rs — DO NOT EDIT MANUALLY.\n\n");
    out.push_str("use std::ffi::c_void;\n\n");
    out.push_str("pub type NkMeshHandle = u64;\n");
    out.push_str("pub const NK_INVALID_MESH_HANDLE: NkMeshHandle = 0;\n\n");

    for (name, val) in FLAGS {
        out.push_str("#[allow(dead_code)]\n");
        out.push_str(&format!("pub const {name}: u32 = 0x{val:X};\n"));
    }
    out.push('\n');

    for s in STRUCTS {
        out.push_str(&format!("/// {}\n", s.doc));
        if let Some(al) = s.cpp_align {
            out.push_str(&format!("#[repr(C, align({al}))]\n"));
        } else {
            out.push_str("#[repr(C)]\n");
        }
        out.push_str("#[derive(Clone, Copy)]\n");
        out.push_str("#[allow(dead_code)]\n");
        out.push_str(&format!("pub struct {} {{\n", s.name));
        for f in s.fields {
            let ty_str: String = match f.ty {
                FieldTy::VoidPtr => "*mut c_void".to_string(),
                FieldTy::ConstStructPtr(t) => format!("*const {t}"),
                FieldTy::MutStructPtr(t) => format!("*mut {t}"),
                FieldTy::ConstU32Ptr => "*const u32".to_string(),
                FieldTy::U32 => "u32".to_string(),
                FieldTy::U64 => "u64".to_string(),
                FieldTy::F32 => "f32".to_string(),
                FieldTy::MeshHandle => "NkMeshHandle".to_string(),
                FieldTy::F32x2 => "[f32; 2]".to_string(),
                FieldTy::F32x3 => "[f32; 3]".to_string(),
                FieldTy::F32x4 => "[f32; 4]".to_string(),
                FieldTy::F32x16 => "[f32; 16]".to_string(),
                FieldTy::F32x4x6 => "[[f32; 4]; 6]".to_string(),
                FieldTy::Struct(t) => t.to_string(),
            };
            out.push_str(&format!("    pub {}: {},\n", f.name, ty_str));
        }
        out.push_str("}\n");
        out.push_str("const _: () = {\n");
        out.push_str(&format!(
            "    assert!(std::mem::size_of::<{}>() == {});\n",
            s.name, s.size
        ));
        if let Some(al) = s.align {
            out.push_str(&format!(
                "    assert!(std::mem::align_of::<{}>() == {});\n",
                s.name, al
            ));
        }
        for f in s.fields {
            if let Some(off) = f.assert_offset {
                out.push_str(&format!(
                    "    assert!(std::mem::offset_of!({}, {}) == {});\n",
                    s.name, f.name, off
                ));
            }
        }
        out.push_str("};\n\n");
    }
    out
}

fn gen_hlsl_header() -> String {
    let mut out = String::new();
    out.push_str("// @generated by salkantkay/abi_codegen.rs — DO NOT EDIT MANUALLY.\n");
    out.push_str("#ifndef NKRHUAP_COMMON_ABI_HLSLI\n");
    out.push_str("#define NKRHUAP_COMMON_ABI_HLSLI\n\n");

    for (name, val) in FLAGS {
        out.push_str(&format!("static const uint {name} = 0x{val:X}u;\n"));
    }
    out.push('\n');

    for s in STRUCTS.iter().filter(|s| s.emit_hlsl) {
        out.push_str(&format!("static const uint {}_SIZE = {}u;\n", to_upper_snake(s.name), s.size));
        out.push_str(&format!("// {}\n", s.doc));
        out.push_str(&format!("struct {} {{\n", s.name));
        for f in s.fields {
            let line = match f.ty {
                FieldTy::U32 => format!("    uint {};", f.name),
                FieldTy::U64 | FieldTy::MeshHandle => format!("    uint64_t {};", f.name),
                FieldTy::F32 => format!("    float {};", f.name),
                FieldTy::F32x2 => format!("    float2 {};", f.name),
                FieldTy::F32x3 => format!("    float3 {};", f.name),
                FieldTy::F32x4 => format!("    float4 {};", f.name),
                FieldTy::F32x16 => format!(
                    "    float4 {0}_r0;\n    float4 {0}_r1;\n    float4 {0}_r2;\n    float4 {0}_r3;",
                    f.name
                ),
                FieldTy::F32x4x6 => format!("    float4 {}[6];", f.name),
                FieldTy::Struct(t) => format!("    {t} {};", f.name),
                _ => continue,
            };
            out.push_str(&line);
            out.push('\n');
        }
        out.push_str("};\n\n");
    }

    out.push_str("#endif // NKRHUAP_COMMON_ABI_HLSLI\n");
    out
}

fn to_upper_snake(name: &str) -> String {
    let mut out = String::new();
    for (i, ch) in name.chars().enumerate() {
        if ch.is_uppercase() && i > 0 {
            out.push('_');
        }
        out.push(ch.to_ascii_uppercase());
    }
    out
}

pub fn generate_all(root_dir: &Path, manifest_dir: &Path) {
    write_if_changed(&root_dir.join("include").join("nkrhuap_abi.hpp"), &gen_cpp_header());
    write_if_changed(&manifest_dir.join("src").join("ffi_abi.rs"), &gen_rust_module());
    write_if_changed(
        &root_dir.join("src").join("shaders").join("common_abi.hlsli"),
        &gen_hlsl_header(),
    );
}
