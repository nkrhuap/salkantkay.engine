# Walkthrough & Roadmap Modular (`nkrhuap` ↔ `salkantkay`)

## Histórico Validado

### 1. Consolidação do FFI-Binding (`nkrhuap` ↔ `salkantkay`)
- [vcpkg.json](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/vcpkg.json) e [CMakeLists.txt](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/CMakeLists.txt): `sdl3` mantida sem a feature `vulkan` para prover `SDL3.lib`/`SDL3.dll` ao `sdl3-sys` no Rust; removidos `find_package(sdl3 REQUIRED)`, `SDL3::SDL3` e `Vulkan::shaderc_combined`; `CMAKE_CXX_STANDARD 23` + `cxx_std_23` e defines Win32 (`VK_USE_PLATFORM_WIN32_KHR`, `WIN32_LEAN_AND_MEAN`, `NOMINMAX`).
- [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp) e [api_bridge.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/api_bridge.cpp): `EngineInitDesc` (24 B), `nkrhuap_create_app`, `nkrhuap_resize`, `nkrhuap_render_frame`, `nkrhuap_destroy_app` e macro `NK_EXPORT` diferenciando `BUILD_DLL`.
- [application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp), [application.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.cpp) e [utils.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/utils.hpp)/[utils.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/utils.cpp): WSI nativo (`vkCreateWin32SurfaceKHR`), `getExecutableDirectory()`, tratamento de minimização (`0x0`), avanço de timeline apenas após `vkAcquireNextImageKHR` bem-sucedido e guards em `shutdown()`.
- [build.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/build.rs), [ffi.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/ffi.rs), [window.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/window.rs) e [main.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/main.rs): wrapper RAII `SdlWindow` e `Engine` garantindo destruição da `VkSurfaceKHR` antes do `HWND`.

### 2. Fase 1 — Vulkan 1.4, Multi-Queue e Zero-Alloc no Hot Loop
- Link puro via `Vulkan::Headers` + `Vulkan::volk` (`VK_NO_PROTOTYPES`) com `volkLoadDevice(device)` após `vkCreateDevice`.
- Features habilitadas: `bufferDeviceAddress`, `drawIndirectCount`, `descriptorIndexing`, `descriptorBindingPartiallyBound`, `runtimeDescriptorArray`, `scalarBlockLayout`, `maintenance4`, `pushDescriptor`, `dynamicRenderingLocalRead`, `maintenance5`, `maintenance6`.
- `findQueueFamilies()` para filas dedicadas (`Graphics`, `Compute`, `Transfer DMA`) com fallback determinístico; detecção de ReBAR (`DEVICE_LOCAL | HOST_VISIBLE` > 256 MB).
- `std::array` em `render()` e `createGraphicsPipeline()`, `VkPipelineCache`, `oldSwapchain`, `minImageCount + 1` e preferência por `VK_PRESENT_MODE_MAILBOX_KHR`.

### 3. Fase 2 — Generational SoA SlotMap, DeletionRing, Mega-Buffer e FFI Zero-Copy
- C ABI e asserções estáticas (`static_assert` / `const assert!`): `NkMeshHandle` (`u64`), `NkVertex` (24 B), `NkGpuInstance` (64 B exatos), `NkMeshUploadDesc` (24 B), `NkDrawBatch` (16 B), `NkFrameWriteArena` (16 B).
- [gpu_memory.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.hpp)/[gpu_memory.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.cpp): `DeletionRing<PendingMeshRetirement, 4096>`, `MeshSlotMap` (SoA Hot 32 B / Cold), `MegaBuffer` (64 MB Vertex / 32 MB Index com BDA), `RingStagingTransfer` (16 MB assíncrono em `transfer_queue`) e `FrameInstanceArena` (ReBAR/WC).
- Shaders `vs_6_2`/`ps_6_2` (`-fspv-target-env=vulkan1.3`) com `vk::RawBufferLoad<NkGpuInstance>`.
- Frontend Rust com `WriteOnlyFrameSlice` (somente `ptr::write`) e `MeshHandle` com *Batch Drop* via `ReleaseQueue`.

