# Walkthrough: Consolidação do FFI-Binding (`nkrhuap` ↔ `salkantkay`)

## Mudanças Realizadas

### 1. Configuração CMake e Dependências
- [vcpkg.json](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/vcpkg.json): mantida a dependência `sdl3` (sem a feature `vulkan`) para prover `SDL3.lib`/`SDL3.dll` ao `sdl3-sys` no Rust.
- [CMakeLists.txt](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/CMakeLists.txt):
  - Removidos `find_package(sdl3 REQUIRED)`, `SDL3::SDL3` e `Vulkan::shaderc_combined`.
  - Movidos `CMAKE_CXX_STANDARD 23` / `CMAKE_CXX_STANDARD_REQUIRED ON` para antes de `add_library(nkrhuap SHARED ...)` e aplicado `target_compile_features(nkrhuap PRIVATE cxx_std_23)`, corrigindo a compilação C++23 no `clang-cl`.
  - Adicionadas definições `VK_USE_PLATFORM_WIN32_KHR`, `WIN32_LEAN_AND_MEAN` e `NOMINMAX` em `WIN32`.

### 2. Fronteira C ABI
- [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp):
  - Definida `EngineInitDesc` (`window_handle`, `display_handle`, `width`, `height`) em layout C POD de 24 bytes em x86_64.
  - Atualizadas as funções exportadas: `nkrhuap_create_app(const EngineInitDesc *desc)`, `nkrhuap_resize(Application *app, uint32_t width, uint32_t height)`, `nkrhuap_render_frame(Application *app)` e `nkrhuap_destroy_app(Application *app)`.
  - Macro `NK_EXPORT` diferenciando `BUILD_DLL` (`dllexport` vs `dllimport`).
- [api_bridge.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/api_bridge.cpp): removida dependência de `SDL3/SDL.h` e `nkrhuap_poll_events`; adicionadas validações de ponteiros e encaminhamento de `nkrhuap_resize`.

### 3. Núcleo C++23 / Vulkan 1.4
- [application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp) e [application.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.cpp):
  - Alinhada a tag `struct Application` com a forward declaration em [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp) (eliminando `-Wmismatched-tags`).
  - Removida toda a acoplagem com `SDL3` e `shaderc/shaderc.hpp`.
  - `createVulkanInstance()` agora solicita `VK_KHR_surface` + `VK_KHR_win32_surface` e verifica disponibilidade de `VK_LAYER_KHRONOS_validation` via `vkEnumerateInstanceLayerProperties`.
  - `createSurface()` cria a `VkSurfaceKHR` nativamente via `vkCreateWin32SurfaceKHR`.
  - `createShaderModule()` resolve `.spv` relativo ao diretório do executável (`<exe_dir>/shaders/*.spv`, com fallback para `src/shaders/`).
  - `render()` trata janela minimizada (`width == 0 || height == 0`), só avança `frame_index` / `next_signal_value` após `vkAcquireNextImageKHR` bem-sucedido (evitando deadlock no `timeline_semaphore` em `VK_ERROR_OUT_OF_DATE_KHR`) e verifica `VK_ERROR_OUT_OF_DATE_KHR` / `VK_SUBOPTIMAL_KHR` em `vkQueuePresentKHR`.
  - `shutdown()` protege chamadas de limpeza contra inicialização parcial.
- [utils.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/utils.hpp) e [utils.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/utils.cpp): adicionado `getExecutableDirectory()` e suporte a `std::filesystem::path` em `readBinaryFile()`.

### 4. Frontend Rust e Empacotamento
- [build.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/build.rs): configurado `-DCMAKE_BUILD_TYPE=Release` para o `Ninja`, cópia de `nkrhuap.dll`, `SDL3.dll` (incluindo fallback em `build/vcpkg_installed/x64-windows/bin/`), shaders `.spv` para `target/<profile>/shaders/`, e `cargo:rerun-if-changed` para `include/` e `vcpkg.json`.
- [ffi.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/ffi.rs): `EngineInitDesc` e assinaturas `extern "C"` alinhadas com [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp).
- [window.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/window.rs): wrapper RAII `SdlWindow` via `sdl3-sys` com extração de `HWND`/`HINSTANCE` (`SDL_GetWindowProperties`), `SDL_GetWindowSizeInPixels` e polling de eventos (`SDL_EVENT_QUIT`, `SDL_EVENT_WINDOW_CLOSE_REQUESTED`, `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED`).
- [main.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/main.rs): wrapper RAII `Engine` declarado após `SdlWindow` para garantir destruição da `VkSurfaceKHR` antes do `HWND`, e loop principal integrado.

