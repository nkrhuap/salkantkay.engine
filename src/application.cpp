#include "application.hpp"
#include "utils.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>
#define VOLK_IMPLEMENTATION
#include <Volk/volk.h>
#define VMA_IMPLEMENTATION
#include <vma/vk_mem_alloc.h>

void Application::showError(const std::string &error_message) const {
  std::fprintf(stderr, "[nkrhuap][ERROR] %s\n", error_message.c_str());
#ifdef _WIN32
  OutputDebugStringA(("[nkrhuap][ERROR] " + error_message + "\n").c_str());
#endif
}

bool Application::initialize(const EngineInitDesc &desc) {
  if (!desc.window_handle) {
    showError("Handle de janela nativo invalido.");
    return false;
  }

  window_handle = desc.window_handle;
  display_handle = desc.display_handle;
  width = desc.width > 0 ? desc.width : 1;
  height = desc.height > 0 ? desc.height : 1;

  return initializeVulkan();
}

void Application::flushDeletions(uint64_t completed_timeline) {
  deletion_ring_.flush(completed_timeline,
                       [this](const PendingMeshRetirement &r) {
                         // Zero GPU record so stale indirect lookups cannot draw.
                         mesh_meta_table_.write_record(vma_allocator,
                                                       r.slot_index,
                                                       GpuMeshRecord{});
                         mega_buffer_.free_mesh(r.vertex_byte_offset,
                                                r.vertex_byte_size,
                                                r.index_byte_offset,
                                                r.index_byte_size);
                         mesh_slot_map_.recycle_slot(r.slot_index);
                       });

  image_deletion_ring_.flush(
      completed_timeline, [this](const PendingImageRetirement &img) {
        if (img.view) {
          vkDestroyImageView(device, img.view, nullptr);
        }
        if (img.image && vma_allocator) {
          vmaDestroyImage(vma_allocator, img.image, img.allocation);
        }
      });

  buffer_deletion_ring_.flush(
      completed_timeline, [this](const PendingBufferRetirement &buf) {
        if (buf.buffer && vma_allocator) {
          vmaDestroyBuffer(vma_allocator, buf.buffer, buf.allocation);
        }
      });

  swapchain_deletion_ring_.flush(
      completed_timeline, [this](const PendingSwapchainRetirement &sc) {
        for (uint32_t i{0}; i < sc.count; ++i) {
          if (sc.views[i]) {
            vkDestroyImageView(device, sc.views[i], nullptr);
          }
          if (sc.semaphores[i]) {
            vkDestroySemaphore(device, sc.semaphores[i], nullptr);
          }
        }
        if (sc.swapchain) {
          vkDestroySwapchainKHR(device, sc.swapchain, nullptr);
        }
      });
}

void Application::retireCurrentSwapchainResources(uint64_t retire_timeline) {
  if (depth_image_view || depth_image) {
    PendingImageRetirement img_ret{.image = depth_image,
                                   .view = depth_image_view,
                                   .allocation = depth_image_allocation};
    if (image_deletion_ring_.full()) {
      vkDeviceWaitIdle(device);
      flushDeletions(UINT64_MAX);
    }
    image_deletion_ring_.push(retire_timeline, img_ret);
    depth_image = VK_NULL_HANDLE;
    depth_image_view = VK_NULL_HANDLE;
    depth_image_allocation = nullptr;
  }

  const size_t img_count = swapchain_image_views.size();
  if (img_count <= PendingSwapchainRetirement::max_images &&
      render_complete_semaphores.size() == img_count) {
    PendingSwapchainRetirement sc_ret{};
    sc_ret.swapchain = swapchain;
    sc_ret.count = static_cast<uint32_t>(img_count);
    for (uint32_t i{0}; i < sc_ret.count; ++i) {
      sc_ret.views[i] = swapchain_image_views[i];
      sc_ret.semaphores[i] = render_complete_semaphores[i];
    }
    if (swapchain_deletion_ring_.full()) {
      vkDeviceWaitIdle(device);
      flushDeletions(UINT64_MAX);
    }
    swapchain_deletion_ring_.push(retire_timeline, sc_ret);
    swapchain_image_views.clear();
    render_complete_semaphores.clear();
    swapchain = VK_NULL_HANDLE;
  } else {
    vkDeviceWaitIdle(device);
    destroySwapchain(true);
  }
}

void Application::shutdown() {
  //  Wait in case resources are in use
  if (device) {
    vkDeviceWaitIdle(device);

    flushDeletions(UINT64_MAX);
    transfer_staging_.shutdown();
    mega_buffer_.shutdown();
    mesh_meta_table_.shutdown(vma_allocator);

    if (timestamp_query_pool) {
      vkDestroyQueryPool(device, timestamp_query_pool, nullptr);
      timestamp_query_pool = VK_NULL_HANDLE;
    }

    //  Frame / sync object cleanup
    if (compute_timeline) {
      vkDestroySemaphore(device, compute_timeline, nullptr);
      compute_timeline = nullptr;
    }
    if (timeline_semaphore) {
      vkDestroySemaphore(device, timeline_semaphore, nullptr);
      timeline_semaphore = nullptr;
    }
    for (auto &res : frame_resources) {
      res.indirect_buffers.shutdown(vma_allocator);
      res.constants_arena.shutdown(vma_allocator);
      res.instance_arena.shutdown(vma_allocator);
      if (res.image_acquired_semaphore) {
        vkDestroySemaphore(device, res.image_acquired_semaphore, nullptr);
        res.image_acquired_semaphore = nullptr;
      }
      if (res.compute_cmd_pool) {
        vkDestroyCommandPool(device, res.compute_cmd_pool, nullptr);
        res.compute_cmd_pool = nullptr;
      }
      res.compute_cmd_buffer = nullptr;
      if (res.command_pool) {
        vkDestroyCommandPool(device, res.command_pool, nullptr);
        res.command_pool = nullptr;
      }
      res.command_buffer = nullptr;
    }

    //  Compute culling cleanup
    if (cull_pipeline) {
      vkDestroyPipeline(device, cull_pipeline, nullptr);
      cull_pipeline = VK_NULL_HANDLE;
    }
    if (cull_pipeline_layout) {
      vkDestroyPipelineLayout(device, cull_pipeline_layout, nullptr);
      cull_pipeline_layout = VK_NULL_HANDLE;
    }
    if (cull_descriptor_pool) {
      vkDestroyDescriptorPool(device, cull_descriptor_pool, nullptr);
      cull_descriptor_pool = VK_NULL_HANDLE;
    }
    if (cull_descriptor_set_layout) {
      vkDestroyDescriptorSetLayout(device, cull_descriptor_set_layout, nullptr);
      cull_descriptor_set_layout = VK_NULL_HANDLE;
    }

    //  Pipeline cleanup
    if (pipeline_layout) {
      vkDestroyPipelineLayout(device, pipeline_layout, nullptr);
      pipeline_layout = nullptr;
    }

    if (pipeline_fade) {
      vkDestroyPipeline(device, pipeline_fade, nullptr);
      pipeline_fade = nullptr;
    }

    if (pipeline) {
      vkDestroyPipeline(device, pipeline, nullptr);
      pipeline = nullptr;
    }

    if (pipeline_cache) {
      vkDestroyPipelineCache(device, pipeline_cache, nullptr);
      pipeline_cache = nullptr;
    }

    //  Cleanup shaders
    if (cull_shader) {
      vkDestroyShaderModule(device, cull_shader, nullptr);
      cull_shader = nullptr;
    }
    if (fade_frag_shader) {
      vkDestroyShaderModule(device, fade_frag_shader, nullptr);
      fade_frag_shader = nullptr;
    }
    if (vert_shader) {
      vkDestroyShaderModule(device, vert_shader, nullptr);
      vert_shader = nullptr;
    }

    if (frag_shader) {
      vkDestroyShaderModule(device, frag_shader, nullptr);
      frag_shader = nullptr;
    }

    //  Cleanup Swapchain
    destroySwapchain();

    //  VMA
    if (vma_allocator) {
      vmaDestroyAllocator(vma_allocator);
      vma_allocator = nullptr;
    }
  }

  //  cleanup vulkan
  if (surface && vulkan_instance) {
    vkDestroySurfaceKHR(vulkan_instance, surface, nullptr);
    surface = nullptr;
  }
  if (device) {
    vkDestroyDevice(device, nullptr);
    device = nullptr;
  }
  if (vulkan_instance) {
    vkDestroyInstance(vulkan_instance, nullptr);
    vulkan_instance = nullptr;
  }
  volkFinalize();
}

void Application::resize(uint32_t new_width, uint32_t new_height) {
  width = new_width;
  height = new_height;
  if (width > 0 && height > 0 &&
      (width != swapchain_width || height != swapchain_height)) {
    require_swapchain_in_recreate = true;
  }
}

