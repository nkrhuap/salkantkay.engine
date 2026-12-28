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

### Próximos Passos (Evoluções Futuras)
- [ ] **Hi-Z Two-Phase Occlusion Culling** (pirâmide de profundidade *Reversed-Z* + re-test de oclusão).
- [ ] **Pass dedicado de fade/material** despachando instâncias `CAMERA_FADE_ENABLED` / `LOCKON_OCCLUDER` na `pipeline_fade` e workloads de ML na `compute_queue`.
- [ ] **Alinhamento de versão LLVM** para link final cross-language ThinLTO (`cargo build --release --features static-lto`).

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