### 4. Fase 3 — GPU-Driven Rendering, Async Compute e ThinLTO (3A–3E)
- **3A:** `DeletionRing` estendido para `PendingImageRetirement`, `PendingBufferRetirement` e `PendingSwapchainRetirement`.
- **3B:** `NkWeatherProfile` (64 B), `NkFrameConstants` (256 B) via `frame_constants_bda`, bitfield `NK_INSTANCE_FLAG_*` preservando `NkGpuInstance == 64 B` e `pipeline_fade` dedicada (`shader_fade.frag.hlsl` com dither Bayer 4×4).
- **3C:** `MeshBounds` SoA (16 B), `GpuMeshRecord` (32 B), `MeshMetaTable`, `IndirectDrawBuffers`, [cull.comp.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/cull.comp.hlsl) (`WaveActiveCountBits`/`WavePrefixCountBits`) e `vkCmdDrawIndexedIndirectCount`.
- **3D:** `compute_timeline`, `compute_cmd_pool`/`compute_cmd_buffer` por frame e `VkQueryPool` (`nkrhuap_get_gpu_timings`).
- **3E:** feature Cargo `static-lto` isolada em `build-static-lto/` (`clang-cl /clang:-flto=thin` + `#[link(kind = "static")]`); registrada divergência de LLVM (`clang-cl 22.1.3` vs `rustc 1.99.1 / LLVM 23.1.1`).
- **Correções de runtime e validação:** `drop(arena)` antes de `set_frame_constants`/`submit_frame_indirect` em `main.rs`; remoção de `SDL_WINDOW_VULKAN` em `window.rs`; habilitação de `shaderInt64` e `shaderDemoteToHelperInvocation` em `createDevice()`; e `vkQueueWaitIdle(gfx_queue)` antes de destruir `old_swapchain`/`old_sems` no resize para eliminar `VUID-vkDestroySemaphore-semaphore-05149` e `VUID-vkDestroySwapchainKHR-swapchain-01282`.

