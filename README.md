<div align="center">

  # nkrhuap engine

**Um motor gráfico e computacional de baixo nível em C++23 e Vulkan 1.4, consumido por um cliente em Rust.**

</div>

## Tese
- Layouts contíguos e amigáveis ao cache L1/L2/L3 (SoA Hot/Cold Split), seguindo princípios de Data-Oriented Design e Computação de Alto Desempenho;
- Zero alocações de heap e zero vtables no loop crítico de renderização; uso de metaprogramação em C++23 e tipos POD estáticos validados na fronteira ABI;
- GPU-Driven Rendering com **Mega-Buffer**, **Buffer Device Address (BDA)**, **Multi-Draw Indirect** (`vkCmdDrawIndexedIndirectCount`) e **Compute Culling**;
- Assimetria Temporal CPU-GPU com **Topologia Multi-Queue** (`Transfer DMA`, `Async Compute`, `Graphics`), **Timeline Semaphores** e **Zero-Copy ReBAR / Write-Combined Staging**;
- Ownership tipada em Rust (`SdlWindow`, `Engine`, handles geracionais), liberação em lote (*Batch Drop*) e *Deferred Deletion* em ring buckets de custo constante $O(1)$.

## Arquitetura
1. O Núcleo Gráfico (`nkrhuap engine`): Em C++23 e Vulkan 1.4 puro (via `volk` + `VMA` + WSI nativo, sem acoplamento com SDL3), focado em hardware, controle fino de memória e execução assíncrona em GPU;
2. O Jogo (`salkantkay`): Em Rust, responsável pela janela/eventos (`sdl3-sys`), lógica de gameplay, ECS e gerenciamento seguro de ciclo de vida via RAII.

### Objetivo a ser atingido
```mermaid
flowchart TD
    subgraph RustFrontend["Rust Frontend (salkantkay)"]
        Scene["Game State / Scene / ECS (SoA)"]
        Win["SdlWindow (SDL3 + Handle Nativo OS)"]
        Handle["MeshHandle (u64 GenHandle + Batch Drop)"]
        WriteSlice["WriteOnlyFrameSlice<br/>(Escrita Sequencial Zero-Copy em ReBAR/WC)"]
    end

    subgraph FFI["Fronteira C ABI (nkrhuap_api.hpp)<br/>Dev: DLL | Prod: staticlib + ThinLTO"]
        F0["nkrhuap_create_app(EngineInitDesc*) / nkrhuap_resize"]
        F1["nkrhuap_begin_frame() -> FrameWriteArena"]
        F2["nkrhuap_submit_frame(delta_count)"]
        F3["nkrhuap_queue_mesh_uploads(batch)"]
        F4["nkrhuap_release_meshes(const u64* ids, count)"]
    end

    subgraph CPPEngine["C++23 Core (nkrhuap-engine)"]
        SlotMap["Generational SoA SlotMap<br/>Hot: BDA + DrawMeta | Cold: VmaAllocation"]
        MegaBuf["Mega-Buffer (VRAM) + Ring Staging (WC/ReBAR)"]
        Queues["Multi-Queue Timeline (Vulkan 1.4):<br/>Transfer DMA | Async Compute | Graphics"]
        Compute["Compute Pass: Frustum/Hi-Z Culling + ML<br/>Emite VkDrawIndexedIndirectCommand"]
        DelQ["Fixed-Size Ring Deletion Buckets<br/>(Sem heap alloc, flush via Timeline >= frame)"]
        VkRender["Dynamic Rendering + MDI<br/>(vkCmdDrawIndexedIndirectCount + BDA)"]
    end

    Win -->|HWND / WSI Nativo| F0
    Scene -->|Dirty transforms| WriteSlice
    F1 -->|Ptr mapeado| WriteSlice
    WriteSlice --> F2

    Handle -->|Upload em lote| F3 --> Queues
    Queues -->|Transfer Timeline| MegaBuf
    Handle -.->|Batch Drop| F4 --> DelQ

    F2 --> Compute
    SlotMap --> Compute & VkRender
    Compute -->|Indirect Buffer| VkRender
    Queues -->|Valida frame concluído| DelQ
    DelQ -->|Libera slot/sub-bloco| SlotMap
```

## Histórico e Roadmap de Implementação

> Registro técnico detalhado: [docs/ARCHITECTURE_LOG.md](docs/ARCHITECTURE_LOG.md)