bool Application::initializeVulkan() {
  if (!createVulkanInstance()) {
    showError("Falha ao iniciar uma instancia Vulkan.");
    return false;
  }
  if (!createSurface()) {
    showError("Falha ao criar janela.");
    return false;
  }
  if (physical_device = findPhysicalDevice(); !physical_device) {
    showError("Falha ao encontrar um dispositivo fisico apropriado.");
    return false;
  }
  if (!findQueueFamilies()) {
    showError("Falha ao encontrar filas Vulkan compativeis.");
    return false;
  }
  if (!createDevice(physical_device)) {
    showError("Nao foi possivel criar o dispositivo logico da GPU.");
    return false;
  }
  if (!initializeVMA()) {
    showError("Nao foi possivel criar um alocador de memoria Vulkan.");
    return false;
  }
  if (!createSwapchain(width, height)) {
    showError("Nao foi possivel criar a Swapchain.");
    return false;
  }

  if (!createShaders()) {
    showError("Falha na criacao dos modulos do shaders.");
    return false;
  }

  if (pipeline = createGraphicsPipeline(); !pipeline) {
    showError("Nao foi possivel inicializar a pipeline grafica.");
    return false;
  }
  if (!createSyncResources()) {
    showError("Nao foi possivel sincronizar os recursos relacionados.");
    return false;
  }

  if (!createCommandBuffers()) {
    showError("Nao foi possivel criar os objetos do command buffer.");
    return false;
  }

  std::array<uint32_t, 3> unique_families{gfx_queue_fam_idx, UINT32_MAX,
                                          UINT32_MAX};
  uint32_t unique_count{1};
  auto push_unique = [&](uint32_t fam_idx) {
    for (uint32_t i{0}; i < unique_count; ++i) {
      if (unique_families[i] == fam_idx) {
        return;
      }
    }
    unique_families[unique_count++] = fam_idx;
  };
  push_unique(compute_queue_fam_idx);
  push_unique(transfer_queue_fam_idx);

  if (!mega_buffer_.initialize(device, vma_allocator, unique_families.data(),
                               unique_count, mega_vertex_bytes,
                               mega_index_bytes)) {
    showError("Falha ao inicializar MegaBuffer.");
    return false;
  }
  if (!transfer_staging_.initialize(device, vma_allocator,
                                    transfer_queue_fam_idx, transfer_queue,
                                    staging_ring_bytes)) {
    showError("Falha ao inicializar RingStagingTransfer.");
    return false;
  }
  if (!mesh_meta_table_.initialize(device, vma_allocator, max_meshes)) {
    showError("Falha ao inicializar MeshMetaTable.");
    return false;
  }

  std::array<uint32_t, 2> gfx_compute_families{gfx_queue_fam_idx, UINT32_MAX};
  uint32_t gc_count{1};
  if (compute_queue_fam_idx != gfx_queue_fam_idx) {
    gfx_compute_families[gc_count++] = compute_queue_fam_idx;
  }

  for (auto &res : frame_resources) {
    if (!res.instance_arena.initialize(device, vma_allocator,
                                       max_instances_per_frame)) {
      showError("Falha ao inicializar FrameInstanceArena ReBAR/WC.");
      return false;
    }
    if (!res.constants_arena.initialize(device, vma_allocator)) {
      showError("Falha ao inicializar FrameConstantsArena.");
      return false;
    }
    if (!res.indirect_buffers.initialize(device, vma_allocator,
                                         gfx_compute_families.data(), gc_count,
                                         max_instances_per_frame)) {
      showError("Falha ao inicializar IndirectDrawBuffers.");
      return false;
    }
  }
  mesh_slot_map_.reserve(max_meshes);

  if (!createComputeCullingPipeline()) {
    showError("Falha ao inicializar pipeline de compute culling.");
    return false;
  }
  if (!createQueryPool()) {
    showError("Falha ao inicializar QueryPool de timestamps GPU.");
    return false;
  }

  return true;
}

bool Application::createVulkanInstance() {
  //  Initialize Volk and load Vk function pointers.
  if (volkInitialize() != VK_SUCCESS) {
    showError("Falha na inicializacao do Volk.");
    return false;
  }

  //  Create the Vulkan Application Instance
  VkApplicationInfo app_info{
      .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
      .pApplicationName = "Salkantkay!",
      .apiVersion = vulkan_version,
  };

  std::vector<const char *> extensions{VK_KHR_SURFACE_EXTENSION_NAME};
#ifdef _WIN32
  extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif

  std::vector<const char *> enabled_layers;
  uint32_t layer_count{0};
  vkEnumerateInstanceLayerProperties(&layer_count, nullptr);
  std::vector<VkLayerProperties> available_layers(layer_count);
  if (layer_count > 0) {
    vkEnumerateInstanceLayerProperties(&layer_count, available_layers.data());
  }
  constexpr const char *validation_layer = "VK_LAYER_KHRONOS_validation";
  for (const auto &layer : available_layers) {
    if (std::strcmp(layer.layerName, validation_layer) == 0) {
      enabled_layers.push_back(validation_layer);
      break;
    }
  }

  VkInstanceCreateInfo instance_create_info{
      .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
      .pApplicationInfo = &app_info,
      .enabledLayerCount = static_cast<uint32_t>(enabled_layers.size()),
      .ppEnabledLayerNames = enabled_layers.data(),
      .enabledExtensionCount = static_cast<uint32_t>(extensions.size()),
      .ppEnabledExtensionNames = extensions.data(),
  };

  if (vkCreateInstance(&instance_create_info, nullptr, &vulkan_instance) !=
      VK_SUCCESS) {
    return false;
  }

  volkLoadInstance(vulkan_instance);
  return true;
}

bool Application::createSurface() {
#ifdef _WIN32
  HINSTANCE hinstance = display_handle
                            ? static_cast<HINSTANCE>(display_handle)
                            : GetModuleHandleW(nullptr);
  VkWin32SurfaceCreateInfoKHR surface_create_info{
      .sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR,
      .hinstance = hinstance,
      .hwnd = static_cast<HWND>(window_handle),
  };
  return vkCreateWin32SurfaceKHR(vulkan_instance, &surface_create_info,
                                 nullptr, &surface) == VK_SUCCESS;
#else
  showError("WSI nativo nao implementado para esta plataforma.");
  return false;
#endif
}

VkPhysicalDevice Application::findPhysicalDevice() {
  uint32_t physical_device_count{0};
  vkEnumeratePhysicalDevices(vulkan_instance, &physical_device_count, nullptr);
  if (physical_device_count == 0) {
    return nullptr;
  }
  std::vector<VkPhysicalDevice> physical_devices(physical_device_count);
  vkEnumeratePhysicalDevices(vulkan_instance, &physical_device_count,
                             physical_devices.data());
  VkPhysicalDevice physical_device{physical_devices[0]};
  for (auto &pDev : physical_devices) {
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(pDev, &props);
    if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
      physical_device = pDev;
      break;
    }
  }

  uint32_t format_count{0};
  vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &format_count,
                                       nullptr);
  std::vector<VkSurfaceFormatKHR> surface_formats(format_count);
  vkGetPhysicalDeviceSurfaceFormatsKHR(physical_device, surface, &format_count,
                                       surface_formats.data());

  bool format_supported{false};
  for (const VkSurfaceFormatKHR &surface_format : surface_formats) {
    if (surface_format.format == swapchain_format) {
      format_supported = true;
      break;
    }
  }
  if (!format_supported) {
    showError("Formato de swapchain requerida não está disponivel.");
    return nullptr;
  }

  return physical_device;
}

bool Application::findQueueFamilies() {
  uint32_t queue_fam_count{0};
  vkGetPhysicalDeviceQueueFamilyProperties2(physical_device, &queue_fam_count,
                                            nullptr);
  if (queue_fam_count == 0) {
    return false;
  }
  std::vector<VkQueueFamilyProperties2> queue_fam_props(
      queue_fam_count, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
  vkGetPhysicalDeviceQueueFamilyProperties2(physical_device, &queue_fam_count,
                                            queue_fam_props.data());

  gfx_queue_fam_idx = UINT32_MAX;
  compute_queue_fam_idx = UINT32_MAX;
  transfer_queue_fam_idx = UINT32_MAX;

  for (uint32_t i{0}; i < queue_fam_count; ++i) {
    const auto flags = queue_fam_props[i].queueFamilyProperties.queueFlags;
    VkBool32 has_present_support{VK_FALSE};
    vkGetPhysicalDeviceSurfaceSupportKHR(physical_device, i, surface,
                                         &has_present_support);

    if (gfx_queue_fam_idx == UINT32_MAX &&
        (flags & VK_QUEUE_GRAPHICS_BIT) && has_present_support) {
      gfx_queue_fam_idx = i;
    }

    // Prefer dedicated async compute queue (Compute without Graphics)
    if (compute_queue_fam_idx == UINT32_MAX &&
        (flags & VK_QUEUE_COMPUTE_BIT) && !(flags & VK_QUEUE_GRAPHICS_BIT)) {
      compute_queue_fam_idx = i;
    }

    // Prefer dedicated DMA transfer queue (Transfer without Graphics/Compute)
    if (transfer_queue_fam_idx == UINT32_MAX &&
        (flags & VK_QUEUE_TRANSFER_BIT) &&
        !(flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT))) {
      transfer_queue_fam_idx = i;
    }
  }

  if (gfx_queue_fam_idx == UINT32_MAX) {
    return false;
  }

  // Deterministic fallbacks when hardware shares queue families
  if (compute_queue_fam_idx == UINT32_MAX) {
    for (uint32_t i{0}; i < queue_fam_count; ++i) {
      if (queue_fam_props[i].queueFamilyProperties.queueFlags &
          VK_QUEUE_COMPUTE_BIT) {
        compute_queue_fam_idx = i;
        break;
      }
    }
    if (compute_queue_fam_idx == UINT32_MAX) {
      compute_queue_fam_idx = gfx_queue_fam_idx;
    }
  }

  if (transfer_queue_fam_idx == UINT32_MAX) {
    for (uint32_t i{0}; i < queue_fam_count; ++i) {
      if (i != gfx_queue_fam_idx &&
          (queue_fam_props[i].queueFamilyProperties.queueFlags &
           VK_QUEUE_TRANSFER_BIT)) {
        transfer_queue_fam_idx = i;
        break;
      }
    }
    if (transfer_queue_fam_idx == UINT32_MAX) {
      transfer_queue_fam_idx = gfx_queue_fam_idx;
    }
  }

  return true;
}

