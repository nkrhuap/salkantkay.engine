pub use crate::ffi_abi::*;

#[repr(C)]
pub struct Application {
    _private: [u8; 0],
}

#[cfg_attr(feature = "static-lto", link(name = "nkrhuap", kind = "static"))]
#[cfg_attr(not(feature = "static-lto"), link(name = "nkrhuap", kind = "dylib"))]
unsafe extern "C" {
    pub fn nkrhuap_create_app(desc: *const EngineInitDesc) -> *mut Application;
    pub fn nkrhuap_resize(app: *mut Application, width: u32, height: u32);
    pub fn nkrhuap_load_meshes(
        app: *mut Application,
        descs: *const NkMeshUploadDesc,
        count: u32,
        out_handles: *mut NkMeshHandle,
    ) -> u32;
    #[allow(dead_code)]
    pub fn nkrhuap_load_meshes_soa(
        app: *mut Application,
        descs: *const NkMeshSoaUploadDesc,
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
    pub fn nkrhuap_set_frame_constants(
        app: *mut Application,
        constants: *const NkFrameConstants,
    );
    pub fn nkrhuap_set_frame_aux(
        app: *mut Application,
        aux: *const NkFrameAuxConstants,
    );
    #[allow(dead_code)]
    pub fn nkrhuap_submit_frame(
        app: *mut Application,
        batches: *const NkDrawBatch,
        batch_count: u32,
    );
    pub fn nkrhuap_submit_frame_indirect(app: *mut Application, instance_count: u32);
    #[allow(dead_code)]
    pub fn nkrhuap_get_gpu_timings(
        app: *mut Application,
        out_gfx_ms: *mut f32,
        out_compute_ms: *mut f32,
    ) -> bool;
    #[allow(dead_code)]
    pub fn nkrhuap_render_frame(app: *mut Application);
    pub fn nkrhuap_destroy_app(app: *mut Application);
}
