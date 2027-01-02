mod ffi;
mod ffi_abi;
mod window;

use ffi::{
    Application, EngineInitDesc, NK_INVALID_MESH_HANDLE, NkCameraMotion, NkFrameAuxConstants,
    NkFrameConstants, NkFrameWriteArena, NkGpuInstance, NkMeshHandle, NkMeshUploadDesc, NkVertex,
    NkWeatherProfile, nkrhuap_begin_frame, nkrhuap_create_app, nkrhuap_destroy_app,
    nkrhuap_load_meshes, nkrhuap_release_meshes, nkrhuap_resize, nkrhuap_set_frame_aux,
    nkrhuap_set_frame_constants, nkrhuap_submit_frame_indirect,
};
use std::cell::RefCell;
use std::marker::PhantomData;
use std::ptr::NonNull;
use std::rc::Rc;
use std::time::Instant;
use window::SdlWindow;

type ReleaseQueue = Rc<RefCell<Vec<NkMeshHandle>>>;

/// Typed RAII handle whose `Drop` queues batch release instead of issuing 1 FFI call per mesh.
struct MeshHandle {
    id: NkMeshHandle,
    release_queue: ReleaseQueue,
}

impl MeshHandle {
    fn id(&self) -> NkMeshHandle {
        self.id
    }
}

impl Drop for MeshHandle {
    fn drop(&mut self) {
        if self.id != NK_INVALID_MESH_HANDLE {
            self.release_queue.borrow_mut().push(self.id);
            self.id = NK_INVALID_MESH_HANDLE;
        }
    }
}

/// Write-only view into persistent ReBAR / Write-Combined GPU memory.
/// Never exposes `&[NkGpuInstance]` or `&mut [NkGpuInstance]` to prevent uncached PCIe reads.
struct WriteOnlyFrameSlice<'a> {
    ptr: *mut NkGpuInstance,
    capacity: u32,
    written: u32,
    _marker: PhantomData<&'a mut Engine>,
}

impl<'a> WriteOnlyFrameSlice<'a> {
    #[inline]
    fn push(&mut self, instance: NkGpuInstance) -> Option<u32> {
        if self.written >= self.capacity {
            return None;
        }
        let idx = self.written;
        unsafe {
            // Sequential write-only store targeting WC/ReBAR write-combining buffers.
            self.ptr.add(idx as usize).write(instance);
        }
        self.written += 1;
        Some(idx)
    }

    #[inline]
    fn written_count(&self) -> u32 {
        self.written
    }
}

struct Engine {
    app: NonNull<Application>,
    release_queue: ReleaseQueue,
}

impl Engine {
    fn new(desc: &EngineInitDesc) -> Result<Self, &'static str> {
        let ptr = unsafe { nkrhuap_create_app(desc) };
        NonNull::new(ptr)
            .map(|app| Self {
                app,
                release_queue: Rc::new(RefCell::new(Vec::with_capacity(128))),
            })
            .ok_or("Erro ao inicializar engine.")
    }

    fn resize(&self, width: u32, height: u32) {
        unsafe { nkrhuap_resize(self.app.as_ptr(), width, height) };
    }

    fn load_mesh(&self, vertices: &[NkVertex], indices: &[u32]) -> Option<MeshHandle> {
        let desc = NkMeshUploadDesc {
            vertices: vertices.as_ptr(),
            indices: indices.as_ptr(),
            vertex_count: u32::try_from(vertices.len()).ok()?,
            index_count: u32::try_from(indices.len()).ok()?,
        };
        let mut handle = NK_INVALID_MESH_HANDLE;
        let loaded = unsafe { nkrhuap_load_meshes(self.app.as_ptr(), &desc, 1, &mut handle) };
        if loaded == 1 && handle != NK_INVALID_MESH_HANDLE {
            Some(MeshHandle {
                id: handle,
                release_queue: Rc::clone(&self.release_queue),
            })
        } else {
            None
        }
    }

    fn flush_releases(&self) {
        let mut queue = self.release_queue.borrow_mut();
        if !queue.is_empty() {
            unsafe {
                nkrhuap_release_meshes(
                    self.app.as_ptr(),
                    queue.as_ptr(),
                    queue.len() as u32,
                );
            }
            queue.clear();
        }
    }

    fn begin_frame(&mut self) -> Option<WriteOnlyFrameSlice<'_>> {
        self.flush_releases();
        let mut arena = NkFrameWriteArena {
            instances: std::ptr::null_mut(),
            max_instances: 0,
            _pad: 0,
        };
        let ok = unsafe { nkrhuap_begin_frame(self.app.as_ptr(), &mut arena) };
        if !ok || arena.instances.is_null() || arena.max_instances == 0 {
            return None;
        }
        Some(WriteOnlyFrameSlice {
            ptr: arena.instances,
            capacity: arena.max_instances,
            written: 0,
            _marker: PhantomData,
        })
    }

    fn set_frame_constants(&self, constants: &NkFrameConstants) {
        unsafe { nkrhuap_set_frame_constants(self.app.as_ptr(), constants) };
    }

    fn set_frame_aux(&self, aux: &NkFrameAuxConstants) {
        unsafe { nkrhuap_set_frame_aux(self.app.as_ptr(), aux) };
    }

    fn submit_frame_indirect(&mut self, instance_count: u32) {
        unsafe { nkrhuap_submit_frame_indirect(self.app.as_ptr(), instance_count) };
    }
}