---

## O Que Foi Testado e Resultados Observados

1. **Compilação C++ + Rust (`cargo build` em `salkantkay/`):**
   - Executado com sucesso após a última edição (`Finished dev profile [unoptimized + debuginfo] target(s) in 10.54s`, exit code `0`, sem erros ou warnings em C++ e Rust).
2. **Verificação estática (`cargo check` em `salkantkay/`):**
   - Concluído em `0.19s` com exit code `0`.
3. **Artefatos gerados em `salkantkay/target/debug/`:**
   - `salkantkay.exe`, `nkrhuap.dll`, `SDL3.dll`, `shaders/shader.vert.spv`, `shaders/shader.frag.spv`.
4. **Inspeção COFF (`llvm-readobj --coff-exports --coff-imports`):**
   - `nkrhuap.dll` exporta `nkrhuap_create_app`, `nkrhuap_destroy_app`, `nkrhuap_render_frame` e `nkrhuap_resize`, sem dependência de `SDL3.dll`.
   - `salkantkay.exe` importa `SDL3.dll` e `nkrhuap.dll`.

## Verificação Pendente (Manual)
- A execução interativa da janela (`cargo run` em `salkantkay/`) — abertura da janela, renderização do triângulo, redimensionamento/minimização e fechamento limpo — ainda precisa ser executada diretamente na sua sessão gráfica local.

---

# Fase 1: Evolução Arquitetural (HPC, Vulkan 1.4 e Multi-Queue)

## Mudanças Realizadas

- [README.md](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/README.md): atualizadas a **Tese**, **Arquitetura** e o diagrama Mermaid alvo para refletir GPU-Driven Rendering (`Mega-Buffer`, `BDA`, `Multi-Draw Indirect`, `Compute Culling`), `Generational SoA SlotMap`, `Zero-Copy ReBAR/WC`, `Multi-Queue Timeline`, `Fixed-Size Ring Deletion Buckets` e `staticlib + ThinLTO`.
- [CMakeLists.txt](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/CMakeLists.txt): removido o link estático com `Vulkan::Vulkan` (`vulkan-1.lib`), mantendo `Vulkan::Headers` + `Vulkan::volk` (`VK_NO_PROTOTYPES` puro), e adicionada a opção `NKRHUAP_STATIC_LTO` (`STATIC` + `-flto=thin`).
- [application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp) e [application.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.cpp):
  - Adicionado `volkLoadDevice(device)` após `vkCreateDevice`, eliminando o dispatch indireto pelo *loader trampoline*.
  - Habilitadas features obrigatórias e opcionais de Vulkan 1.2/1.3/1.4: `bufferDeviceAddress`, `drawIndirectCount`, `descriptorIndexing`, `descriptorBindingPartiallyBound`, `runtimeDescriptorArray`, `scalarBlockLayout`, `maintenance4`, `pushDescriptor`, `dynamicRenderingLocalRead`, `maintenance5`, `maintenance6`.
  - Substituída `findGraphicsQueue()` por `findQueueFamilies()` com descoberta dedicada de `Compute` (`!GRAPHICS`) e `Transfer DMA` (`!(GRAPHICS | COMPUTE)`), com fallback determinístico.
  - Detectado suporte a ReBAR (`DEVICE_LOCAL | HOST_VISIBLE` > 256 MB) em `initializeVMA()`.
  - Eliminadas alocações de `std::vector` no hot loop `render()` (`layout_barriers` e `present_signal` convertidos para `std::array`) e em `createGraphicsPipeline()`.
  - Adicionado `VkPipelineCache` (`pipeline_cache`), troca de swapchain com `oldSwapchain`, contagem `minImageCount + 1` (limitada a `maxImageCount`) e preferência por `VK_PRESENT_MODE_MAILBOX_KHR`.

## Validação Observada (Fase 1)
- `cargo build` em `salkantkay/`: concluído com exit code `0` (`Finished dev profile [unoptimized + debuginfo] target(s) in 9.93s`).
- `cargo check` em `salkantkay/`: concluído com exit code `0` em `0.18s`.
- `llvm-readobj --coff-exports --coff-imports salkantkay\target\debug\nkrhuap.dll`: confirmada ausência de importação de `vulkan-1.dll` e `SDL3.dll`, mantendo os 4 exports C ABI (`nkrhuap_create_app`, `nkrhuap_destroy_app`, `nkrhuap_render_frame`, `nkrhuap_resize`).

