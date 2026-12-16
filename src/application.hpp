#pragma once

#define VK_NO_PROTOTYPES
#ifdef _WIN32
#include <windows.h>
#endif
#include "gpu_memory.hpp"
#include "nkrhuap_api.hpp"
#include <array>
#include <cstdint>
#include <string>
#include <vector>
#include <vulkan/vulkan.h>

struct FrameResources {
  VkCommandPool command_pool{nullptr};
  VkCommandBuffer command_buffer{nullptr};
  VkSemaphore image_acquired_semaphore{nullptr};
  FrameInstanceArena instance_arena{};
};

struct NkPushConstants {
  uint64_t instance_bda{0};
  uint64_t reserved{0};
};
static_assert(sizeof(NkPushConstants) == 16);

struct Application {
private:
  constexpr static uint32_t vulkan_version{VK_API_VERSION_1_4};
  constexpr static uint32_t max_frames_in_flight{2};
  constexpr static uint32_t max_instances_per_frame{65536};
  constexpr static uint32_t mega_vertex_bytes{64u * 1024u * 1024u};
  constexpr static uint32_t mega_index_bytes{32u * 1024u * 1024u};
  constexpr static uint32_t staging_ring_bytes{16u * 1024u * 1024u};
  constexpr static VkFormat swapchain_format{VK_FORMAT_B8G8R8A8_SRGB};
  constexpr static VkFormat depth_format{VK_FORMAT_D32_SFLOAT};

  void *window_handle{nullptr};
  void *display_handle{nullptr};
  uint32_t width{1280};
  uint32_t height{720};
  uint64_t frame_index{0};
  uint64_t next_signal_value{max_frames_in_flight + 1};

  //  Vulkan Core
  VkInstance vulkan_instance{nullptr};
  VkPhysicalDevice physical_device{nullptr};
  VkDevice device{nullptr};
  VkSurfaceKHR surface{nullptr};
  VmaAllocator vma_allocator{nullptr};

  //  Queue Related
  uint32_t gfx_queue_fam_idx{UINT32_MAX};
  uint32_t compute_queue_fam_idx{UINT32_MAX};
  uint32_t transfer_queue_fam_idx{UINT32_MAX};
  VkQueue gfx_queue{nullptr};
  VkQueue compute_queue{nullptr};
  VkQueue transfer_queue{nullptr};

  //  Hardware Capabilities
  bool supports_rebar{false};
  bool supports_push_descriptor{false};
  bool supports_dynamic_rendering_local_read{false};

  //  Swapchain Related
  VkSwapchainKHR swapchain{nullptr};
  std::vector<VkImage> swapchain_images;
  std::vector<VkImageView> swapchain_image_views;
  std::vector<VkSemaphore> render_complete_semaphores;
  bool require_swapchain_in_recreate{false};
  uint32_t swapchain_width{0};
  uint32_t swapchain_height{0};

  VkImage depth_image{nullptr};
  VkImageView depth_image_view{nullptr};
  VmaAllocation depth_image_allocation{nullptr};

  //  Graphics Pipeline Related
  VkPipelineCache pipeline_cache{nullptr};
  VkPipelineLayout pipeline_layout{nullptr};
  VkPipeline pipeline{nullptr};

  // Shader Resources
  VkShaderModule vert_shader{nullptr};
  VkShaderModule frag_shader{nullptr};

  //  Frame and synchronization resources
  VkSemaphore timeline_semaphore{nullptr};
  std::array<FrameResources, max_frames_in_flight> frame_resources;
  bool frame_begun{false};
  uint64_t last_awaited_transfer_timeline{0};

  //  Phase 2 GPU memory & deferred lifecycle
  MegaBuffer mega_buffer_{};
  RingStagingTransfer transfer_staging_{};
  MeshSlotMap mesh_slot_map_{};
  DeletionRing<PendingMeshRetirement, 4096> deletion_ring_{};

  void showError(const std::string &error_message) const;
  void flushDeletions(uint64_t completed_timeline);

  bool initializeVulkan();
  bool createVulkanInstance();
  bool createSurface();
  VkPhysicalDevice findPhysicalDevice();
  bool findQueueFamilies();
  bool createDevice(VkPhysicalDevice physicalDevice);
  bool initializeVMA();
  bool createSwapchain(uint32_t width, uint32_t height,
                       VkSwapchainKHR old_swapchain = VK_NULL_HANDLE);
  void destroySwapchain(bool destroy_swapchain_handle = true);
  VkShaderModule createShaderModule(const std::string &fileName) const;
  bool createShaders();
  VkPipeline createGraphicsPipeline();
  bool createSyncResources();
  bool createCommandBuffers();

public:
  bool initialize(const EngineInitDesc &desc);
  void resize(uint32_t new_width, uint32_t new_height);
  uint32_t loadMeshes(const NkMeshUploadDesc *descs, uint32_t count,
                      NkMeshHandle *out_handles);
  void releaseMeshes(const NkMeshHandle *handles, uint32_t count);
  bool beginFrame(NkFrameWriteArena &out_arena);
  void submitFrame(const NkDrawBatch *batches, uint32_t batch_count);
  void render();
  void shutdown();
};