### Concluído
- [x] **Consolidação do FFI-Binding (`nkrhuap` ↔ `salkantkay`):**
  - Posse da janela `SDL3` e loop de eventos transferidos para o Rust (`sdl3-sys` + `SdlWindow` RAII em `salkantkay/src/window.rs`).
  - Desacoplamento total da `SDL3` no núcleo C++: extração de `HWND`/`HINSTANCE` no Rust via `SDL_GetWindowProperties` e criação nativa de `VkSurfaceKHR` (`vkCreateWin32SurfaceKHR`).
  - Adição de `nkrhuap_resize`, tratamento de janela minimizada (`0x0`), correção de deadlock no `timeline_semaphore` em `VK_ERROR_OUT_OF_DATE_KHR`, guarda de `shutdown()` e resolução de `.spv` relativa ao diretório do executável.
- [x] **Fase 1 — Correções Vulkan 1.4, Multi-Queue e Zero-Alloc no Loop Crítico:**
  - Remoção de `vulkan-1.lib` estático (`VK_NO_PROTOTYPES` + `volkLoadDevice(device)`), suporte a `NKRHUAP_STATIC_LTO` no `CMakeLists.txt`.
  - Habilitação de `bufferDeviceAddress`, `drawIndirectCount`, `descriptorIndexing`, `scalarBlockLayout`, `maintenance4` e features Vulkan 1.4 (`pushDescriptor`, `dynamicRenderingLocalRead`, `maintenance5/6`).
  - Descoberta de filas dedicadas (`Graphics`, `Async Compute`, `Transfer DMA`) com fallback determinístico e detecção de ReBAR (`DEVICE_LOCAL | HOST_VISIBLE`).
  - Eliminação de `std::vector` no `render()`, adição de `VkPipelineCache`, swapchain com `oldSwapchain` e preferência por `MAILBOX_KHR`.
- [x] **Fase 2 — Infraestrutura Zero-Copy, Mega-Buffer e Memória:**
  - `Generational SoA SlotMap` (`u64` handle `index | generation`, separação Hot `MeshDrawMeta` 32B / Cold `MeshColdMeta`) em `src/gpu_memory.hpp`.
  - `DeletionRing` de capacidade fixa sem alocação de heap, sincronizado por `timeline_semaphore`.
  - `Mega-Buffer` (Vertex 64 MB / Index 32 MB em VRAM com `VkDeviceAddress`) + `RingStagingTransfer` (16 MB) com upload assíncrono na `transfer_queue`.
  - FFI Zero-Copy ReBAR/WC (`nkrhuap_begin_frame` / `nkrhuap_submit_frame` / `nkrhuap_load_meshes` / `nkrhuap_release_meshes`), `WriteOnlyFrameSlice` e *Batch Drop* no Rust, shaders `vs_6_2` com `vk::RawBufferLoad` e `static_assert`/`const assert!` de ABI (`NkGpuInstance` de 64 bytes).
- [x] **Fase 3 — GPU-Driven Rendering, Async Compute e ThinLTO (3A–3E):**
  - **3A:** `DeletionRing` estendido para `PendingImageRetirement`, `PendingBufferRetirement` e `PendingSwapchainRetirement`, eliminando `vkDeviceWaitIdle` do caminho de resize em `beginFrame`.
  - **3B:** `NkWeatherProfile` (64 B), `NkFrameConstants` (256 B) via `frame_constants_bda`, bitfield `NK_INSTANCE_FLAG_*` preservando `NkGpuInstance == 64 B`, e PSO dedicada (`shader_fade.frag.hlsl` com dither Bayer 4×4) para preservar *Early-Z* no pass opaco.
  - **3C:** `MeshBounds` SoA (16 B), `MeshMetaTable` (`GpuMeshRecord` 32 B via BDA), `IndirectDrawBuffers`, `cull.comp.hlsl` (`cs_6_2` com compactação por subgrupo) e `vkCmdDrawIndexedIndirectCount` via `nkrhuap_submit_frame_indirect`.
  - **3D:** `compute_timeline` dedicado para `compute_queue`, handoffs `transfer` → `compute` → `graphics` e `VkQueryPool` de timestamps GPU (`nkrhuap_get_gpu_timings`).
  - **3E:** feature Cargo `static-lto` + `NKRHUAP_STATIC_LTO=ON` isolada em `build-static-lto/` (`clang-cl /clang:-flto=thin` + `#[link(kind = "static")]`); `rustc 1.99.1` (LLVM `23.1.1`) vs `clang-cl 22.1.3` documentado para cross-language ThinLTO.