bool Application::createDevice(VkPhysicalDevice physical_device) {
  constexpr float queue_priority{1.0f};
  std::array<uint32_t, 3> unique_families{gfx_queue_fam_idx, UINT32_MAX,
                                          UINT32_MAX};
  uint32_t unique_count{1};

  auto push_unique = [&](uint32_t fam_idx) {
    for (uint32_t i{0}; i < unique_count; ++i) {
      if (unique_families[i] == fam_idx) {
        return;
      }
    }
    unique_families[unique_count++] = fam_idx;
  };
  push_unique(compute_queue_fam_idx);
  push_unique(transfer_queue_fam_idx);

  std::array<VkDeviceQueueCreateInfo, 3> queue_infos{};
  for (uint32_t i{0}; i < unique_count; ++i) {
    queue_infos[i] = VkDeviceQueueCreateInfo{
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = unique_families[i],
        .queueCount = 1,
        .pQueuePriorities = &queue_priority};
  }

  VkPhysicalDeviceVulkan14Features supported_features_14{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
      .pNext = nullptr};
  VkPhysicalDeviceVulkan13Features supported_features_13{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &supported_features_14};
  VkPhysicalDeviceVulkan12Features supported_features_12{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .pNext = &supported_features_13};
  VkPhysicalDeviceFeatures2 supported_features{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &supported_features_12};
  vkGetPhysicalDeviceFeatures2(physical_device, &supported_features);

  if (!supported_features.features.shaderInt64 ||
      !supported_features_13.dynamicRendering ||
      !supported_features_13.synchronization2 ||
      !supported_features_13.shaderDemoteToHelperInvocation ||
      !supported_features_12.timelineSemaphore ||
      !supported_features_12.bufferDeviceAddress) {
    showError("Dispositivo fisico nao cumpre com os requerimentos basicos (shaderInt64, DynamicRendering, Sync2, DemoteToHelperInvocation, TimelineSemaphore, BDA).");
    return false;
  }

  supports_push_descriptor = supported_features_14.pushDescriptor == VK_TRUE;
  supports_dynamic_rendering_local_read =
      supported_features_14.dynamicRenderingLocalRead == VK_TRUE;

  VkPhysicalDeviceVulkan14Features features_14{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
      .pNext = nullptr,
      .dynamicRenderingLocalRead =
          supported_features_14.dynamicRenderingLocalRead,
      .maintenance5 = supported_features_14.maintenance5,
      .maintenance6 = supported_features_14.maintenance6,
      .pushDescriptor = supported_features_14.pushDescriptor,
  };
  VkPhysicalDeviceVulkan13Features features_13{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
      .pNext = &features_14,
      .shaderDemoteToHelperInvocation = VK_TRUE,
      .synchronization2 = VK_TRUE,
      .dynamicRendering = VK_TRUE,
      .maintenance4 = supported_features_13.maintenance4};
  VkPhysicalDeviceVulkan12Features features_12{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
      .pNext = &features_13,
      .drawIndirectCount = supported_features_12.drawIndirectCount,
      .descriptorIndexing = supported_features_12.descriptorIndexing,
      .descriptorBindingPartiallyBound =
          supported_features_12.descriptorBindingPartiallyBound,
      .runtimeDescriptorArray = supported_features_12.runtimeDescriptorArray,
      .scalarBlockLayout = supported_features_12.scalarBlockLayout,
      .timelineSemaphore = VK_TRUE,
      .bufferDeviceAddress = VK_TRUE};
  VkPhysicalDeviceFeatures2 features{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
      .pNext = &features_12,
      .features = {.shaderInt64 = VK_TRUE}};

  constexpr std::array<const char *, 1> device_extensions{
      VK_KHR_SWAPCHAIN_EXTENSION_NAME};
  VkDeviceCreateInfo dev_create_info{
      .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
      .pNext = &features,
      .queueCreateInfoCount = unique_count,
      .pQueueCreateInfos = queue_infos.data(),
      .enabledExtensionCount = static_cast<uint32_t>(device_extensions.size()),
      .ppEnabledExtensionNames = device_extensions.data(),
      .pEnabledFeatures = nullptr};

  if (vkCreateDevice(physical_device, &dev_create_info, nullptr, &device) !=
      VK_SUCCESS) {
    return false;
  }

  // Load device-level ICD entry points directly, bypassing loader trampolines.
  volkLoadDevice(device);

  vkGetDeviceQueue(device, gfx_queue_fam_idx, 0, &gfx_queue);
  vkGetDeviceQueue(device, compute_queue_fam_idx, 0, &compute_queue);
  vkGetDeviceQueue(device, transfer_queue_fam_idx, 0, &transfer_queue);
  if (!gfx_queue || !compute_queue || !transfer_queue) {
    showError("Nao foi possivel obter as filas Vulkan.");
    return false;
  }

  return true;
}

bool Application::initializeVMA() {
  VkPhysicalDeviceMemoryProperties2 mem_props{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
  vkGetPhysicalDeviceMemoryProperties2(physical_device, &mem_props);

  supports_rebar = false;
  for (uint32_t i{0}; i < mem_props.memoryProperties.memoryTypeCount; ++i) {
    const auto &mem_type = mem_props.memoryProperties.memoryTypes[i];
    constexpr VkMemoryPropertyFlags rebar_flags =
        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    if ((mem_type.propertyFlags & rebar_flags) == rebar_flags) {
      const auto heap_size =
          mem_props.memoryProperties.memoryHeaps[mem_type.heapIndex].size;
      if (heap_size > (256ull * 1024ull * 1024ull)) {
        supports_rebar = true;
        break;
      }
    }
  }

  VmaVulkanFunctions vma_function_info{};
  VmaAllocatorCreateInfo vma_allocator_info{
      .flags = VMA_ALLOCATOR_CREATE_BUFFER_DEVICE_ADDRESS_BIT,
      .physicalDevice = physical_device,
      .device = device,
      .pVulkanFunctions = &vma_function_info,
      .instance = vulkan_instance,
      .vulkanApiVersion = vulkan_version};

  vmaImportVulkanFunctionsFromVolk(&vma_allocator_info, &vma_function_info);

  if (vmaCreateAllocator(&vma_allocator_info, &vma_allocator) != VK_SUCCESS) {
    return false;
  }
  return true;
}

bool Application::createSwapchain(uint32_t req_width, uint32_t req_height,
                                  VkSwapchainKHR old_swapchain) {
  VkSurfaceCapabilitiesKHR surface_capabilities{};
  if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
          physical_device, surface, &surface_capabilities) != VK_SUCCESS) {
    showError("Nao pode buscar pelas capacidades da superficie");
    if (old_swapchain != VK_NULL_HANDLE) {
      vkDestroySwapchainKHR(device, old_swapchain, nullptr);
      swapchain = nullptr;
    }
    return false;
  }

  VkExtent2D extent{};
  if (surface_capabilities.currentExtent.width != UINT32_MAX) {
    extent = surface_capabilities.currentExtent;
  } else {
    extent.width = std::clamp(req_width, surface_capabilities.minImageExtent.width,
                              surface_capabilities.maxImageExtent.width);
    extent.height =
        std::clamp(req_height, surface_capabilities.minImageExtent.height,
                   surface_capabilities.maxImageExtent.height);
  }

  if (extent.width == 0 || extent.height == 0) {
    return false;
  }

  uint32_t desired_image_count = surface_capabilities.minImageCount + 1;
  if (surface_capabilities.maxImageCount > 0 &&
      desired_image_count > surface_capabilities.maxImageCount) {
    desired_image_count = surface_capabilities.maxImageCount;
  }

  uint32_t present_mode_count{0};
  vkGetPhysicalDeviceSurfacePresentModesKHR(physical_device, surface,
                                            &present_mode_count, nullptr);
  std::vector<VkPresentModeKHR> present_modes(present_mode_count);
  if (present_mode_count > 0) {
    vkGetPhysicalDeviceSurfacePresentModesKHR(
        physical_device, surface, &present_mode_count, present_modes.data());
  }

  VkPresentModeKHR chosen_present_mode{VK_PRESENT_MODE_FIFO_KHR};
  for (VkPresentModeKHR mode : present_modes) {
    if (mode == VK_PRESENT_MODE_MAILBOX_KHR) {
      chosen_present_mode = mode;
      break;
    }
  }

  VkSwapchainCreateInfoKHR swapchain_create_info{
      .sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR,
      .surface = surface,
      .minImageCount = desired_image_count,
      .imageFormat = swapchain_format,
      .imageColorSpace = VK_COLORSPACE_SRGB_NONLINEAR_KHR,
      .imageExtent{.width = extent.width, .height = extent.height},
      .imageArrayLayers = 1,
      .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
      .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
      .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
      .presentMode = chosen_present_mode,
      .clipped = VK_TRUE,
      .oldSwapchain = old_swapchain};

  VkSwapchainKHR new_swapchain{VK_NULL_HANDLE};
  const VkResult sc_result = vkCreateSwapchainKHR(
      device, &swapchain_create_info, nullptr, &new_swapchain);
  if (sc_result != VK_SUCCESS) {
    showError("Erro ao criar swapchain");
    return false;
  }

  swapchain_width = extent.width;
  swapchain_height = extent.height;
  swapchain = new_swapchain;

  uint32_t image_count{0};
  vkGetSwapchainImagesKHR(device, swapchain, &image_count, nullptr);
  swapchain_images.resize(image_count);
  vkGetSwapchainImagesKHR(device, swapchain, &image_count,
                          swapchain_images.data());
  swapchain_image_views.resize(image_count);

  for (size_t i{0}; i < swapchain_images.size(); ++i) {
    VkImageViewCreateInfo img_view_info{
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = swapchain_images[i],
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = swapchain_format,
        .subresourceRange{.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
                          .levelCount = 1,
                          .layerCount = 1}};

    if (vkCreateImageView(device, &img_view_info, nullptr,
                          &swapchain_image_views[i]) != VK_SUCCESS) {
      showError("Error creating swapchain image views");
      return false;
    }
  }

  render_complete_semaphores.resize(swapchain_images.size());
  for (VkSemaphore &semaphore : render_complete_semaphores) {
    VkSemaphoreCreateInfo semaphore_info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore) !=
        VK_SUCCESS) {
      showError("Erro de criacao do semaforo de renderizacao");
      return false;
    }
  }

  VkImageCreateInfo depth_create_info{
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = depth_format,
      .extent{.width = swapchain_width, .height = swapchain_height, .depth = 1},
      .mipLevels = 1,
      .arrayLayers = 1,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};

  VmaAllocationCreateInfo allocation_info{
      .flags = VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT,
      .usage = VMA_MEMORY_USAGE_AUTO};
  if (vmaCreateImage(vma_allocator, &depth_create_info, &allocation_info,
                     &depth_image, &depth_image_allocation,
                     nullptr) != VK_SUCCESS) {
    showError("Erro ao alocar a profundidade da imagem.");
    return false;
  }

  VkImageViewCreateInfo depth_image_view_info{
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = depth_image,
      .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = depth_format,
      .subresourceRange{.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
                        .levelCount = 1,
                        .layerCount = 1}};
  if (vkCreateImageView(device, &depth_image_view_info, nullptr,
                        &depth_image_view) != VK_SUCCESS) {
    showError("falha ao criar a visualizacao da profundidade da imagem");
    return false;
  }

  return true;
}

