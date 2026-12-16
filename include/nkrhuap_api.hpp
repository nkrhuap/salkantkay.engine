#pragma once

#include <stdint.h>

#ifdef _WIN32
  #ifdef BUILD_DLL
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

struct NkMeshUploadDesc {
  const NkVertex *vertices;
  uint32_t vertex_count;
  const uint32_t *indices;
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
NK_EXPORT void nkrhuap_submit_frame(Application *app,
                                    const NkDrawBatch *batches,
                                    uint32_t batch_count);
NK_EXPORT void nkrhuap_render_frame(Application *app);
NK_EXPORT void nkrhuap_destroy_app(Application *app);
}
