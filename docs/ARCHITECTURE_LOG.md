# Architecture & Evolution Log (`nkrhuap` ↔ `salkantkay`)

Este documento consolida no repositório o histórico técnico validado e o plano arquitetural da engine **nkrhuap** (C++23 / Vulkan 1.4) e do frontend **salkantkay** (Rust / `sdl3-sys`).

---

## Histórico Concluído

### 1. Consolidação do FFI-Binding (`nkrhuap` ↔ `salkantkay`)
- **Posse de janela e eventos no Rust:** `salkantkay/src/window.rs` (`SdlWindow` RAII sobre `sdl3-sys`) cria a janela e consome `SDL_PollEvent` (`QUIT`, `WINDOW_CLOSE_REQUESTED`, `WINDOW_PIXEL_SIZE_CHANGED`).
- **Desacoplamento total da SDL3 no C++:** Rust extrai `HWND`/`HINSTANCE` via `SDL_GetWindowProperties`; C++ cria `VkSurfaceKHR` diretamente com `vkCreateWin32SurfaceKHR` (`VK_USE_PLATFORM_WIN32_KHR`).
- **Ciclo de vida e segurança FFI:** `nkrhuap_resize`, tratamento de minimização (`0x0`), avanço de `frame_index`/`next_signal_value` apenas após `vkAcquireNextImageKHR` bem-sucedido (eliminando deadlock de `timeline_semaphore`), guards em `shutdown()`, ordem de `Drop` (`Engine` antes de `SdlWindow`) e carregamento de `.spv` relativo ao executável.
- **Empacotamento:** `salkantkay/build.rs` configura Ninja em `Release`, copia `nkrhuap.dll`, `SDL3.dll` (com fallback em `vcpkg_installed/x64-windows/bin/`) e `shaders/*.spv` para `target/<profile>/`.

### 2. Fase 1 — Vulkan 1.4, Multi-Queue e Zero-Alloc no Hot Loop
- **Pure `volk`:** removido link estático `Vulkan::Vulkan` (`vulkan-1.lib`), mantendo `Vulkan::Headers` + `Vulkan::volk` (`VK_NO_PROTOTYPES`) e adicionando `volkLoadDevice(device)` após `vkCreateDevice`.
- **Features Vulkan 1.2/1.3/1.4:** `bufferDeviceAddress`, `drawIndirectCount`, `descriptorIndexing`, `descriptorBindingPartiallyBound`, `runtimeDescriptorArray`, `scalarBlockLayout`, `timelineSemaphore`, `synchronization2`, `dynamicRendering`, `maintenance4`, `maintenance5`, `maintenance6`, `pushDescriptor` e `dynamicRenderingLocalRead`.
- **Topologia Multi-Queue:** `findQueueFamilies()` descobre filas dedicadas de `Compute` (`!GRAPHICS`) e `Transfer DMA` (`!(GRAPHICS | COMPUTE)`), com fallback determinístico. Detecção de ReBAR (`DEVICE_LOCAL | HOST_VISIBLE` > 256 MB) em `initializeVMA()`.
- **Zero-Alloc & Swapchain:** `std::array` em `render()` e `createGraphicsPipeline()`, `VkPipelineCache`, `oldSwapchain`, `minImageCount + 1` e preferência por `VK_PRESENT_MODE_MAILBOX_KHR`.

### 3. Fase 2 — Memória GPU Zero-Copy, Mega-Buffer e Batch Drop
- **Contratos C ABI estáticos:** `NkMeshHandle` (`u64`), `NkVertex` (24 B), `NkGpuInstance` (64 B — 1 linha de cache com matriz afim 3x4 row-major), `NkMeshUploadDesc` (24 B sem padding interno), `NkDrawBatch` (16 B) e `NkFrameWriteArena` (16 B), validados por `static_assert` (C++23) e `const assert!` (Rust).
- **Subsistemas em `src/gpu_memory.*`:**
  - `DeletionRing<T, Capacity>` sem heap e sem `std::function` (flush $O(1)$ por `vkGetSemaphoreCounterValue`).
  - `MeshSlotMap` (SoA Hot `MeshDrawMeta` 32 B / Cold `MeshColdMeta`) com handles geracionais `u64` imunes a ABA.
  - `MegaBuffer` (64 MB Vertex / 32 MB Index com `SHADER_DEVICE_ADDRESS_BIT`) + `FreeListAllocator` coalescente.
  - `RingStagingTransfer` (16 MB mapeado, 4 slots de command pool, upload assíncrono na `transfer_queue` + timeline próprio).
  - `FrameInstanceArena` mapeado persistente (`HOST_ACCESS_SEQUENTIAL_WRITE_BIT | MAPPED_BIT` — ReBAR/WC).