void Application::destroySwapchain(bool destroy_swapchain_handle) {
  for (VkImageView swapchain_image_view : swapchain_image_views) {
    vkDestroyImageView(device, swapchain_image_view, nullptr);
  }
  swapchain_image_views.clear();

  for (VkSemaphore &semaphore : render_complete_semaphores) {
    vkDestroySemaphore(device, semaphore, nullptr);
  }
  render_complete_semaphores.clear();

  if (destroy_swapchain_handle && swapchain) {
    vkDestroySwapchainKHR(device, swapchain, nullptr);
    swapchain = nullptr;
  }

  if (depth_image_view) {
    vkDestroyImageView(device, depth_image_view, nullptr);
    depth_image_view = nullptr;
  }
  if (depth_image) {
    vmaDestroyImage(vma_allocator, depth_image, depth_image_allocation);
    depth_image = nullptr;
    depth_image_allocation = nullptr;
  }
}

VkShaderModule
Application::createShaderModule(const std::string &file_name) const {
  const std::filesystem::path exe_shader_path =
      getExecutableDirectory() / "shaders" / (file_name + ".spv");
  std::filesystem::path resolved_path = exe_shader_path;
  if (!std::filesystem::exists(resolved_path)) {
    resolved_path = std::filesystem::path("src/shaders") / (file_name + ".spv");
  }

  const std::vector<uint32_t> spv{readBinaryFile(resolved_path)};
  if (spv.empty()) {
    showError("O spv n existe no caminho: " + exe_shader_path.string());
    return nullptr;
  }

  VkShaderModuleCreateInfo module_create_info{
      .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
      .codeSize = spv.size() * sizeof(uint32_t),
      .pCode = spv.data()};

  VkShaderModule shader_module{nullptr};
  vkCreateShaderModule(device, &module_create_info, nullptr, &shader_module);
  return shader_module;
}

bool Application::createShaders() {
  if (vert_shader = createShaderModule("shader.vert"); !vert_shader) {
    return false;
  }
  if (frag_shader = createShaderModule("shader.frag"); !frag_shader) {
    return false;
  }
  if (fade_frag_shader = createShaderModule("shader_fade.frag");
      !fade_frag_shader) {
    return false;
  }
  if (cull_shader = createShaderModule("cull.comp"); !cull_shader) {
    return false;
  }
  return true;
}

VkPipeline Application::createGraphicsPipeline() {
  VkPushConstantRange push_constant_range{
      .stageFlags = VK_SHADER_STAGE_VERTEX_BIT,
      .offset = 0,
      .size = sizeof(NkPushConstants)};
  VkPipelineLayoutCreateInfo pipeline_layout_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 0,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &push_constant_range};
  if (vkCreatePipelineLayout(device, &pipeline_layout_info, nullptr,
                             &pipeline_layout) != VK_SUCCESS) {
    showError("Impossibilitado de criar o layout da pipeline");
    return nullptr;
  }

  constexpr char entry_point[] = "main";
  std::array<VkPipelineShaderStageCreateInfo, 2> shader_stages{
      VkPipelineShaderStageCreateInfo{
          .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_VERTEX_BIT,
          .module = vert_shader,
          .pName = entry_point},
      VkPipelineShaderStageCreateInfo{
          .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = frag_shader,
          .pName = entry_point}};

  VkVertexInputBindingDescription vertex_binding{
      .binding = 0,
      .stride = sizeof(NkVertex),
      .inputRate = VK_VERTEX_INPUT_RATE_VERTEX};
  std::array<VkVertexInputAttributeDescription, 2> vertex_attributes{
      VkVertexInputAttributeDescription{
          .location = 0,
          .binding = 0,
          .format = VK_FORMAT_R32G32B32_SFLOAT,
          .offset = static_cast<uint32_t>(offsetof(NkVertex, position))},
      VkVertexInputAttributeDescription{
          .location = 1,
          .binding = 0,
          .format = VK_FORMAT_R32G32B32_SFLOAT,
          .offset = static_cast<uint32_t>(offsetof(NkVertex, color))}};
  VkPipelineVertexInputStateCreateInfo vert_input_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
      .vertexBindingDescriptionCount = 1,
      .pVertexBindingDescriptions = &vertex_binding,
      .vertexAttributeDescriptionCount =
          static_cast<uint32_t>(vertex_attributes.size()),
      .pVertexAttributeDescriptions = vertex_attributes.data()};

  VkPipelineInputAssemblyStateCreateInfo input_assembly_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
      .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};

  VkPipelineDepthStencilStateCreateInfo depth_stencil_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO,
      .depthTestEnable = VK_TRUE,
      .depthWriteEnable = VK_TRUE,
      .depthCompareOp = VK_COMPARE_OP_LESS,
      .stencilTestEnable = VK_FALSE};

  VkPipelineViewportStateCreateInfo viewport_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
      .viewportCount = 1,
      .pViewports = nullptr,
      .scissorCount = 1,
      .pScissors = nullptr};

  VkPipelineRasterizationStateCreateInfo raster_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
      .polygonMode = VK_POLYGON_MODE_FILL,
      .cullMode = VK_CULL_MODE_BACK_BIT,
      .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
      .lineWidth = 1.0f};

  VkPipelineMultisampleStateCreateInfo multi_sample_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
      .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};

  VkPipelineColorBlendAttachmentState attach_state{
      .blendEnable = VK_FALSE,
      .colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                        VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT};
  VkPipelineColorBlendStateCreateInfo blend_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
      .attachmentCount = 1,
      .pAttachments = &attach_state};

  constexpr std::array<VkDynamicState, 2> dynamic_state{
      VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dynamic_state_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
      .dynamicStateCount = static_cast<uint32_t>(dynamic_state.size()),
      .pDynamicStates = dynamic_state.data()};

  VkPipelineRenderingCreateInfo render_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
      .colorAttachmentCount = 1,
      .pColorAttachmentFormats = &swapchain_format,
      .depthAttachmentFormat = depth_format};

  VkPipelineCacheCreateInfo cache_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
  if (vkCreatePipelineCache(device, &cache_info, nullptr, &pipeline_cache) !=
      VK_SUCCESS) {
    pipeline_cache = VK_NULL_HANDLE;
  }

  VkGraphicsPipelineCreateInfo pipeline_info{
      .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
      .pNext = &render_info,
      .stageCount = static_cast<uint32_t>(shader_stages.size()),
      .pStages = shader_stages.data(),
      .pVertexInputState = &vert_input_info,
      .pInputAssemblyState = &input_assembly_info,
      .pViewportState = &viewport_info,
      .pRasterizationState = &raster_info,
      .pMultisampleState = &multi_sample_info,
      .pDepthStencilState = &depth_stencil_info,
      .pColorBlendState = &blend_info,
      .pDynamicState = &dynamic_state_info,
      .layout = pipeline_layout,
      .renderPass = VK_NULL_HANDLE};

  if (vkCreateGraphicsPipelines(device, pipeline_cache, 1, &pipeline_info,
                                nullptr, &pipeline) != VK_SUCCESS) {
    showError("Erro ao criar a pipeline.");
    return nullptr;
  }

  // Separate PSO variant for camera-distance / near-plane fade (`discard`).
  // Isolating this preserves hardware Early-Z / Hi-Z on the opaque pipeline.
  std::array<VkPipelineShaderStageCreateInfo, 2> fade_stages{
      shader_stages[0],
      VkPipelineShaderStageCreateInfo{
          .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
          .module = fade_frag_shader,
          .pName = entry_point}};
  pipeline_info.pStages = fade_stages.data();
  if (vkCreateGraphicsPipelines(device, pipeline_cache, 1, &pipeline_info,
                                nullptr, &pipeline_fade) != VK_SUCCESS) {
    showError("Erro ao criar a pipeline de fade.");
    return nullptr;
  }

  return pipeline;
}

