#pragma once

#include "nkrhuap_abi.hpp"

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

NK_EXPORT Application *nkrhuap_create_app(const EngineInitDesc *desc);
NK_EXPORT void nkrhuap_resize(Application *app, uint32_t width, uint32_t height);
NK_EXPORT uint32_t nkrhuap_load_meshes(Application *app,
                                       const NkMeshUploadDesc *descs,
                                       uint32_t count,
                                       NkMeshHandle *out_handles);
NK_EXPORT uint32_t nkrhuap_load_meshes_soa(Application *app,
                                           const NkMeshSoaUploadDesc *descs,
                                           uint32_t count,
                                           NkMeshHandle *out_handles);
NK_EXPORT void nkrhuap_release_meshes(Application *app,
                                      const NkMeshHandle *handles,
                                      uint32_t count);
NK_EXPORT bool nkrhuap_begin_frame(Application *app,
                                   NkFrameWriteArena *out_arena);
NK_EXPORT void nkrhuap_set_frame_constants(Application *app,
                                           const NkFrameConstants *constants);
NK_EXPORT void nkrhuap_set_frame_aux(Application *app,
                                     const NkFrameAuxConstants *aux);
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