---

# Fase 2: Generational SoA SlotMap, DeletionRing, Mega-Buffer e FFI Zero-Copy ReBAR/WC

## Mudanças Realizadas

- **Contratos C ABI e Verificação Estática de Layout:**
  - [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp) e [api_bridge.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/api_bridge.cpp): adicionados `NkMeshHandle` (`uint64_t`), `NkVertex` (24 B), `NkGpuInstance` (64 B — 1 linha de cache com matriz afim 3x4 row-major), `NkMeshUploadDesc` (24 B sem padding interno), `NkDrawBatch` (16 B), `NkFrameWriteArena` (16 B) e as funções `nkrhuap_load_meshes`, `nkrhuap_release_meshes`, `nkrhuap_begin_frame` e `nkrhuap_submit_frame`, validadas por `static_assert`.
- **Subsistemas de Memória GPU em C++23:**
  - [gpu_memory.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.hpp) e [gpu_memory.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.cpp):
    - `DeletionRing<PendingMeshRetirement, 4096>`: ring buffer de capacidade fixa, zero alocação de heap e zero `std::function`, liberado em $O(1)$ por `vkGetSemaphoreCounterValue`.
    - `MeshSlotMap`: SoA Hot/Cold split (`MeshDrawMeta` de 32 B separado de `MeshColdMeta`), com handles geracionais `u64` (`generation << 32 | index`) imunes a ABA.
    - `MegaBuffer` + `FreeListAllocator`: sub-alocador coalescente com `VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT` (64 MB Vertex / 32 MB Index em VRAM).
    - `RingStagingTransfer`: staging mapeado (16 MB) com 4 slots de command pool e upload assíncrono via `transfer_queue` + timeline semaphore próprio.
    - `FrameInstanceArena`: buffer mapeado persistente por frame (`VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT` — seleciona ReBAR automaticamente quando disponível).
- **Pipeline BDA & Integração `Application`:**
  - [CMakeLists.txt](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/CMakeLists.txt), [shader.vert.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/shader.vert.hlsl) e [shader.frag.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/shader.frag.hlsl): perfil `vs_6_2`/`ps_6_2` com `-fspv-target-env=vulkan1.3` e `vk::RawBufferLoad<NkGpuInstance>` via Push Constants (`instance_bda`), eliminando descriptor sets.
  - [application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp) e [application.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.cpp): integrados `loadMeshes`, `releaseMeshes`, `beginFrame`, `submitFrame` (instanced draw sobre `MegaBuffer` + sincronização de `transfer_timeline` quando há uploads novos).
- **Frontend Rust Zero-Copy & Batch Drop:**
  - [ffi.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/ffi.rs) e [main.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/main.rs): `const assert!` de layout ABI, `WriteOnlyFrameSlice` (escrita sequencial via `ptr::write`, sem leitura em memória WC/ReBAR), `MeshHandle` com *Batch Drop* via `ReleaseQueue`, e renderização de 2 instâncias animadas a partir do `MegaBuffer`.

## Validação Observada (Fase 2)
- `cargo build` em `salkantkay/`: concluído com exit code `0` (`Finished dev profile [unoptimized + debuginfo] target(s) in 17.51s`).
- `cargo check` em `salkantkay/`: concluído com exit code `0` em `0.28s`.
- `llvm-readobj --coff-exports --coff-imports salkantkay\target\debug\nkrhuap.dll`: confirmados os 8 exports C ABI (`nkrhuap_begin_frame`, `nkrhuap_create_app`, `nkrhuap_destroy_app`, `nkrhuap_load_meshes`, `nkrhuap_release_meshes`, `nkrhuap_render_frame`, `nkrhuap_resize`, `nkrhuap_submit_frame`) e ausência de imports de `SDL3.dll` ou `vulkan-1.dll`.
- Artefatos gerados em `salkantkay/target/debug/`: `nkrhuap.dll` (247808 B), `salkantkay.exe` (173056 B), `shaders/shader.vert.spv` (1744 B), `shaders/shader.frag.spv` (488 B).

## Verificação Pendente (Manual)
- Executar `cargo run` dentro de `salkantkay/` na sessão gráfica local para validar visualmente os 2 triângulos animados, redimensionamento, minimização e encerramento limpo sem avisos das validation layers.

