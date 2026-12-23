#include "application.hpp"
#include "nkrhuap_api.hpp"

#include <cstddef>

// Compile-time ABI layout verification against Rust #[repr(C)] bindings.
static_assert(sizeof(NkVertex) == 24);
static_assert(alignof(NkVertex) == 4);
static_assert(sizeof(NkGpuInstance) == 64);
static_assert(alignof(NkGpuInstance) == 8);
static_assert(offsetof(NkGpuInstance, mesh_handle) == 48);
static_assert(offsetof(NkGpuInstance, material_id) == 56);
static_assert(offsetof(NkGpuInstance, flags) == 60);
static_assert(sizeof(NkMeshUploadDesc) == 24);
static_assert(sizeof(NkDrawBatch) == 16);
static_assert(sizeof(NkFrameWriteArena) == 16);
static_assert(sizeof(NkWeatherProfile) == 64);
static_assert(sizeof(NkFrameConstants) == 256);
static_assert(offsetof(NkFrameConstants, weather) == 192);

extern "C" {

NK_EXPORT Application *nkrhuap_create_app(const EngineInitDesc *desc) {
  if (!desc || !desc->window_handle) {
    return nullptr;
  }

  Application *app = new Application();
  if (!app->initialize(*desc)) {
    app->shutdown();
    delete app;
    return nullptr;
  }
  return app;
}

NK_EXPORT void nkrhuap_resize(Application *app, uint32_t width, uint32_t height) {
  if (app) {
    app->resize(width, height);
  }
}

NK_EXPORT uint32_t nkrhuap_load_meshes(Application *app,
                                       const NkMeshUploadDesc *descs,
                                       uint32_t count,
                                       NkMeshHandle *out_handles) {
  if (!app || !descs || !out_handles || count == 0) {
    return 0;
  }
  return app->loadMeshes(descs, count, out_handles);
}

NK_EXPORT void nkrhuap_release_meshes(Application *app,
                                      const NkMeshHandle *handles,
                                      uint32_t count) {
  if (app && handles && count > 0) {
    app->releaseMeshes(handles, count);
  }
}

NK_EXPORT bool nkrhuap_begin_frame(Application *app,
                                   NkFrameWriteArena *out_arena) {
  if (!app || !out_arena) {
    return false;
  }
  return app->beginFrame(*out_arena);
}

NK_EXPORT void nkrhuap_set_frame_constants(Application *app,
                                           const NkFrameConstants *constants) {
  if (app && constants) {
    app->setFrameConstants(*constants);
  }
}

NK_EXPORT void nkrhuap_submit_frame(Application *app,
                                    const NkDrawBatch *batches,
                                    uint32_t batch_count) {
  if (app) {
    app->submitFrame(batches, batch_count);
  }
}

NK_EXPORT void nkrhuap_submit_frame_indirect(Application *app,
                                             uint32_t instance_count) {
  if (app) {
    app->submitFrameIndirect(instance_count);
  }
}

NK_EXPORT bool nkrhuap_get_gpu_timings(Application *app, float *out_gfx_ms,
                                       float *out_compute_ms) {
  if (!app || !out_gfx_ms || !out_compute_ms) {
    return false;
  }
  return app->getGpuTimings(*out_gfx_ms, *out_compute_ms);
}

NK_EXPORT void nkrhuap_render_frame(Application *app) {
  if (app) {
    app->render();
  }
}

NK_EXPORT void nkrhuap_destroy_app(Application *app) {
  if (app) {
    app->shutdown();
    delete app;
  }
}
}