bool Application::createComputeCullingPipeline() {
  constexpr std::array<VkDescriptorSetLayoutBinding, 2> bindings{
      VkDescriptorSetLayoutBinding{
          .binding = 0,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
      VkDescriptorSetLayoutBinding{
          .binding = 1,
          .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
          .descriptorCount = 1,
          .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT}};

  VkDescriptorSetLayoutCreateInfo dsl_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .bindingCount = static_cast<uint32_t>(bindings.size()),
      .pBindings = bindings.data()};
  if (vkCreateDescriptorSetLayout(device, &dsl_info, nullptr,
                                  &cull_descriptor_set_layout) != VK_SUCCESS) {
    return false;
  }

  VkDescriptorPoolSize pool_size{
      .type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
      .descriptorCount = max_frames_in_flight * 2};
  VkDescriptorPoolCreateInfo pool_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .maxSets = max_frames_in_flight,
      .poolSizeCount = 1,
      .pPoolSizes = &pool_size};
  if (vkCreateDescriptorPool(device, &pool_info, nullptr,
                             &cull_descriptor_pool) != VK_SUCCESS) {
    return false;
  }

  std::array<VkDescriptorSetLayout, max_frames_in_flight> layouts{};
  layouts.fill(cull_descriptor_set_layout);
  std::array<VkDescriptorSet, max_frames_in_flight> sets{};
  VkDescriptorSetAllocateInfo alloc_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = cull_descriptor_pool,
      .descriptorSetCount = max_frames_in_flight,
      .pSetLayouts = layouts.data()};
  if (vkAllocateDescriptorSets(device, &alloc_info, sets.data()) !=
      VK_SUCCESS) {
    return false;
  }

  // Pre-bake descriptor sets per frame slot: zero descriptor updates per frame.
  for (uint32_t i{0}; i < max_frames_in_flight; ++i) {
    frame_resources[i].cull_descriptor_set = sets[i];
    VkDescriptorBufferInfo cmd_buf_info{
        .buffer = frame_resources[i].indirect_buffers.commands_buffer,
        .offset = 0,
        .range = VK_WHOLE_SIZE};
    VkDescriptorBufferInfo count_buf_info{
        .buffer = frame_resources[i].indirect_buffers.count_buffer,
        .offset = 0,
        .range = VK_WHOLE_SIZE};
    std::array<VkWriteDescriptorSet, 2> writes{
        VkWriteDescriptorSet{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[i],
            .dstBinding = 0,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &cmd_buf_info},
        VkWriteDescriptorSet{
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = sets[i],
            .dstBinding = 1,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = &count_buf_info}};
    vkUpdateDescriptorSets(device, static_cast<uint32_t>(writes.size()),
                           writes.data(), 0, nullptr);
  }

  VkPushConstantRange push_range{
      .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
      .offset = 0,
      .size = sizeof(NkCullPushConstants)};
  VkPipelineLayoutCreateInfo layout_info{
      .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
      .setLayoutCount = 1,
      .pSetLayouts = &cull_descriptor_set_layout,
      .pushConstantRangeCount = 1,
      .pPushConstantRanges = &push_range};
  if (vkCreatePipelineLayout(device, &layout_info, nullptr,
                             &cull_pipeline_layout) != VK_SUCCESS) {
    return false;
  }

  VkComputePipelineCreateInfo comp_info{
      .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage = VkPipelineShaderStageCreateInfo{
          .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
          .stage = VK_SHADER_STAGE_COMPUTE_BIT,
          .module = cull_shader,
          .pName = "main"},
      .layout = cull_pipeline_layout};
  return vkCreateComputePipelines(device, pipeline_cache, 1, &comp_info,
                                  nullptr, &cull_pipeline) == VK_SUCCESS;
}

bool Application::createQueryPool() {
  VkPhysicalDeviceProperties2 props{
      .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  vkGetPhysicalDeviceProperties2(physical_device, &props);
  timestamp_period_ns = props.properties.limits.timestampPeriod;

  uint32_t qf_count{0};
  vkGetPhysicalDeviceQueueFamilyProperties2(physical_device, &qf_count,
                                            nullptr);
  std::vector<VkQueueFamilyProperties2> qf_props(
      qf_count, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
  vkGetPhysicalDeviceQueueFamilyProperties2(physical_device, &qf_count,
                                            qf_props.data());
  if (gfx_queue_fam_idx < qf_count) {
    gfx_supports_timestamps =
        qf_props[gfx_queue_fam_idx].queueFamilyProperties.timestampValidBits >
        0;
  }
  if (compute_queue_fam_idx < qf_count) {
    compute_supports_timestamps =
        qf_props[compute_queue_fam_idx]
            .queueFamilyProperties.timestampValidBits > 0;
  }

  if (!gfx_supports_timestamps && !compute_supports_timestamps) {
    return true;
  }

  VkQueryPoolCreateInfo qp_info{
      .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
      .queryType = VK_QUERY_TYPE_TIMESTAMP,
      .queryCount = max_frames_in_flight * timestamps_per_frame};
  return vkCreateQueryPool(device, &qp_info, nullptr, &timestamp_query_pool) ==
         VK_SUCCESS;
}

void Application::readCompletedTimings(uint32_t frame_resource_index,
                                       uint64_t completed_compute_timeline) {
  if (!timestamp_query_pool || timestamp_period_ns <= 0.0f) {
    return;
  }
  FrameResources &res = frame_resources[frame_resource_index];
  const uint32_t base_query = frame_resource_index * timestamps_per_frame;

  if (res.has_gfx_timestamps) {
    std::array<uint64_t, 2> gfx_ts{};
    if (vkGetQueryPoolResults(device, timestamp_query_pool, base_query, 2,
                              sizeof(gfx_ts), gfx_ts.data(), sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
        gfx_ts[1] >= gfx_ts[0]) {
      last_gfx_ms = static_cast<float>(gfx_ts[1] - gfx_ts[0]) *
                    timestamp_period_ns * 1e-6f;
      has_valid_timings = true;
    }
    res.has_gfx_timestamps = false;
  }

  if (res.has_compute_timestamps &&
      completed_compute_timeline >= res.compute_timeline_value) {
    std::array<uint64_t, 2> comp_ts{};
    if (vkGetQueryPoolResults(device, timestamp_query_pool, base_query + 2, 2,
                              sizeof(comp_ts), comp_ts.data(), sizeof(uint64_t),
                              VK_QUERY_RESULT_64_BIT) == VK_SUCCESS &&
        comp_ts[1] >= comp_ts[0]) {
      last_compute_ms = static_cast<float>(comp_ts[1] - comp_ts[0]) *
                        timestamp_period_ns * 1e-6f;
    }
    res.has_compute_timestamps = false;
  }
}

bool Application::createSyncResources() {
  VkSemaphoreTypeCreateInfo semaphore_type_info{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = max_frames_in_flight};
  VkSemaphoreCreateInfo semaphore_info{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &semaphore_type_info};
  if (vkCreateSemaphore(device, &semaphore_info, nullptr,
                        &timeline_semaphore) != VK_SUCCESS) {
    showError("Impossivel criar semaforo timeline.");
    return false;
  }

  VkSemaphoreTypeCreateInfo compute_sem_type{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 0};
  VkSemaphoreCreateInfo compute_sem_info{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
      .pNext = &compute_sem_type};
  if (vkCreateSemaphore(device, &compute_sem_info, nullptr,
                        &compute_timeline) != VK_SUCCESS) {
    showError("Impossivel criar semaforo compute timeline.");
    return false;
  }

  for (FrameResources &res : frame_resources) {
    VkSemaphoreCreateInfo sem_info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    if (vkCreateSemaphore(device, &sem_info, nullptr,
                          &res.image_acquired_semaphore) != VK_SUCCESS) {
      showError("Falha ao criar semaforo com aquisicao de imagem por frames.");
      return false;
    }
  }

  return true;
}

bool Application::createCommandBuffers() {
  for (FrameResources &res : frame_resources) {
    VkCommandPoolCreateInfo pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = gfx_queue_fam_idx};
    if (vkCreateCommandPool(device, &pool_info, nullptr, &res.command_pool) !=
        VK_SUCCESS) {
      showError("Nao foi possivel criar a pool de command buffer");
      return false;
    }

    VkCommandBufferAllocateInfo cmd_allocate_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = res.command_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(device, &cmd_allocate_info,
                                 &res.command_buffer) != VK_SUCCESS) {
      showError("Nao foi possivel alocar command buffers.");
      return false;
    }

    VkCommandPoolCreateInfo comp_pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = compute_queue_fam_idx};
    if (vkCreateCommandPool(device, &comp_pool_info, nullptr,
                            &res.compute_cmd_pool) != VK_SUCCESS) {
      showError("Nao foi possivel criar a pool de compute command buffer.");
      return false;
    }

    VkCommandBufferAllocateInfo comp_cmd_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = res.compute_cmd_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(device, &comp_cmd_info,
                                 &res.compute_cmd_buffer) != VK_SUCCESS) {
      showError("Nao foi possivel alocar compute command buffers.");
      return false;
    }
  }

  return true;
}