---

# Fase 3: GPU-Driven Rendering, Async Compute e ThinLTO

> **Status:** Sub-marcos **3A → 3E** implementados e validados via build/check/inspeção COFF (preservando integralmente o histórico da consolidação FFI, Fase 1 e Fase 2).

## Mudanças Implementadas (Fase 3)
- **Documentação no Repositório:** criado [ARCHITECTURE_LOG.md](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/docs/ARCHITECTURE_LOG.md) e linkado em [README.md](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/README.md).
- **3A — `DeletionRing` Transiente e Resize sem Stall:** [gpu_memory.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.hpp), [application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp) e [application.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.cpp) com `PendingImageRetirement`, `PendingBufferRetirement`, `PendingSwapchainRetirement` e aposentadoria assíncrona baseada em `last_submitted_timeline` no `beginFrame`.
- **3B — `WeatherProfile`, Flags e PSO de Fade:** [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp), [api_bridge.cpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/api_bridge.cpp), [shader.vert.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/shader.vert.hlsl), [shader.frag.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/shader.frag.hlsl) e [shader_fade.frag.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/shader_fade.frag.hlsl) com `NkWeatherProfile` (64 B), `NkFrameConstants` (256 B), `NK_INSTANCE_FLAG_*`, `frame_constants_bda` e `pipeline_fade` separada (dither Bayer 4×4 preservando *Early-Z* no pass opaco).
- **3C — `MeshBounds` SoA + Compute Culling + MDI:** `MeshBounds` (16 B), `GpuMeshRecord` (32 B), `MeshMetaTable`, `IndirectDrawBuffers`, [cull.comp.hlsl](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/shaders/cull.comp.hlsl) (`cs_6_2` com compactação por subgrupo `WaveActiveCountBits` / `WavePrefixCountBits`) e `submitFrameIndirect` com `vkCmdDrawIndexedIndirectCount`.
- **3D — Async Compute Timeline + GPU Timestamps:** `compute_timeline`, `compute_cmd_pool`/`compute_cmd_buffer` por frame, `VkQueryPool` (`VK_QUERY_TYPE_TIMESTAMP`) sem stall e `nkrhuap_get_gpu_timings`.
- **3E — Perfil `staticlib` / ThinLTO e Correção de Borrow:** [Cargo.toml](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/Cargo.toml), [CMakeLists.txt](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/CMakeLists.txt), [build.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/build.rs) (isolando `static-lto` em `build-static-lto/`), [ffi.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/ffi.rs) e [main.rs](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/salkantkay/src/main.rs) (corrigido erro de borrow com `drop(arena)` antes de `set_frame_constants` e `submit_frame_indirect`).

## Validação Observada (Fase 3)
- Reconfiguração limpa do CMake contra **Vulkan SDK `1.4.370.0`** com **Clang `22.1.3`** (`[5/5] Linking CXX shared library nkrhuap.dll`, exit code `0`).
- `cargo build` em `salkantkay/`: concluído com exit code `0` (`Finished dev profile [unoptimized + debuginfo] target(s) in 8.90s`).
- `cargo check` (`0.21s`) e `cargo check --features static-lto` (`7.42s`): exit code `0`.
- `llvm-readobj --coff-exports --coff-imports` em `salkantkay/target/debug/nkrhuap.dll`: confirmados os **11** exports C ABI (`nkrhuap_begin_frame`, `nkrhuap_create_app`, `nkrhuap_destroy_app`, `nkrhuap_get_gpu_timings`, `nkrhuap_load_meshes`, `nkrhuap_release_meshes`, `nkrhuap_render_frame`, `nkrhuap_resize`, `nkrhuap_set_frame_constants`, `nkrhuap_submit_frame`, `nkrhuap_submit_frame_indirect`) sem imports de `SDL3.dll` ou `vulkan-1.dll`.
- Artefatos em `salkantkay/target/debug/`: `nkrhuap.dll` (`268288 B`), `salkantkay.exe` (`174080 B`), `build/nkrhuap.lib` (`3698 B`, import lib da DLL), `cull.comp.spv` (`7312 B`), `shader.vert.spv` (`4072 B`), `shader.frag.spv` (`488 B`), `shader_fade.frag.spv` (`1468 B`).
- **Observação de toolchain:** `rustc 1.99.1` utiliza **LLVM `23.1.1`**, enquanto `clang-cl` (VS 2026) utiliza **LLVM `22.1.3`**. Para o link final `cargo build --release --features static-lto` cross-language, será necessário alinhar a versão de LLVM ou manter fallback `staticlib` sem bitcode cross-language.
- **Correções de Runtime Aplicadas (commit `c9e9b0c`):**
  - `salkantkay/src/main.rs`: `drop(arena)` antes de `set_frame_constants` / `submit_frame_indirect` (corrige erro de *borrow* `E0502`).
  - `salkantkay/src/window.rs`: removida a flag `SDL_WINDOW_VULKAN` de `SDL_CreateWindow`, já que a `SDL3.dll` compilada sem a feature `vulkan` não a suporta e a `VkSurfaceKHR` é criada nativamente via `vkCreateWin32SurfaceKHR`.
  - `src/application.cpp`: habilitadas `VkPhysicalDeviceFeatures::shaderInt64 = VK_TRUE` e `VkPhysicalDeviceVulkan13Features::shaderDemoteToHelperInvocation = VK_TRUE` em `Application::createDevice` para atender `VUID-VkShaderModuleCreateInfo-pCode-08740` em `shader.vert.hlsl`, `cull.comp.hlsl` e `shader_fade.frag.hlsl`.
  - Rebuild validado (`cargo build`, `16.25s`, exit code `0`) e smoke test (`salkantkay.exe` vivo após 2s, `stdout`/`stderr` vazios).