- **Shaders BDA & Frontend Rust:** `vs_6_2`/`ps_6_2` com `-fspv-target-env=vulkan1.3` e `vk::RawBufferLoad<NkGpuInstance>` via Push Constant (`instance_bda`). No Rust: `WriteOnlyFrameSlice` (somente `ptr::write`, zero leituras de WC/ReBAR) e `MeshHandle` com *Batch Drop* via `ReleaseQueue`.

---

## Fase 3 — GPU-Driven Rendering, Async Compute e ThinLTO

### Sub-marcos de Implementação
- **3A — `DeletionRing` para Recursos Transientes em `nkrhuap_resize`:**
  - Extensão de `DeletionRing<T, Capacity>` para `PendingImageRetirement` (depth, Hi-Z, volumes 3D, cascatas de sombra, LUTs), `PendingBufferRetirement` e `PendingSwapchainRetirement`.
  - Coalescing de eventos `nkrhuap_resize` e aposentadoria assíncrona baseada em `last_submitted_timeline`, eliminando o `vkDeviceWaitIdle` do caminho de resize.
- **3B — `WeatherProfile`, Flags de Material e Camera-Distance Fade:**
  - `NkFrameConstants` (256 B = 4 linhas de cache) contendo `view_proj`, `frustum_planes[6]`, `camera_pos_fade`, `fade_params` e `NkWeatherProfile` (64 B), endereçado via `frame_constants_bda` no slot `reserved` de `NkPushConstants` (16 B).
  - Reaproveitamento de `NkGpuInstance::flags` (bitfield) sem alterar `sizeof(NkGpuInstance) == 64`.
  - Variante de PSO separada (`shader_fade.frag.hlsl`) com Bayer 4×4 + `discard` para *near-plane / camera-distance fade* (3ª pessoa com *lock-on*), preservando *Early-Z* no pass opaco principal.
- **3C — `MeshBounds` SoA + Compute Culling + Multi-Draw Indirect:**
  - Separação de `MeshBounds` (16 B) em `MeshSlotMap` e tabela `GpuMeshRecord` (32 B) residente em VRAM via BDA.
  - `cull.comp.hlsl` (`cs_6_2`) com *frustum culling* + compactação por *subgroup/wavefront intrinsics* (`WaveActiveCountBits` / `WavePrefixCountBits` — 1 atômico por wave), emitindo `VkDrawIndexedIndirectCommand` + contador em VRAM.
  - Consumo em `gfx_queue` via `vkCmdDrawIndexedIndirectCount` e barreira `Synchronization2` (`COMPUTE_SHADER_BIT` → `DRAW_INDIRECT_BIT`).
- **3D — Async Compute Timeline + GPU Timestamps (`VkQueryPool`):**
  - `compute_timeline` dedicado para `compute_queue`, handoffs seguros `transfer` → `compute` → `graphics` (buffers `CONCURRENT`, imagens `EXCLUSIVE` com QFOT quando necessário).
  - `VkQueryPool` (`VK_QUERY_TYPE_TIMESTAMP`) sem stall (leitura somente após `timeline_semaphore` concluído) exposto por `nkrhuap_get_gpu_timings`.
- **3E — Perfil `staticlib` + Cross-Language ThinLTO:**
  - Feature Cargo `static-lto` + `NKRHUAP_STATIC_LTO=ON` (`clang-cl /clang:-flto=thin`, `rustc -Clinker-plugin-lto`, `#[link(kind = "static")]`).
  - **Restrição detectada no ambiente:** `clang-cl` (VS 2026) utiliza **LLVM 22.1.3** enquanto `rustc 1.99.1` utiliza **LLVM 23.1.1**; documentar e suportar fallback seguro para `staticlib` nativo sem bitcode cross-language se o linker acusar incompatibilidade de versão.
