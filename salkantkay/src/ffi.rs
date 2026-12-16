use std::ffi::c_void;

pub type NkMeshHandle = u64;
pub const NK_INVALID_MESH_HANDLE: NkMeshHandle = 0;

#[repr(C)]
pub struct Application {
    _private: [u8; 0],
}

#[repr(C)]
pub struct EngineInitDesc {
    pub window_handle: *mut c_void,
    pub display_handle: *mut c_void,
    pub width: u32,
    pub height: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NkVertex {
    pub position: [f32; 3],
    pub color: [f32; 3],
}

/// 64 bytes exact (1 cache line): 3x4 affine row-major transform + handle + metadata.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct NkGpuInstance {
    pub transform_row0: [f32; 4],
    pub transform_row1: [f32; 4],
    pub transform_row2: [f32; 4],
    pub mesh_handle: NkMeshHandle,
    pub material_id: u32,
    pub flags: u32,
}

#[repr(C)]
pub struct NkMeshUploadDesc {
    pub vertices: *const NkVertex,
    pub vertex_count: u32,
    pub indices: *const u32,
    pub index_count: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct NkDrawBatch {
    pub mesh_handle: NkMeshHandle,
    pub first_instance: u32,
    pub instance_count: u32,
}

#[repr(C)]
pub struct NkFrameWriteArena {
    pub instances: *mut NkGpuInstance,
    pub max_instances: u32,
    pub _pad: u32,
}

const _: () = {
    assert!(std::mem::size_of::<NkVertex>() == 24);
    assert!(std::mem::align_of::<NkVertex>() == 4);
    assert!(std::mem::size_of::<NkGpuInstance>() == 64);
    assert!(std::mem::align_of::<NkGpuInstance>() == 8);
    assert!(std::mem::offset_of!(NkGpuInstance, mesh_handle) == 48);
    assert!(std::mem::offset_of!(NkGpuInstance, material_id) == 56);
    assert!(std::mem::offset_of!(NkGpuInstance, flags) == 60);
    assert!(std::mem::size_of::<NkMeshUploadDesc>() == 24);
    assert!(std::mem::size_of::<NkDrawBatch>() == 16);
    assert!(std::mem::size_of::<NkFrameWriteArena>() == 16);
};

#[link(name = "nkrhuap", kind = "dylib")]
unsafe extern "C" {
    pub fn nkrhuap_create_app(desc: *const EngineInitDesc) -> *mut Application;
    pub fn nkrhuap_resize(app: *mut Application, width: u32, height: u32);
    pub fn nkrhuap_load_meshes(
        app: *mut Application,
        descs: *const NkMeshUploadDesc,
        count: u32,
        out_handles: *mut NkMeshHandle,
    ) -> u32;
    pub fn nkrhuap_release_meshes(
        app: *mut Application,
        handles: *const NkMeshHandle,
        count: u32,
    );
    pub fn nkrhuap_begin_frame(
        app: *mut Application,
        out_arena: *mut NkFrameWriteArena,
    ) -> bool;
    pub fn nkrhuap_submit_frame(
        app: *mut Application,
        batches: *const NkDrawBatch,
        batch_count: u32,
    );
    #[allow(dead_code)]
    pub fn nkrhuap_render_frame(app: *mut Application);
    pub fn nkrhuap_destroy_app(app: *mut Application);
}