uint32_t Application::loadMeshes(const NkMeshUploadDesc *descs, uint32_t count,
                                 NkMeshHandle *out_handles) {
  std::vector<uint32_t> v_offsets(count, 0);
  std::vector<uint32_t> i_offsets(count, 0);
  std::vector<uint32_t> v_bytes(count, 0);
  std::vector<uint32_t> i_bytes(count, 0);

  uint32_t valid_count{0};
  for (uint32_t i{0}; i < count; ++i) {
    out_handles[i] = NK_INVALID_MESH_HANDLE;
    if (!descs[i].vertices || descs[i].vertex_count == 0 ||
        !descs[i].indices || descs[i].index_count == 0) {
      return valid_count;
    }

    v_bytes[i] =
        descs[i].vertex_count * static_cast<uint32_t>(sizeof(NkVertex));
    i_bytes[i] =
        descs[i].index_count * static_cast<uint32_t>(sizeof(uint32_t));
    if (!mega_buffer_.allocate_mesh(v_bytes[i], i_bytes[i], v_offsets[i],
                                    i_offsets[i])) {
      for (uint32_t k{0}; k < i; ++k) {
        mega_buffer_.free_mesh(v_offsets[k], v_bytes[k], i_offsets[k],
                               i_bytes[k]);
      }
      return 0;
    }
    ++valid_count;
  }

  uint64_t upload_timeline{0};
  if (!transfer_staging_.upload_batch(descs, count, v_offsets.data(),
                                      i_offsets.data(), mega_buffer_,
                                      upload_timeline)) {
    for (uint32_t i{0}; i < count; ++i) {
      mega_buffer_.free_mesh(v_offsets[i], v_bytes[i], i_offsets[i],
                             i_bytes[i]);
    }
    return 0;
  }
  latest_upload_timeline = std::max(latest_upload_timeline, upload_timeline);

  for (uint32_t i{0}; i < count; ++i) {
    // Compute local bounding sphere once on upload for GPU-driven culling.
    float min_p[3]{descs[i].vertices[0].position[0],
                   descs[i].vertices[0].position[1],
                   descs[i].vertices[0].position[2]};
    float max_p[3]{min_p[0], min_p[1], min_p[2]};
    for (uint32_t v{1}; v < descs[i].vertex_count; ++v) {
      for (int c{0}; c < 3; ++c) {
        min_p[c] = std::min(min_p[c], descs[i].vertices[v].position[c]);
        max_p[c] = std::max(max_p[c], descs[i].vertices[v].position[c]);
      }
    }
    const MeshBounds bounds{
        .center = {(min_p[0] + max_p[0]) * 0.5f,
                   (min_p[1] + max_p[1]) * 0.5f,
                   (min_p[2] + max_p[2]) * 0.5f},
        .radius = 0.0f};
    float max_dist_sq{0.0f};
    for (uint32_t v{0}; v < descs[i].vertex_count; ++v) {
      const float dx = descs[i].vertices[v].position[0] - bounds.center[0];
      const float dy = descs[i].vertices[v].position[1] - bounds.center[1];
      const float dz = descs[i].vertices[v].position[2] - bounds.center[2];
      max_dist_sq = std::max(max_dist_sq, dx * dx + dy * dy + dz * dz);
    }
    MeshBounds final_bounds = bounds;
    final_bounds.radius = std::sqrt(max_dist_sq);

    const uint32_t vertex_offset =
        v_offsets[i] / static_cast<uint32_t>(sizeof(NkVertex));
    const uint32_t first_index =
        i_offsets[i] / static_cast<uint32_t>(sizeof(uint32_t));

    const MeshDrawMeta hot{
        .vertex_address = mega_buffer_.vertex_bda() + v_offsets[i],
        .index_address = mega_buffer_.index_bda() + i_offsets[i],
        .vertex_offset = vertex_offset,
        .first_index = first_index,
        .index_count = descs[i].index_count,
        .vertex_count = descs[i].vertex_count};
    const MeshColdMeta cold{
        .vertex_byte_offset = v_offsets[i],
        .vertex_byte_size = v_bytes[i],
        .index_byte_offset = i_offsets[i],
        .index_byte_size = i_bytes[i],
        .upload_timeline_value = upload_timeline};
    out_handles[i] = mesh_slot_map_.allocate(hot, final_bounds, cold);

    const uint32_t slot_idx = MeshSlotMap::extract_index(out_handles[i]);
    const GpuMeshRecord gpu_rec{
        .bound_center = {final_bounds.center[0], final_bounds.center[1],
                         final_bounds.center[2]},
        .bound_radius = final_bounds.radius,
        .vertex_offset = vertex_offset,
        .first_index = first_index,
        .index_count = descs[i].index_count,
        ._pad = 0};
    mesh_meta_table_.write_record(vma_allocator, slot_idx, gpu_rec);
  }

  return count;
}

void Application::releaseMeshes(const NkMeshHandle *handles, uint32_t count) {
  const uint64_t retire_timeline = next_signal_value;
  for (uint32_t i{0}; i < count; ++i) {
    PendingMeshRetirement ret{};
    if (!mesh_slot_map_.retire(handles[i], ret)) {
      continue;
    }
    if (deletion_ring_.full()) {
      uint64_t completed{0};
      vkGetSemaphoreCounterValue(device, timeline_semaphore, &completed);
      flushDeletions(completed);
      if (deletion_ring_.full()) {
        vkDeviceWaitIdle(device);
        flushDeletions(UINT64_MAX);
      }
    }
    deletion_ring_.push(retire_timeline, ret);
  }
}

bool Application::beginFrame(NkFrameWriteArena &out_arena) {
  frame_begun = false;
  if (width == 0 || height == 0) {
    return false;
  }

  if (require_swapchain_in_recreate) {
    // Phase 3A: non-stalling swapchain retirement via DeletionRing (no vkDeviceWaitIdle).
    VkSwapchainKHR old_swapchain = swapchain;
    std::vector<VkImageView> old_views = std::move(swapchain_image_views);
    std::vector<VkSemaphore> old_sems = std::move(render_complete_semaphores);
    VkImage old_depth = depth_image;
    VkImageView old_depth_view = depth_image_view;
    VmaAllocation old_depth_alloc = depth_image_allocation;

    swapchain_image_views.clear();
    render_complete_semaphores.clear();
    depth_image = VK_NULL_HANDLE;
    depth_image_view = VK_NULL_HANDLE;
    depth_image_allocation = nullptr;

    if (!createSwapchain(width, height, old_swapchain)) {
      swapchain = old_swapchain;
      swapchain_image_views = std::move(old_views);
      render_complete_semaphores = std::move(old_sems);
      depth_image = old_depth;
      depth_image_view = old_depth_view;
      depth_image_allocation = old_depth_alloc;
      return false;
    }

    // Retire old transient depth + swapchain resources using last submitted timeline.
    if (old_depth_view || old_depth) {
      if (image_deletion_ring_.full()) {
        uint64_t completed{0};
        vkGetSemaphoreCounterValue(device, timeline_semaphore, &completed);
        flushDeletions(completed);
        if (image_deletion_ring_.full()) {
          vkDeviceWaitIdle(device);
          flushDeletions(UINT64_MAX);
        }
      }
      image_deletion_ring_.push(
          last_submitted_timeline,
          PendingImageRetirement{.image = old_depth,
                                 .view = old_depth_view,
                                 .allocation = old_depth_alloc});
    }

    if (old_swapchain &&
        old_views.size() <= PendingSwapchainRetirement::max_images &&
        old_sems.size() == old_views.size()) {
      PendingSwapchainRetirement sc_ret{};
      sc_ret.swapchain = old_swapchain;
      sc_ret.count = static_cast<uint32_t>(old_views.size());
      for (uint32_t i{0}; i < sc_ret.count; ++i) {
        sc_ret.views[i] = old_views[i];
        sc_ret.semaphores[i] = old_sems[i];
      }
      if (swapchain_deletion_ring_.full()) {
        uint64_t completed{0};
        vkGetSemaphoreCounterValue(device, timeline_semaphore, &completed);
        flushDeletions(completed);
        if (swapchain_deletion_ring_.full()) {
          vkDeviceWaitIdle(device);
          flushDeletions(UINT64_MAX);
        }
      }
      swapchain_deletion_ring_.push(last_submitted_timeline, sc_ret);
    } else if (old_swapchain) {
      vkDeviceWaitIdle(device);
      for (VkImageView v : old_views) {
        vkDestroyImageView(device, v, nullptr);
      }
      for (VkSemaphore s : old_sems) {
        vkDestroySemaphore(device, s, nullptr);
      }
      vkDestroySwapchainKHR(device, old_swapchain, nullptr);
    }

    require_swapchain_in_recreate = false;
  }

  const uint32_t frame_resource_index =
      static_cast<uint32_t>(frame_index % max_frames_in_flight);
  const uint64_t wait_value = next_signal_value - max_frames_in_flight;

  VkSemaphoreWaitInfo wait_info{.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                .semaphoreCount = 1,
                                .pSemaphores = &timeline_semaphore,
                                .pValues = &wait_value};
  vkWaitSemaphores(device, &wait_info, UINT64_MAX);

  uint64_t completed_timeline{0};
  vkGetSemaphoreCounterValue(device, timeline_semaphore, &completed_timeline);
  flushDeletions(completed_timeline);

  uint64_t completed_compute{0};
  if (compute_timeline) {
    vkGetSemaphoreCounterValue(device, compute_timeline, &completed_compute);
  }
  readCompletedTimings(frame_resource_index, completed_compute);

  FrameResources &res = frame_resources[frame_resource_index];
  out_arena = NkFrameWriteArena{
      .instances = res.instance_arena.mapped_ptr,
      .max_instances = res.instance_arena.max_instances,
      ._pad = 0};
  frame_begun = true;
  return true;
}

void Application::setFrameConstants(const NkFrameConstants &constants) {
  const uint32_t frame_resource_index =
      static_cast<uint32_t>(frame_index % max_frames_in_flight);
  frame_resources[frame_resource_index].constants_arena.write(vma_allocator,
                                                              constants);
}

bool Application::getGpuTimings(float &out_gfx_ms,
                                float &out_compute_ms) const {
  if (!has_valid_timings) {
    return false;
  }
  out_gfx_ms = last_gfx_ms;
  out_compute_ms = last_compute_ms;
  return true;
}