- [x] **Estabilização de Runtime (WSI, Borrow Rust e Validation Layers):**
  - Correção de erro de *borrow* em `salkantkay/src/main.rs` (`drop(arena)` antes de `set_frame_constants` e `submit_frame_indirect`).
  - Remoção de `SDL_WINDOW_VULKAN` em `salkantkay/src/window.rs` (a `VkSurfaceKHR` é criada via WSI nativo Win32 no C++, sem exigir a feature `vulkan` na SDL3).
  - Habilitação de `VkPhysicalDeviceFeatures::shaderInt64` (BDA `uint64_t` em `shader.vert.hlsl` e `cull.comp.hlsl`) e `VkPhysicalDeviceVulkan13Features::shaderDemoteToHelperInvocation` (`discard` em `shader_fade.frag.hlsl`), eliminando os erros `VUID-VkShaderModuleCreateInfo-pCode-08740`.
  - Rebuild limpo contra Vulkan SDK `1.4.370.0` (4 shaders `.spv` e 11 exports C ABI em `nkrhuap.dll`).

- [x] **Fase 3.5 — Fundação Técnica e Observabilidade:**
  - Codegen leve de ABI em Rust no build ([`salkantkay/abi_codegen.rs`](salkantkay/abi_codegen.rs)) gerando `include/nkrhuap_abi.hpp`, `salkantkay/src/ffi_abi.rs` e `src/shaders/common_abi.hlsli` com `static_assert`/`const assert!` (tamanho, alinhamento e offset); `NkGpuInstance` travado em **64 B** (flags `FOLIAGE_CUTOUT`, `WIND_ANIMATED`, `CAMERA_FADE_ENABLED`, `LOCKON_OCCLUDER`), `NkFrameConstants` = **256 B** (`view_proj`, `prev_view_proj`, frustum, exposição, `d_min`/`d_max`) e `NkFrameAuxConstants` = **128 B** contíguos (`NkWeatherProfile` + `NkCameraMotion`).
  - `src/shaders/common.hlsli` (`-I src/shaders` + dependências de headers no `CMakeLists.txt`), `composite.vert.hlsl` e `composite.frag.hlsl` (fullscreen triangle sem vertex buffer + tone map ACES aproximado).
  - `glam` (`0.30.10`), `CameraMode` (`ThirdPerson`, `LockOn`, `InteractFocus`, `FreeFly`) e `InputState` expandido em `salkantkay/src/window.rs` (teclado, mouse relativo/wheel, `dt` limitado e suporte a `SDL_Gamepad` com hotplug, deadzone radial, curva de resposta quadrática e gatilho de *lock-on*).
  - Streams de vértice **SoA** no `MegaBuffer` (`pos_buffer` 12 B/vértice + `attr_buffer` 32 B/vértice, alocador único por contagem de vértices alinhado a 4 vértices para `vertexOffset` idêntico) e `nkrhuap_load_meshes_soa` (mantendo `nkrhuap_load_meshes` compatível).
  - `GpuImage` (tracking de layout/queue-family e views por mip), `SamplerCache` (incluindo `VK_SAMPLER_REDUCTION_MODE_MIN` para Hi-Z) e `BindlessTextureHeap` persistente (`UPDATE_AFTER_BIND` / `PARTIALLY_BOUND`) em `src/gpu_resources.{hpp,cpp}`.
  - Target offscreen **HDR** (`VK_FORMAT_R16G16B16A16_SFLOAT`) reciclado via `image_deletion_ring_` no resize + pass `Composite.ToneMap` (`loadOp = DONT_CARE`, `composite_descriptor_set` por frame-in-flight com `hdr_view_generation_` eliminando `VUID-vkUpdateDescriptorSets-None-03047`) para a swapchain `B8G8R8A8_SRGB`.
  - Features extras habilitadas condicionalmente (`samplerFilterMinmax`, `shaderFloat16`, `storageBuffer16BitAccess`, `shaderSampledImageArrayNonUniformIndexing`, `descriptorBindingSampledImageUpdateAfterBind`), `VK_EXT_debug_utils` (nomes de objetos/labels), `VkPipelineCache` persistido em disco (`pipeline_cache.bin`, validado por `VkPipelineCacheHeaderVersionOne` e escrita atômica) e `VK_EXT_device_fault` opcional em `VK_ERROR_DEVICE_LOST`.
  - Build limpo (`0` erros, `0` warnings), **6** shaders `.spv` e **13** exports C ABI em `nkrhuap.dll` (zero imports de `SDL3.dll`/`vulkan-1.dll`).