### 5. Fase 3.5 — Fundação Técnica, SoA, HDR, Bindless e Observabilidade
- **Codegen único de ABI ([abi_codegen.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/abi_codegen.rs)):** invocado pelo `build.rs` antes do CMake/DXC; gera `include/nkrhuap_abi.hpp`, `salkantkay/src/ffi_abi.rs` e `src/shaders/common_abi.hlsli` (gravação condicional `write_if_changed`) com `static_assert` / `const assert!` de tamanho, alinhamento e offset (`NkGpuInstance` = 64 B com `FOLIAGE_CUTOUT`/`WIND_ANIMATED`/`CAMERA_FADE_ENABLED`/`LOCKON_OCCLUDER`, `NkFrameConstants` = 256 B com `view_proj`/`prev_view_proj`/`frustum_planes`/`camera_pos_exposure`/`fade_params`, `NkFrameAuxConstants` = 128 B contíguos em `+256` contendo `NkWeatherProfile` 64 B + `NkCameraMotion` 64 B, e `GpuMeshRecord` = 32 B).
- **Shaders & CMake:** `src/shaders/common.hlsli` (`nk_mul_prev_view_proj`, `nk_load_frame_aux`), `-I ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders` e `DEPENDS` de headers no `CMakeLists.txt`; `shader.vert.hlsl` migrado para inputs SoA (`POSITION0`, `NORMAL0`, `COLOR0`, `TEXCOORD0`); novos `composite.vert.hlsl` (fullscreen triangle por `SV_VertexID`) e `composite.frag.hlsl` (tone map ACES aproximado).
- **Frontend Rust:** `glam = "0.30"` adicionado ao `Cargo.toml`; `window.rs` expandido com `CameraMode` (`ThirdPerson`, `LockOn`, `InteractFocus`, `FreeFly`) e `InputState` (WASD/QE/Space/Shift/Ctrl, `I` para `InteractFocus`, mouse relativo/wheel, `dt` limitado a 0.1 s e suporte a `SDL_Gamepad` com hotplug, deadzone radial, curva quadrática e gatilho esquerdo de *lock-on*); `main.rs` atualizado para `mod ffi_abi;`, `poll_events(dt)` e `set_frame_aux`.
- **MegaBuffer SoA ([gpu_memory.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.hpp)/[gpu_memory.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.cpp)):** separação em `pos_buffer` (`NkVertexPos`, 12 B/vértice, 24 MiB) e `attr_buffer` (`NkVertexAttr`, 32 B/vértice, 64 MiB) para 2M vértices, compartilhando um **único `FreeListAllocator` por contagem de vértices** (alinhamento de 4 vértices → 48 B / 128 B) para garantir `vertexOffset` idêntico entre streams no `vkCmdDrawIndexedIndirectCount`; `FrameConstantsArena` ampliado para **384 B** contíguos (`nkrhuap_set_frame_aux`). Export `nkrhuap_load_meshes_soa` adicionado mantendo `nkrhuap_load_meshes` compatível via conversão interna.
- **Recursos GPU & Bindless ([gpu_resources.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_resources.hpp)/[gpu_resources.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_resources.cpp)):** `GpuImage` (layout/queue-owner tracking e views por mip), `SamplerCache` (`linear_clamp`, `linear_repeat`, `nearest_clamp`, `hiz_min_reduce` com `VK_SAMPLER_REDUCTION_MODE_MIN`) e `BindlessTextureHeap` persistente (4096 slots, `PARTIALLY_BOUND` / `UPDATE_AFTER_BIND`).
- **HDR Offscreen, Composite e Observabilidade ([application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp)/[application.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.cpp)):** render target HDR (`VK_FORMAT_R16G16B16A16_SFLOAT`) reciclado via `image_deletion_ring_` no resize; pass `Composite.ToneMap` (`loadOp = DONT_CARE`) para swapchain `B8G8R8A8_SRGB`; **`composite_descriptor_set` alocado por slot de frame-in-flight** com `hdr_view_generation_` e atualizado *somente após* `vkWaitSemaphores` do respectivo slot (eliminando `VUID-vkUpdateDescriptorSets-None-03047`); features extras (`samplerFilterMinmax`, `shaderFloat16`, `storageBuffer16BitAccess`, `shaderSampledImageArrayNonUniformIndexing`, `descriptorBindingSampledImageUpdateAfterBind`); `VK_EXT_debug_utils` (object naming/pass labels); `VkPipelineCache` em `pipeline_cache.bin` (validação de `VkPipelineCacheHeaderVersionOne` e escrita atômica); `VK_EXT_device_fault` opcional em `VK_ERROR_DEVICE_LOST`.
- **Verificação:** `cargo build` limpo (`0` erros, `0` warnings), **6** `.spv` em `target/debug/shaders/`, **13** exports C ABI em `nkrhuap.dll` (zero imports `SDL3.dll`/`vulkan-1.dll`) e smoke test de 2 s sem erros em `stderr`.

---

## Roadmap Modular Planejado (`4A → 8`)

Sequência obrigatória: **`4A → 4B → 4C → 5 → 6A → 6B → 6C → 6.5 → 7 → 8 (trilhas paralelas A–E)`**

### Invariantes Transversais
- **`NkGpuInstance` travado em 64 bytes** (1 linha de cache L1) em todas as fases, preservando `material_id` (*bindless*) e `flags`.
- **Fonte única de verdade:** codegen leve em Rust no build gerando `nkrhuap_abi.hpp`, `ffi_abi.rs` e `common_abi.hlsli` com `static_assert` / `const assert!` de tamanho e offset.
- ***Camera-Relative Rendering*:** coordenadas em `f64` ou `(chunk_i32, local_f32)` na CPU, subtraindo `camera_pos` antes de converter para `f32` na GPU.
- **Simulação autoritativa:** *fixed timestep* (30/60 Hz) com interpolação visual e zero *GPU readback* para jogabilidade.
- **Binding Vulkan 1.4:** 1 descriptor set *bindless* persistente para texturas/samplers do mundo e `pushDescriptor` para recursos transientes por pass.
- **Pipeline de assets offline:** `.glb` é apenas formato de intercâmbio; *cooker* offline gera `.nkm` (SoA posição 12 B + atributos, `MeshBounds`, colisão CPU) e `.nkt` (**BC1/BC3/BC5/BC7** + **ORM** `AO/Roughness/Metallic` + mipmaps).