- **Verificação Pendente (Manual):** executar `cargo run` (sem o argumento `build`) dentro de `salkantkay/` na sessão gráfica local para confirmar visualmente os 2 triângulos animados e saída limpa das validation layers.

## 3.1 Compute Culling (Frustum e Hi-Z) + Multi-Draw Indirect

### Objetivo de Baixa Latência
Eliminar o loop de emissão de `vkCmdDrawIndexed` por batch na CPU (presente hoje em `Application::submitFrame`), transferindo a decisão de visibilidade e compactação de draw calls para *compute shaders* operando diretamente sobre memória residente em VRAM via **Buffer Device Address (BDA)** e **Scalar Block Layout** (já habilitados na Fase 1).

### Desenho de Dados Orientado a Cache (SoA)
- **Separação de bounds:** isolar metadados geométricos de culling (`MeshBounds`: esfera delimitadora `{ center[3], radius }` = 16 B, 4 entradas por cache line de 64 B) fora de `MeshDrawMeta` (32 B em [gpu_memory.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.hpp#L82-L90)). O pass de culling lê somente `MeshBounds` e `NkGpuInstance` (64 B), evitando poluir L1/L2 com `vertex_address`/`index_address`.
- **Two-Phase Occlusion Culling (Hi-Z):**
  1. **Fase 1 (Temporal):** testa frustum (6 planos) + projeção da esfera/AABB contra a pirâmide **Hi-Z** do frame anterior. O que passa é renderizado imediatamente e gera a nova profundidade do frame atual.
  2. **Fase 2 (Re-test):** instâncias rejeitadas apenas por oclusão na Fase 1 são re-testadas após a geração da Hi-Z atualizada, eliminando *pop-in* em giros rápidos de câmera (crítico em câmera em 3ª pessoa com *lock-on*).
- **Reversed-Z para precisão da Hi-Z:** migrar projeção e `depthCompareOp` de `VK_COMPARE_OP_LESS` (clear `1.0`) para `VK_COMPARE_OP_GREATER_OR_EQUAL` (clear `0.0`) sobre `VK_FORMAT_D32_SFLOAT`, melhorando a distribuição de mantissa em grandes distâncias e reduzindo *false occlusion*.

### Emissão Indireta e Redução de Contenção Atômica
- **Wavefront/Subgroup Compaction:** nos *compute shaders* (`cs_6_2+` com `-fspv-target-env=vulkan1.3`/`1.4`), evitar um `InterlockedAdd` global por thread. Usar operações de subgrupo (`WaveActiveCountBits` + `WavePrefixCountBits` + `WaveIsFirstLane`) para executar **apenas 1 operação atômica por warp/wavefront** no contador de comandos indiretos (evitando serialização na L2 da GPU).
- **Saída direta para GPU:** cada lane visível grava diretamente um `VkDrawIndexedIndirectCommand` (`indexCount`, `instanceCount`, `firstIndex`, `vertexOffset`, `firstInstance`) no `IndirectBuffer` residente.
- **Consumo sem readback:** o pass gráfico executa `vkCmdDrawIndexedIndirectCount` (feature `drawIndirectCount` já habilitada na Fase 1) sobre o `MegaBuffer` vinculado uma única vez por frame. Custo de CPU passa a $O(1)$ por pass, independente da contagem de instâncias.
- **Barreira `Synchronization2` exata:**
  - `srcStageMask`: `VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT` / `srcAccessMask`: `VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT`.
  - `dstStageMask`: `VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT` / `dstAccessMask`: `VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT`.
  - Sem uso de `ALL_COMMANDS` ou barreiras amplas que forcem *pipeline drain* desnecessário.

---

## 3.2 Sobreposição em `compute_queue` via Timeline Semaphores e Handoffs Seguros

### Topologia de Execução Assíncrona (DAG por Frame)
As três filas já descobertas em `findQueueFamilies()` (`transfer_queue`, `compute_queue`, `gfx_queue`) passam a operar em paralelo com **Timeline Semaphores dedicados por domínio** (`transfer_timeline`, `compute_timeline`, `gfx_timeline`), evitando *false dependencies* no agendador de hardware:

```mermaid
flowchart LR
    subgraph TQ["transfer_queue (DMA)"]
        T1["Upload MegaBuffer / Weather / LUTs"]
    end

    subgraph CQ["compute_queue (Async Compute)"]
        C1["Culling Pass 1 / Skinning / Partículas"]
        C2["Hi-Z Reduction / ML Inference (Frame N)"]
    end

    subgraph GQ["gfx_queue (Graphics)"]
        G1["Main Pass (MDI + Dynamic Rendering)"]
        G2["Pass 2 (Re-test) / Present"]
    end

    T1 -->|"transfer_timeline >= u"| C1
    T1 -->|"transfer_timeline >= u"| G1
    C1 -->|"compute_timeline >= c1"| G1
    G1 -->|"gfx_timeline >= g1 (depth ready)"| C2
    C2 -->|"compute_timeline >= c2"| G2
```

### Regras de Handoff e Ownership entre Filas
- **Buffers (`MegaBuffer`, `FrameInstanceArena`, `IndirectBuffer`):** em GPUs desktop modernas, manter `VK_SHARING_MODE_CONCURRENT` entre famílias distintas evita *Queue Family Ownership Transfer (QFOT)* sem penalidade de compressão de memória. O ordenamento lógico é garantido exclusivamente pelas esperas de `Timeline Semaphore` no `vkQueueSubmit2`.
- **Imagens (`depth_image`, pirâmide Hi-Z, cascatas de sombra, volumes 3D):** usar `VK_SHARING_MODE_EXCLUSIVE` (preservando compressão *DCC / Delta Color Compression* do driver) e executar **QFOT explícito** (`VkImageMemoryBarrier2` com `srcQueueFamilyIndex`/`dstQueueFamilyIndex`):
  - *Release* na fila produtora com `dstStageMask = VK_PIPELINE_STAGE_2_NONE`, `dstAccessMask = 0`.
  - *Acquire* na fila consumidora após esperar o respectivo `Timeline Semaphore`, com `srcStageMask = VK_PIPELINE_STAGE_2_NONE`, `srcAccessMask = 0`.
- **Fallback determinístico:** quando a GPU compartilha famílias (ex.: `compute_queue_fam_idx == gfx_queue_fam_idx`), omitir QFOT e emitir apenas barreira intra-fila (`Synchronization2`).
- **Prevenção de deadlocks e stalls:** nunca incrementar valores de `next_signal_value` / `compute_timeline` antes de confirmar `vkAcquireNextImageKHR` (mantendo o invariante corrigido na Fase 1/2), e limitar *in-flight* por `max_frames_in_flight` para não saturar a fila de comandos nem aumentar *input-to-photon latency*.

### Alinhamento com Recursos Core do Vulkan 1.4
- **`pushDescriptor` (já consultado na Fase 1):** atualizar descriptors transientes (Hi-Z, shadow maps, LUTs) inline no command buffer sem alocar ou reciclar `VkDescriptorSet` via pool.
- **`dynamicRenderingLocalRead`:** viabilizar passes futuros de composição/iluminação *in-tile* sem *round-trip* completo à VRAM em arquiteturas sensíveis à banda.
- **`maintenance5` / `maintenance6`:** simplificar criação de pipelines/layouts e padronizar push constants / bind via structs extensíveis (`vkCmdPushConstants2` / `vkCmdBindDescriptorSets2`).
- **`subgroupSizeControl` / `computeFullSubgroups`:** garantir ocupação determinística de *wavefronts* nos shaders de culling e em futuras cargas de inferência de ML (alinhado à tese do `AGENTS.md`).

---

## 3.3 Perfil `staticlib` com Cross-Language ThinLTO

### Estratégia Dual (Iteração Rápida vs Produção)
- **Desenvolvimento (`NKRHUAP_STATIC_LTO=OFF`):** manter `nkrhuap.dll` (`SHARED`) para rebuild incremental rápido do frontend Rust sem re-linkar o núcleo C++.
- **Produção / Benchmark (`NKRHUAP_STATIC_LTO=ON`):** aproveitar a opção já existente em [CMakeLists.txt](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/CMakeLists.txt#L8) para gerar `nkrhuap.lib` como biblioteca estática contendo **LLVM bitcode ThinLTO** e linká-la via `#[link(kind = "static")]` no perfil de release do Rust.

### Mecanismo de Otimização Cross-Language
- **Eliminação de IAT e *inlining* transversal:** `clang-cl` emite bitcode ThinLTO (validar sintaxe aceita na versão do VS 2026: `-flto=thin` vs `/clang:-flto=thin`) e `rustc` compila com `-Clinker-plugin-lto` usando `lld-link` como linker único.
- **Ganhos esperados:** remoção do salto indireto da *Import Address Table* (`__imp_*`) do Windows, possibilidade de *inlining* de wrappers finos (`nkrhuap_begin_frame`, `nkrhuap_submit_frame`, `nkrhuap_resize`) e melhor localidade de I-cache / predição de desvios.

### Restrições Críticas de Toolchain (Windows)
- **Compatibilidade de versão LLVM:** `clang-cl` e `rustc` devem compartilhar versão compatível de LLVM bitcode; divergências quebram o carregamento de IR no `lld-link`. Caso ocorram, o plano prevê fallback para `staticlib` nativo (sem LTO cross-language, mas ainda eliminando a IAT) + ThinLTO intra-linguagem.
- **Coerência de CRT e visibilidade:** alinhar `/MD` vs `/MT` entre CMake e Rust (`+crt-static`), e garantir ausência de `BUILD_DLL` / `__declspec(dllexport)` no build estático.

---

## 3.4 Ponte de Extensão Visual e de Dados (Compatível com a Fase 2)

> **Garantia de compatibilidade:** todas as extensões abaixo preservam integralmente o layout de 64 bytes de `NkGpuInstance` (1 linha de cache L1), os offsets de `NkVertex` (24 B) e `NkMeshUploadDesc` (24 B) definidos em [nkrhuap_api.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/include/nkrhuap_api.hpp).

### A. `WeatherProfile` POD Interpolável via `RingStagingTransfer` / ReBAR
- **Layout planejado:** struct C POD compacta e alinhada a 16/64 bytes (validada por `static_assert` em C++23 e `const assert!` em Rust) contendo direção/radiância solar, densidade/cor de neblina volumétrica, direção/intensidade de vento, cobertura de nuvens, parâmetros de umidade/rugosidade de superfície e fator de exposição.
- **Regra de memória WC:** a interpolação temporal entre perfis climáticos ocorre exclusivamente em RAM cacheada no Rust; apenas o resultado final do frame é escrito **de forma sequencial e write-only** no buffer de *Frame Constants* (mapeado em ReBAR ou enviado via `RingStagingTransfer` quando não houver ReBAR).
- **Endereçamento sem quebra de ABI:** o slot `uint64_t reserved` (8 B) já presente em `NkPushConstants` ([application.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/application.hpp#L18-L21)) pode transportar diretamente `frame_constants_bda` (câmera + `WeatherProfile` + parâmetros globais de fade), mantendo o push constant total em 16 bytes e zero descriptor sets obrigatórios.

### B. Flags de Material / Superfície e Near-Plane / Camera-Distance Fade (3ª Pessoa + Lock-On)
- **Expansão semântica sem alterar `sizeof(NkGpuInstance) == 64`:**
  - `material_id` (`uint32_t`): índice em tabela *bindless* de materiais via BDA.
  - `flags` (`uint32_t` bitfield): reservar bits ortogonais para propriedades de renderização e culling — ex.: `ALPHA_MASKED`, `DOUBLE_SIDED`, `WETNESS_AFFECTED`, `WIND_SWAY`, `CAST_SHADOW`, `CAMERA_FADE_ENABLED`, `LOCKON_OCCLUDER` e faixa de LOD (`LOD_BAND`).
- **Near-plane / Camera-distance fade (3ª pessoa com *lock-on*):**
  - Para impedir *clipping* brusco do personagem ou de oclusores próximos à câmera sem o custo de OIT / ordenação por profundidade, aplicar fator `fade = saturate((dist - d_min) / (d_max - d_min))` combinado com **dithering espacial** (Bayer 4×4 ou *Interleaved Gradient Noise* / LUT blue-noise) e `discard` no *fragment shader*.
  - **Preservação de Early-Z:** como `discard` desabilita otimizações *Early-Z* / *Hi-Z* naquele fragmento, restringir o efeito a uma variante de PSO/pipeline dedicada apenas a instâncias marcadas com `CAMERA_FADE_ENABLED` ou `LOCKON_OCCLUDER`, mantendo a geometria opaca padrão em vazão máxima.
  - **Estabilidade temporal:** manter o padrão de dither determinístico em *screen-space* para integração limpa com TAA ou upscaling temporal futuro.

### C. Extensão do `DeletionRing` para Recursos Transientes em `nkrhuap_resize`
- **Reuso do template sem heap:** estender o `DeletionRing<T, Capacity>` existente em [gpu_memory.hpp](file:///c:/Users/hnz28/source/repos/nkrhuap/salkantkay.engine/src/gpu_memory.hpp#L17-L52) com instâncias tipadas separadas (sem `std::function`, sem vtables, flush $O(1)$ via `vkGetSemaphoreCounterValue`):
  - `PendingImageRetirement` (`VkImage`, `VkImageView`, `VmaAllocation`): para depth buffer, pirâmide Hi-Z (e *views* por mip), volumes 3D (fog/froxel), cascatas de sombra (CSM) e LUTs transientes.
  - `PendingSwapchainRetirement` (`VkSwapchainKHR`, views e semáforos): permite aposentar swapchains antigas sem bloquear a CPU/GPU, eliminando gradualmente o `vkDeviceWaitIdle(device)` ainda presente no resize.
  - `PendingBufferRetirement` (`VkBuffer`, `VmaAllocation`): para realocação de `IndirectBuffer`, buffers de culling ou tabelas *bindless* de materiais.
- **Coalescing e backpressure de resize:** durante redimensionamento contínuo (arrasto de janela), coalescer múltiplos eventos `nkrhuap_resize` em uma única recriação no `beginFrame`. Se o anel de deleção encher ou a memória VMA entrar em pressão, executar drenagem seletiva aguardando apenas o `retire_timeline` mais antigo (evitando `vkDeviceWaitIdle` global fora de `shutdown()`).

---

## 3.5 Sequenciamento Incremental e Critérios de Verificação

| Sub-marco | Escopo | Critério de Verificação |
| :--- | :--- | :--- |
| **3A** | `DeletionRing` para imagens/swapchain/buffers + fim do `vkDeviceWaitIdle` no resize | Resize e minimização repetidos sem erros de validation layers nem vazamentos no `vmaDestroyAllocator`. |
| **3B** | `frame_constants_bda` (`WeatherProfile` POD + câmera) + flags em `NkGpuInstance` + fade dithered (PSO separada) | `static_assert`/`const assert!` preservando `NkGpuInstance == 64 B`; early-Z preservado no pass opaco. |
| **3C** | `MeshBounds` SoA + `compute_queue` culling (Frustum + Hi-Z Reversed-Z) + `vkCmdDrawIndexedIndirectCount` | Validation layers limpas nos handoffs QFOT/timeline; contagem de draws na CPU constante ($O(1)$). |
| **3D** | Instrumentação com GPU `VkQueryPool` (timestamps) e overlap de *Async Compute* (ex.: partículas/ML) | Sobreposição observada em profiler (ex.: RenderDoc / PIX / Nsight) entre `compute_queue` e `gfx_queue`. |
| **3E** | Perfil `staticlib` + Cross-Language ThinLTO (`NKRHUAP_STATIC_LTO=ON` + `-Clinker-plugin-lto`) | Build limpo com `lld-link`, ausência de imports `nkrhuap.dll` no executável final e comparação p50/p99 de frame-time. |