### Próximos Passos (Roadmap Modular: `4A → 4B → 4C → 5 → 6A → 6B → 6C → 6.5 → 7 → 8`)

> Detalhamento completo em [docs/WALKTHROUGH.md](docs/WALKTHROUGH.md).

- [ ] **Fase 4A — Câmera, *Camera-Relative*, *Reversed-Z* e *Fixed Timestep*:** `camera.rs` (3ª pessoa com *spring-arm*/*lock-on* e *free-fly* debug), coordenadas `f64 → f32` relativas à câmera, *Reversed-Z*, *fixed timestep* (30/60 Hz) e ImGui restrito a `#ifdef NK_DEBUG_UI` (+ *hot-reload* opcional).
- [ ] **Fase 4B — *Cooker* Offline `.glb → .nkm` e Colisão CPU:** CLI offline gerando streams SoA, `MeshBounds`, reordenação de cache (`meshoptimizer`) e colisão simplificada; *raycast/sphere-cast* CPU do *spring-arm* (zero *GPU readback*).
- [ ] **Fase 4C — *Cooker* de Texturas `.nkt` e Ativação *Bindless*:** compressão offline **BC1/BC3/BC5/BC7** + **ORM** (`AO/Roughness/Metallic`) com mips e ativação do descriptor set *bindless* via `material_id` em `NkGpuInstance` (64 B).
- [ ] **Fase 5 — Hi-Z *Two-Phase*, *Fade*/Vegetação e *Profiling* por Pass:** pirâmide Hi-Z `min` (*Reversed-Z*), 3 listas indiretas (`opaque`, `fade`, `occluded`), `pipeline_fade` com IGN/Blue-Noise, separação de vegetação/*cutout* + flag de vento (mantendo `shader.frag.hlsl` sem `discard`), `VkQueryPool` por pass e avaliação de `VK_EXT_swapchain_maintenance1`.
- [ ] **Fase 6A — Sombras (CSM), `Sky LUT` e `Composite/AgX`:** cascatas direcionais consumindo apenas stream SoA 12 B, `Transmittance`/`Sky-View LUT` e composição HDR com *tone mapping* AgX/ACES.
- [ ] **Fase 6B — *Froxel Volumetric Fog* 3D:** grade 3D na `compute_queue` (`inject → scatter → integrate`) com Henyey-Greenstein, CSM e reprojeção temporal.
- [ ] **Fase 6C — Nuvens *Raymarched*, Partículas GPU-Driven e *Decals*:** nuvens em *half/quarter-res*, partículas ping-pong (chuva/esporos/poeira) em *async compute* + `vkCmdDrawIndirect` e *decals* *screen-space* opcionais.
- [ ] **Fase 6.5 — UI Minimalista Própria em Vulkan:** `SDF` + `MSDF` + *backdrop blur* 1/4 res em draw instanciado único após `Composite/Tone Map` (sem *pause screen*).
- [ ] **Fase 7 — MLP Adaptativo e Métricas Completas:** `ml_adaptive.comp.hlsl` calibrado sobre conteúdo real (texturas BC5/BC7, CSM, volumétricos e UI ativos) com `VkQueryPool` completo.
- [ ] **Fase 8 — Trilhas Paralelas (A–E):**
  - **A:** personagem, *skinning* esquelético e ECS amplo.
  - **B:** mundo aberto, resiliência (`MegaBuffer`/limites/`VK_ERROR_DEVICE_LOST`) e escalabilidade provisória para hardware fraco.
  - **C:** áudio, Config/Save/Options e *frame pacing* (VRR/60/120/144 Hz).
  - **D:** rede MMORPG sobre *fixed timestep* e IDs lógicos estáveis.
  - **E:** `SPIRV-Reflect`, alinhamento LLVM/`static-lto`, `VCPKG_INSTALLED_DIR`, CRT, `.pdb` e *clean-machine testing*.

## Build e Run
**Pré-requisitos:**
- Clang
- C++23
- Rust toolchain
- CMake and Ninja
- Vulkan SDK (v1.4)
- DXC (É o DirectX Shader Compiler)

```bash
cd salkantkay/
cargo run
```
