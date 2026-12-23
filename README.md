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

### Próximas Fases
- [ ] **Fase 3 — GPU-Driven Rendering, Async Compute e ThinLTO:**
  - *Compute culling* (Frustum e Hi-Z em *Reversed-Z* com compactação por subgrupo) emitindo `VkDrawIndexedIndirectCommand` + `vkCmdDrawIndexedIndirectCount`.
  - Sobreposição de cargas em `compute_queue` via `Timeline Semaphores` dedicados e handoffs seguros (`transfer` → `compute` → `graphics`, QFOT explícito em imagens `EXCLUSIVE`).
  - Perfil `staticlib` com Cross-Language ThinLTO (`clang-cl` + `rustc -Clinker-plugin-lto` + `lld-link`).
  - Ponte de extensão visual/dados sem quebra da Fase 2: `WeatherProfile` POD via ReBAR/`RingStagingTransfer` (`frame_constants_bda`), bitfield de flags em `NkGpuInstance` (64 B), *near-plane / camera-distance fade* para câmera em 3ª pessoa com *lock-on* e extensão do `DeletionRing` para recursos transientes em `nkrhuap_resize` (volumes 3D, cascatas de sombra, LUTs e swapchain antiga).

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