### Detalhamento por Fase
- **Fase 3.5 — Fundação e Observabilidade (Concluída):** ver seção 5 do Histórico Validado acima.
- **Fase 4A — Câmera, *Reversed-Z*, *Fixed Timestep* e Debug Overlay:** `camera.rs` (3ª pessoa com *spring-arm*/*lock-on* e *free-fly* debug), *camera-relative* `f64 → f32`, *Reversed-Z* (`clear 0.0`, `GREATER_OR_EQUAL`), acumulador de passo fixo, IDs lógicos estáveis no Rust, Dear ImGui restrito a `#ifdef NK_DEBUG_UI` e *hot-reload* manual opcional de shaders.
- **Fase 4B — *Cooker* `.glb → .nkm` e Colisão CPU:** CLI offline gerando `.nkm` (SoA, `meshoptimizer`, `MeshBounds`, flags por *custom property*, colisão simplificada) e *raycast/sphere-cast* CPU para o *spring-arm* sem *GPU readback*.
- **Fase 4C — *Cooker* `.nkt` e Ativação *Bindless*:** compressão offline **BC1/BC3/BC5/BC7** e **ORM** com mips, upload assíncrono via `RingStagingTransfer` e ativação do descriptor set *bindless* via `material_id` antes da Fase 6.
- **Fase 5 — Hi-Z *Two-Phase*, *Fade*/Vegetação e *Profiling* por Pass:** pirâmide Hi-Z `min` em `R32_SFLOAT` (*Reversed-Z*, QFOT explícito), 3 listas indiretas (`opaque`, `fade`, `occluded`), `pipeline_fade` com IGN/Blue-Noise, separação de vegetação/*cutout* + flag de vento (mantendo `shader.frag.hlsl` sem `discard` para *Early-Z* intacto), `VkQueryPool` por pass e avaliação de `VK_EXT_swapchain_maintenance1`.
- **Fase 6A — CSM, `Sky LUT` e `Composite/AgX`:** sombras direcionais (CSM) consumindo apenas o stream SoA de posições (12 B), `Transmittance`/`Sky-View LUT` Rayleigh/Mie e composição HDR com *tone mapping* AgX/ACES.
- **Fase 6B — *Froxel Volumetric Fog* 3D:** grade 3D na `compute_queue` (`fog_inject → fog_scatter → fog_integrate`) com fase Henyey-Greenstein, integração CSM e reprojeção temporal ping-pong.
- **Fase 6C — Nuvens *Raymarched*, Partículas GPU-Driven e *Decals*:** nuvens em *half/quarter-res* (Perlin-Worley + reprojeção temporal), partículas ping-pong (chuva/esporos/poeira) em `compute_queue` + `vkCmdDrawIndirect` e *decals* *screen-space* opcionais.
- **Fase 6.5 — UI Minimalista Própria em Vulkan:** lista plana (`UiRect`, `UiGlyph`, `UiIcon`) em draw instanciado único após `Composite/Tone Map`, com **SDF**, atlas **MSDF** compacto e *backdrop blur* (1/4 res) sobre a cena viva.
- **Fase 7 — MLP Adaptativo e Métricas Completas:** `ml_adaptive.comp.hlsl` sem dependências externas calibrado sobre conteúdo real (BC5/BC7, CSM, volumétricos, partículas e UI ativos), com `VkQueryPool` completo cobrindo todos os passes.
- **Fase 8 — Trilhas Paralelas (A–E):**
  - **A — Personagem/Animação/ECS:** *skinning* esquelético (BDA), *blend spaces* e hierarquia/ECS amplo.
  - **B — Mundo Aberto/Resiliência:** paginação/eviction de buffers e `DeletionRing`, LOD contínuo, `VK_ERROR_DEVICE_LOST` e escalabilidade provisória para hardware fraco (*froxels* menores, nuvens *quarter-res*, menos cascatas CSM, *blur* opcional, fallback `HOST_VISIBLE` sem ReBAR).
  - **C — Áudio/UX/Options:** áudio, Config/Save/Options e *frame pacing* (VRR/60/120/144 Hz).
  - **D — Rede (MMORPG):** replicação sobre *fixed timestep* e IDs lógicos da Fase 4A.
  - **E — Tooling/Distribuição:** `SPIRV-Reflect`, alinhamento LLVM/`static-lto`, `VCPKG_INSTALLED_DIR`, benchmark `SHARED` vs `staticlib`, CRT distribuível, `.pdb` e *clean-machine testing*.