void Application::submitFrame(const NkDrawBatch *batches,
                              uint32_t batch_count) {
  if (!frame_begun) {
    return;
  }
  frame_begun = false;

  const uint32_t frame_resource_index =
      static_cast<uint32_t>(frame_index % max_frames_in_flight);
  const uint64_t signal_value = next_signal_value;
  FrameResources &res = frame_resources[frame_resource_index];

  if (batch_count > 0 && batches) {
    res.instance_arena.flush(vma_allocator, res.instance_arena.max_instances);
  }

  VkSemaphore image_acquire_semaphore = res.image_acquired_semaphore;

  uint32_t image_index = 0;
  VkResult acquire_result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                                  image_acquire_semaphore,
                                                  VK_NULL_HANDLE, &image_index);
  if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
    require_swapchain_in_recreate = true;
    return;
  } else if (acquire_result == VK_SUBOPTIMAL_KHR) {
    require_swapchain_in_recreate = true;
  } else if (acquire_result != VK_SUCCESS) {
    return;
  }

  ++frame_index;
  ++next_signal_value;

  vkResetCommandPool(device, res.command_pool, 0);

  VkCommandBufferBeginInfo cmd_begin_info{
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  vkBeginCommandBuffer(res.command_buffer, &cmd_begin_info);

  std::array<VkImageMemoryBarrier2, 2> layout_barriers{
      VkImageMemoryBarrier2{
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
          .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
          .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .image = swapchain_images[image_index],
          .subresourceRange{
              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = 1}},
      VkImageMemoryBarrier2{
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
          .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
          .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
          .image = depth_image,
          .subresourceRange{
              .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = 1}}};
  VkDependencyInfo dependency_info{
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = static_cast<uint32_t>(layout_barriers.size()),
      .pImageMemoryBarriers = layout_barriers.data()};
  vkCmdPipelineBarrier2(res.command_buffer, &dependency_info);

  VkRenderingAttachmentInfo color_attachment_info{
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = swapchain_image_views[image_index],
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue{.color{{0.01f, 0.01f, 0.01f, 1}}}};
  VkRenderingAttachmentInfo depth_attachment_info{
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = depth_image_view,
      .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .clearValue = {.depthStencil{1.0f, 0}}};
  VkRenderingInfo rendering_info{
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = {.offset{.x = 0, .y = 0},
                     .extent{.width = swapchain_width,
                             .height = swapchain_height}},
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_attachment_info,
      .pDepthAttachment = &depth_attachment_info};

  uint64_t max_upload_timeline{0};

  vkCmdBeginRendering(res.command_buffer, &rendering_info);
  {
    VkViewport viewport{.x = 0,
                        .y = 0,
                        .width = static_cast<float>(swapchain_width),
                        .height = static_cast<float>(swapchain_height)};
    vkCmdSetViewport(res.command_buffer, 0, 1, &viewport);

    VkRect2D scissor{
        .offset{.x = 0, .y = 0},
        .extent{.width = swapchain_width, .height = swapchain_height}};
    vkCmdSetScissor(res.command_buffer, 0, 1, &scissor);

    if (batch_count > 0 && batches) {
      vkCmdBindPipeline(res.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        pipeline);

      const NkPushConstants push_constants{
          .instance_bda = res.instance_arena.bda,
          .frame_constants_bda = res.constants_arena.bda};
      vkCmdPushConstants(res.command_buffer, pipeline_layout,
                         VK_SHADER_STAGE_VERTEX_BIT, 0,
                         sizeof(NkPushConstants), &push_constants);

      const VkBuffer mega_vb = mega_buffer_.vertex_buffer();
      constexpr VkDeviceSize vb_offset{0};
      vkCmdBindVertexBuffers(res.command_buffer, 0, 1, &mega_vb, &vb_offset);
      vkCmdBindIndexBuffer(res.command_buffer, mega_buffer_.index_buffer(), 0,
                           VK_INDEX_TYPE_UINT32);

      for (uint32_t i{0}; i < batch_count; ++i) {
        const NkDrawBatch &batch = batches[i];
        if (batch.instance_count == 0 ||
            batch.first_instance >= res.instance_arena.max_instances) {
          continue;
        }
        const MeshDrawMeta *meta = mesh_slot_map_.resolve_hot(batch.mesh_handle);
        if (!meta) {
          continue;
        }
        const uint32_t clamped_instances = std::min(
            batch.instance_count,
            res.instance_arena.max_instances - batch.first_instance);
        max_upload_timeline =
            std::max(max_upload_timeline,
                     mesh_slot_map_.upload_timeline(batch.mesh_handle));

        vkCmdDrawIndexed(res.command_buffer, meta->index_count,
                         clamped_instances, meta->first_index,
                         static_cast<int32_t>(meta->vertex_offset),
                         batch.first_instance);
      }
    }
  }
  vkCmdEndRendering(res.command_buffer);

  VkImageMemoryBarrier2 present_layout_barrier{
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
      .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_NONE,
      .dstAccessMask = 0,
      .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
      .image = swapchain_images[image_index],
      .subresourceRange{
          .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
          .baseMipLevel = 0,
          .levelCount = 1,
          .baseArrayLayer = 0,
          .layerCount = 1,
      }};
  VkDependencyInfo present_dependency_info{
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &present_layout_barrier};
  vkCmdPipelineBarrier2(res.command_buffer, &present_dependency_info);
  vkEndCommandBuffer(res.command_buffer);

  std::array<VkSemaphoreSubmitInfo, 2> wait_semaphores{
      VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = image_acquire_semaphore,
          .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT},
      VkSemaphoreSubmitInfo{}};
  uint32_t wait_count{1};
  if (max_upload_timeline > last_awaited_transfer_timeline) {
    wait_semaphores[1] = VkSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = transfer_staging_.timeline_semaphore(),
        .value = max_upload_timeline,
        .stageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
                     VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT};
    wait_count = 2;
    last_awaited_transfer_timeline = max_upload_timeline;
  }

  std::array<VkSemaphoreSubmitInfo, 2> present_signal{
      VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = render_complete_semaphores[image_index],
          .stageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT},
      VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = timeline_semaphore,
          .value = signal_value,
          .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}};
  VkCommandBufferSubmitInfo command_submit_info{
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
      .commandBuffer = res.command_buffer};
  VkSubmitInfo2 submit_info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .waitSemaphoreInfoCount = wait_count,
                            .pWaitSemaphoreInfos = wait_semaphores.data(),
                            .commandBufferInfoCount = 1,
                            .pCommandBufferInfos = &command_submit_info,
                            .signalSemaphoreInfoCount =
                                static_cast<uint32_t>(present_signal.size()),
                            .pSignalSemaphoreInfos = present_signal.data()};
  vkQueueSubmit2(gfx_queue, 1, &submit_info, VK_NULL_HANDLE);
  last_submitted_timeline = signal_value;

  VkPresentInfoKHR present_info{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                .waitSemaphoreCount = 1,
                                .pWaitSemaphores =
                                    &render_complete_semaphores[image_index],
                                .swapchainCount = 1,
                                .pSwapchains = &swapchain,
                                .pImageIndices = &image_index,
                                .pResults = nullptr};

  VkResult present_result = vkQueuePresentKHR(gfx_queue, &present_info);
  if (present_result == VK_ERROR_OUT_OF_DATE_KHR ||
      present_result == VK_SUBOPTIMAL_KHR) {
    require_swapchain_in_recreate = true;
  }
}