impl Drop for Engine {
    fn drop(&mut self) {
        self.flush_releases();
        unsafe { nkrhuap_destroy_app(self.app.as_ptr()) };
    }
}

#[inline]
fn affine_transform_2d(angle_rad: f32, scale: f32, tx: f32, ty: f32) -> [[f32; 4]; 3] {
    let (s, c) = angle_rad.sin_cos();
    [
        [c * scale, -s * scale, 0.0, tx],
        [s * scale, c * scale, 0.0, ty],
        [0.0, 0.0, scale, 0.0],
    ]
}

fn main() {
    let mut window = match SdlWindow::new(c"Salkantkay", 1280, 720) {
        Ok(win) => win,
        Err(err) => {
            eprintln!("{err}");
            return;
        }
    };

    let (window_handle, display_handle) = match window.native_handles() {
        Ok(handles) => handles,
        Err(err) => {
            eprintln!("{err}");
            return;
        }
    };
    let (width, height) = window.pixel_size();

    let init_desc = EngineInitDesc {
        window_handle,
        display_handle,
        width,
        height,
    };

    // Declarado após `window` para que `Engine::drop` destrua a VkSurfaceKHR antes do HWND.
    let mut engine = match Engine::new(&init_desc) {
        Ok(eng) => eng,
        Err(err) => {
            eprintln!("{err}");
            return;
        }
    };

    let triangle_vertices = [
        NkVertex {
            position: [0.0, -0.5, 0.0],
            color: [1.0, 0.0, 0.0],
        },
        NkVertex {
            position: [-0.5, 0.5, 0.0],
            color: [0.0, 1.0, 0.0],
        },
        NkVertex {
            position: [0.5, 0.5, 0.0],
            color: [0.0, 0.0, 1.0],
        },
    ];
    let triangle_indices: [u32; 3] = [0, 1, 2];

    let triangle_mesh = match engine.load_mesh(&triangle_vertices, &triangle_indices) {
        Some(mesh) => mesh,
        None => {
            eprintln!("Falha ao carregar mesh inicial no Mega-Buffer.");
            return;
        }
    };

    let start_time = Instant::now();
    let mut last_frame = start_time;

    loop {
        let now = Instant::now();
        let dt = now.duration_since(last_frame).as_secs_f32();
        last_frame = now;

        let events = window.poll_events(dt);
        if events.should_quit {
            break;
        }
        if let Some((w, h)) = events.resized {
            engine.resize(w, h);
        }

        if let Some(mut arena) = engine.begin_frame() {
            let t = start_time.elapsed().as_secs_f32();
            let identity = [
                1.0, 0.0, 0.0, 0.0, //
                0.0, 1.0, 0.0, 0.0, //
                0.0, 0.0, 1.0, 0.0, //
                0.0, 0.0, 0.0, 1.0, //
            ];
            let frame_constants = NkFrameConstants {
                view_proj: identity,
                prev_view_proj: identity,
                frustum_planes: [[0.0; 4]; 6],
                camera_pos_exposure: [0.0, 0.0, -2.0, 1.0],
                fade_params: [0.4, 1.2, t, 0.0],
            };
            let frame_aux = NkFrameAuxConstants {
                weather: NkWeatherProfile {
                    sun_dir_intensity: [0.3, -0.8, 0.5, 1.0],
                    sun_color_fog_density: [1.0, 0.96, 0.9, 0.01],
                    fog_color_cloud_cover: [0.6, 0.7, 0.85, 0.2],
                    wind_dir_speed_wetness: [1.0, 0.0, 2.0, 0.0],
                },
                motion: NkCameraMotion {
                    angular_vel_linear_speed: [0.0; 4],
                    prev_camera_delta_flags: [0.0; 4],
                    jitter_and_z: [0.0; 4],
                    reserved: [0.0; 4],
                },
            };

            let m0 = affine_transform_2d(t * 0.8, 0.65, -0.35, 0.0);
            arena.push(NkGpuInstance {
                transform_row0: m0[0],
                transform_row1: m0[1],
                transform_row2: m0[2],
                mesh_handle: triangle_mesh.id(),
                material_id: 0,
                flags: 0,
            });

            let m1 = affine_transform_2d(-t * 1.1, 0.55, 0.35, 0.0);
            arena.push(NkGpuInstance {
                transform_row0: m1[0],
                transform_row1: m1[1],
                transform_row2: m1[2],
                mesh_handle: triangle_mesh.id(),
                material_id: 1,
                flags: 0,
            });

            let instance_count = arena.written_count();
            drop(arena);
            engine.set_frame_constants(&frame_constants);
            engine.set_frame_aux(&frame_aux);
            engine.submit_frame_indirect(instance_count);
        }
    }

    drop(triangle_mesh);
    engine.flush_releases();
    println!("Obrigado!");
}
