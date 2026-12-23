#pragma once

#include <stdint.h>

#ifdef _WIN32
  #ifdef NKRHUAP_STATIC
    #define NK_EXPORT
  #elif defined(BUILD_DLL)
    #define NK_EXPORT __declspec(dllexport)
  #else
    #define NK_EXPORT __declspec(dllimport)
  #endif
#else
  #define NK_EXPORT __attribute__((visibility("default")))
#endif

extern "C" {
struct Application;

typedef uint64_t NkMeshHandle;
constexpr NkMeshHandle NK_INVALID_MESH_HANDLE = 0;

// Instance flag bits (preserves sizeof(NkGpuInstance) == 64 bytes).
constexpr uint32_t NK_INSTANCE_FLAG_ALPHA_MASKED = 1u << 0;
constexpr uint32_t NK_INSTANCE_FLAG_DOUBLE_SIDED = 1u << 1;
constexpr uint32_t NK_INSTANCE_FLAG_WETNESS_AFFECTED = 1u << 2;
constexpr uint32_t NK_INSTANCE_FLAG_WIND_SWAY = 1u << 3;
constexpr uint32_t NK_INSTANCE_FLAG_CAST_SHADOW = 1u << 4;
constexpr uint32_t NK_INSTANCE_FLAG_CAMERA_FADE_ENABLED = 1u << 5;
constexpr uint32_t NK_INSTANCE_FLAG_LOCKON_OCCLUDER = 1u << 6;

struct EngineInitDesc {
  void *window_handle;
  void *display_handle;
  uint32_t width;
  uint32_t height;
};

struct NkVertex {
  float position[3];
  float color[3];
};

// 64 bytes exact (1 cache line): 3x4 affine row-major matrix + handle + metadata.
struct NkGpuInstance {
  float transform_row0[4];
  float transform_row1[4];
  float transform_row2[4];
  NkMeshHandle mesh_handle;
  uint32_t material_id;
  uint32_t flags;
};

// 64 bytes exact (1 cache line): interpolatable weather POD uploaded via ReBAR/WC.
struct NkWeatherProfile {
  float sun_dir_intensity[4];
  float sun_color_fog_density[4];
  float fog_color_cloud_cover[4];
  float wind_dir_speed_wetness[4];
};

// 256 bytes exact (4 cache lines): per-frame global camera, frustum, fade & weather.
struct NkFrameConstants {
  float view_proj[16];
  float frustum_planes[6][4];
  float camera_pos_exposure[4];
  float fade_params[4]; // x=d_min, y=d_max, z=time_sec, w=enable_culling
  NkWeatherProfile weather;
};

struct NkMeshUploadDesc {
  const NkVertex *vertices;
  const uint32_t *indices;
  uint32_t vertex_count;
  uint32_t index_count;
};

struct NkDrawBatch {
  NkMeshHandle mesh_handle;
  uint32_t first_instance;
  uint32_t instance_count;
};

struct NkFrameWriteArena {
  NkGpuInstance *instances;
  uint32_t max_instances;
  uint32_t _pad;
};

NK_EXPORT Application *nkrhuap_create_app(const EngineInitDesc *desc);
NK_EXPORT void nkrhuap_resize(Application *app, uint32_t width, uint32_t height);
NK_EXPORT uint32_t nkrhuap_load_meshes(Application *app,
                                       const NkMeshUploadDesc *descs,
                                       uint32_t count,
                                       NkMeshHandle *out_handles);
NK_EXPORT void nkrhuap_release_meshes(Application *app,
                                      const NkMeshHandle *handles,
                                      uint32_t count);
NK_EXPORT bool nkrhuap_begin_frame(Application *app,
                                   NkFrameWriteArena *out_arena);
NK_EXPORT void nkrhuap_set_frame_constants(Application *app,
                                           const NkFrameConstants *constants);
NK_EXPORT void nkrhuap_submit_frame(Application *app,
                                    const NkDrawBatch *batches,
                                    uint32_t batch_count);
NK_EXPORT void nkrhuap_submit_frame_indirect(Application *app,
                                             uint32_t instance_count);
NK_EXPORT bool nkrhuap_get_gpu_timings(Application *app, float *out_gfx_ms,
                                       float *out_compute_ms);
NK_EXPORT void nkrhuap_render_frame(Application *app);
NK_EXPORT void nkrhuap_destroy_app(Application *app);
}