void Application::submitFrameIndirect(uint32_t instance_count) {
  if (!frame_begun) {
    return;
  }
  frame_begun = false;

  const uint32_t frame_resource_index =
      static_cast<uint32_t>(frame_index % max_frames_in_flight);
  const uint64_t signal_value = next_signal_value;
  FrameResources &res = frame_resources[frame_resource_index];
  const uint32_t clamped_count =
      std::min(instance_count, res.instance_arena.max_instances);

  if (clamped_count > 0) {
    res.instance_arena.flush(vma_allocator, clamped_count);
  }

  VkSemaphore image_acquire_semaphore = res.image_acquired_semaphore;
  uint32_t image_index = 0;
  VkResult acquire_result = vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                                  image_acquire_semaphore,
                                                  VK_NULL_HANDLE, &image_index);
  if (acquire_result == VK_ERROR_OUT_OF_DATE_KHR) {
    require_swapchain_in_recreate = true;
    return;
  } else if (acquire_result == VK_SUBOPTIMAL_KHR) {
    require_swapchain_in_recreate = true;
  } else if (acquire_result != VK_SUCCESS) {
    return;
  }

  ++frame_index;
  ++next_signal_value;

  const uint32_t base_query = frame_resource_index * timestamps_per_frame;
  uint64_t compute_signal_val{0};

  // --- Phase 3C/3D: Async Compute Culling Pass ---
  if (clamped_count > 0) {
    if (res.compute_timeline_value > 0) {
      VkSemaphoreWaitInfo cwait{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
          .semaphoreCount = 1,
          .pSemaphores = &compute_timeline,
          .pValues = &res.compute_timeline_value};
      vkWaitSemaphores(device, &cwait, UINT64_MAX);
    }

    vkResetCommandPool(device, res.compute_cmd_pool, 0);
    VkCommandBufferBeginInfo cbegin{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    vkBeginCommandBuffer(res.compute_cmd_buffer, &cbegin);

    if (timestamp_query_pool && compute_supports_timestamps) {
      vkCmdResetQueryPool(res.compute_cmd_buffer, timestamp_query_pool,
                          base_query + 2, 2);
      vkCmdWriteTimestamp2(res.compute_cmd_buffer,
                           VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                           timestamp_query_pool, base_query + 2);
    }

    vkCmdFillBuffer(res.compute_cmd_buffer, res.indirect_buffers.count_buffer,
                    0, sizeof(uint32_t), 0);

    VkBufferMemoryBarrier2 clear_to_cull{
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_CLEAR_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
        .dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT |
                         VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
        .buffer = res.indirect_buffers.count_buffer,
        .offset = 0,
        .size = sizeof(uint32_t)};
    VkDependencyInfo cdep{
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &clear_to_cull};
    vkCmdPipelineBarrier2(res.compute_cmd_buffer, &cdep);

    vkCmdBindPipeline(res.compute_cmd_buffer, VK_PIPELINE_BIND_POINT_COMPUTE,
                      cull_pipeline);
    vkCmdBindDescriptorSets(res.compute_cmd_buffer,
                            VK_PIPELINE_BIND_POINT_COMPUTE,
                            cull_pipeline_layout, 0, 1,
                            &res.cull_descriptor_set, 0, nullptr);

    const NkCullPushConstants cull_pc{
        .instance_bda = res.instance_arena.bda,
        .frame_constants_bda = res.constants_arena.bda,
        .mesh_meta_bda = mesh_meta_table_.bda,
        .instance_count = clamped_count,
        .max_commands = res.indirect_buffers.max_commands};
    vkCmdPushConstants(res.compute_cmd_buffer, cull_pipeline_layout,
                       VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cull_pc),
                       &cull_pc);

    const uint32_t group_count = (clamped_count + 63u) / 64u;
    vkCmdDispatch(res.compute_cmd_buffer, group_count, 1, 1);

    if (timestamp_query_pool && compute_supports_timestamps) {
      vkCmdWriteTimestamp2(res.compute_cmd_buffer,
                           VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                           timestamp_query_pool, base_query + 3);
      res.has_compute_timestamps = true;
    }

    vkEndCommandBuffer(res.compute_cmd_buffer);

    compute_signal_val = next_compute_signal_value++;
    res.compute_timeline_value = compute_signal_val;

    std::array<VkSemaphoreSubmitInfo, 1> c_waits{};
    uint32_t c_wait_count{0};
    if (latest_upload_timeline > last_awaited_transfer_timeline_compute) {
      c_waits[0] = VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = transfer_staging_.timeline_semaphore(),
          .value = latest_upload_timeline,
          .stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT};
      c_wait_count = 1;
      last_awaited_transfer_timeline_compute = latest_upload_timeline;
    }

    VkSemaphoreSubmitInfo c_signal{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = compute_timeline,
        .value = compute_signal_val,
        .stageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT};
    VkCommandBufferSubmitInfo c_cmd_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = res.compute_cmd_buffer};
    VkSubmitInfo2 c_submit{
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = c_wait_count,
        .pWaitSemaphoreInfos = c_wait_count > 0 ? c_waits.data() : nullptr,
        .commandBufferInfoCount = 1,
        .pCommandBufferInfos = &c_cmd_info,
        .signalSemaphoreInfoCount = 1,
        .pSignalSemaphoreInfos = &c_signal};
    vkQueueSubmit2(compute_queue, 1, &c_submit, VK_NULL_HANDLE);
  }

  // --- Graphics Pass: Dynamic Rendering + Multi-Draw Indirect ---
  vkResetCommandPool(device, res.command_pool, 0);
  VkCommandBufferBeginInfo cmd_begin_info{
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  vkBeginCommandBuffer(res.command_buffer, &cmd_begin_info);

  if (timestamp_query_pool && gfx_supports_timestamps) {
    vkCmdResetQueryPool(res.command_buffer, timestamp_query_pool, base_query,
                        2);
    vkCmdWriteTimestamp2(res.command_buffer,
                         VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
                         timestamp_query_pool, base_query);
  }

  std::array<VkImageMemoryBarrier2, 2> layout_barriers{
      VkImageMemoryBarrier2{
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
          .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
          .dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
          .image = swapchain_images[image_index],
          .subresourceRange{
              .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = 1}},
      VkImageMemoryBarrier2{
          .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT,
          .srcAccessMask = 0,
          .dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT |
                          VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
          .dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
          .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED,
          .newLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
          .image = depth_image,
          .subresourceRange{
              .aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT,
              .baseMipLevel = 0,
              .levelCount = 1,
              .baseArrayLayer = 0,
              .layerCount = 1}}};

  std::array<VkBufferMemoryBarrier2, 2> indirect_barriers{
      VkBufferMemoryBarrier2{
          .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
          .dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
          .buffer = res.indirect_buffers.commands_buffer,
          .offset = 0,
          .size = VK_WHOLE_SIZE},
      VkBufferMemoryBarrier2{
          .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
          .srcStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
          .srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
          .dstStageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT,
          .dstAccessMask = VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT,
          .buffer = res.indirect_buffers.count_buffer,
          .offset = 0,
          .size = sizeof(uint32_t)}};

  VkDependencyInfo dependency_info{
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .bufferMemoryBarrierCount =
          clamped_count > 0 ? static_cast<uint32_t>(indirect_barriers.size())
                            : 0u,
      .pBufferMemoryBarriers =
          clamped_count > 0 ? indirect_barriers.data() : nullptr,
      .imageMemoryBarrierCount = static_cast<uint32_t>(layout_barriers.size()),
      .pImageMemoryBarriers = layout_barriers.data()};
  vkCmdPipelineBarrier2(res.command_buffer, &dependency_info);

  VkRenderingAttachmentInfo color_attachment_info{
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = swapchain_image_views[image_index],
      .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
      .clearValue{.color{{0.01f, 0.01f, 0.01f, 1}}}};
  VkRenderingAttachmentInfo depth_attachment_info{
      .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
      .imageView = depth_image_view,
      .imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
      .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
      .storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
      .clearValue = {.depthStencil{1.0f, 0}}};
  VkRenderingInfo rendering_info{
      .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
      .renderArea = {.offset{.x = 0, .y = 0},
                     .extent{.width = swapchain_width,
                             .height = swapchain_height}},
      .layerCount = 1,
      .colorAttachmentCount = 1,
      .pColorAttachments = &color_attachment_info,
      .pDepthAttachment = &depth_attachment_info};

  vkCmdBeginRendering(res.command_buffer, &rendering_info);
  {
    VkViewport viewport{.x = 0,
                        .y = 0,
                        .width = static_cast<float>(swapchain_width),
                        .height = static_cast<float>(swapchain_height)};
    vkCmdSetViewport(res.command_buffer, 0, 1, &viewport);

    VkRect2D scissor{
        .offset{.x = 0, .y = 0},
        .extent{.width = swapchain_width, .height = swapchain_height}};
    vkCmdSetScissor(res.command_buffer, 0, 1, &scissor);

    if (clamped_count > 0) {
      vkCmdBindPipeline(res.command_buffer, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        pipeline);

      const NkPushConstants push_constants{
          .instance_bda = res.instance_arena.bda,
          .frame_constants_bda = res.constants_arena.bda};
      vkCmdPushConstants(res.command_buffer, pipeline_layout,
                         VK_SHADER_STAGE_VERTEX_BIT, 0,
                         sizeof(NkPushConstants), &push_constants);

      const VkBuffer mega_vb = mega_buffer_.vertex_buffer();
      constexpr VkDeviceSize vb_offset{0};
      vkCmdBindVertexBuffers(res.command_buffer, 0, 1, &mega_vb, &vb_offset);
      vkCmdBindIndexBuffer(res.command_buffer, mega_buffer_.index_buffer(), 0,
                           VK_INDEX_TYPE_UINT32);

      vkCmdDrawIndexedIndirectCount(
          res.command_buffer, res.indirect_buffers.commands_buffer, 0,
          res.indirect_buffers.count_buffer, 0,
          res.indirect_buffers.max_commands,
          sizeof(VkDrawIndexedIndirectCommand));
    }
  }
  vkCmdEndRendering(res.command_buffer);

  VkImageMemoryBarrier2 present_layout_barrier{
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
      .srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
      .dstStageMask = VK_PIPELINE_STAGE_2_NONE,
      .dstAccessMask = 0,
      .oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
      .image = swapchain_images[image_index],
      .subresourceRange{
          .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
          .baseMipLevel = 0,
          .levelCount = 1,
          .baseArrayLayer = 0,
          .layerCount = 1}};
  VkDependencyInfo present_dependency_info{
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &present_layout_barrier};
  vkCmdPipelineBarrier2(res.command_buffer, &present_dependency_info);

  if (timestamp_query_pool && gfx_supports_timestamps) {
    vkCmdWriteTimestamp2(res.command_buffer,
                         VK_PIPELINE_STAGE_2_BOTTOM_OF_PIPE_BIT,
                         timestamp_query_pool, base_query + 1);
    res.has_gfx_timestamps = true;
  }

  vkEndCommandBuffer(res.command_buffer);

  std::array<VkSemaphoreSubmitInfo, 3> wait_semaphores{
      VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = image_acquire_semaphore,
          .stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT},
      VkSemaphoreSubmitInfo{},
      VkSemaphoreSubmitInfo{}};
  uint32_t wait_count{1};
  if (compute_signal_val > 0) {
    wait_semaphores[wait_count++] = VkSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = compute_timeline,
        .value = compute_signal_val,
        .stageMask = VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT};
  }
  if (latest_upload_timeline > last_awaited_transfer_timeline) {
    wait_semaphores[wait_count++] = VkSemaphoreSubmitInfo{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = transfer_staging_.timeline_semaphore(),
        .value = latest_upload_timeline,
        .stageMask = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT |
                     VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT};
    last_awaited_transfer_timeline = latest_upload_timeline;
  }

  std::array<VkSemaphoreSubmitInfo, 2> present_signal{
      VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = render_complete_semaphores[image_index],
          .stageMask = VK_PIPELINE_STAGE_2_ALL_GRAPHICS_BIT},
      VkSemaphoreSubmitInfo{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
          .semaphore = timeline_semaphore,
          .value = signal_value,
          .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT}};
  VkCommandBufferSubmitInfo command_submit_info{
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
      .commandBuffer = res.command_buffer};
  VkSubmitInfo2 submit_info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .waitSemaphoreInfoCount = wait_count,
                            .pWaitSemaphoreInfos = wait_semaphores.data(),
                            .commandBufferInfoCount = 1,
                            .pCommandBufferInfos = &command_submit_info,
                            .signalSemaphoreInfoCount =
                                static_cast<uint32_t>(present_signal.size()),
                            .pSignalSemaphoreInfos = present_signal.data()};
  vkQueueSubmit2(gfx_queue, 1, &submit_info, VK_NULL_HANDLE);
  last_submitted_timeline = signal_value;

  VkPresentInfoKHR present_info{.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
                                .waitSemaphoreCount = 1,
                                .pWaitSemaphores =
                                    &render_complete_semaphores[image_index],
                                .swapchainCount = 1,
                                .pSwapchains = &swapchain,
                                .pImageIndices = &image_index,
                                .pResults = nullptr};

  VkResult present_result = vkQueuePresentKHR(gfx_queue, &present_info);
  if (present_result == VK_ERROR_OUT_OF_DATE_KHR ||
      present_result == VK_SUBOPTIMAL_KHR) {
    require_swapchain_in_recreate = true;
  }
}

void Application::render() {
  NkFrameWriteArena arena{};
  if (beginFrame(arena)) {
    submitFrame(nullptr, 0);
  }
}
