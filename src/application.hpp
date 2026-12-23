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
  VkCommandPool compute_cmd_pool{nullptr};
  VkCommandBuffer compute_cmd_buffer{nullptr};
  VkSemaphore image_acquired_semaphore{nullptr};
  FrameInstanceArena instance_arena{};
  FrameConstantsArena constants_arena{};
  IndirectDrawBuffers indirect_buffers{};
  VkDescriptorSet cull_descriptor_set{VK_NULL_HANDLE};
  uint64_t compute_timeline_value{0};
  bool has_gfx_timestamps{false};
  bool has_compute_timestamps{false};
};

struct NkPushConstants {
  uint64_t instance_bda{0};
  uint64_t frame_constants_bda{0};
};
static_assert(sizeof(NkPushConstants) == 16);

struct NkCullPushConstants {
  uint64_t instance_bda{0};
  uint64_t frame_constants_bda{0};
  uint64_t mesh_meta_bda{0};
  uint32_t instance_count{0};
  uint32_t max_commands{0};
};
static_assert(sizeof(NkCullPushConstants) == 32);

struct Application {
private:
  constexpr static uint32_t vulkan_version{VK_API_VERSION_1_4};
  constexpr static uint32_t max_frames_in_flight{2};
  constexpr static uint32_t max_instances_per_frame{65536};
  constexpr static uint32_t max_meshes{1024};
  constexpr static uint32_t mega_vertex_bytes{64u * 1024u * 1024u};
  constexpr static uint32_t mega_index_bytes{32u * 1024u * 1024u};
  constexpr static uint32_t staging_ring_bytes{16u * 1024u * 1024u};
  constexpr static uint32_t timestamps_per_frame{4};
  constexpr static VkFormat swapchain_format{VK_FORMAT_B8G8R8A8_SRGB};
  constexpr static VkFormat depth_format{VK_FORMAT_D32_SFLOAT};

  void *window_handle{nullptr};
  void *display_handle{nullptr};
  uint32_t width{1280};
  uint32_t height{720};
  uint64_t frame_index{0};
  uint64_t next_signal_value{max_frames_in_flight + 1};
  uint64_t last_submitted_timeline{max_frames_in_flight};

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
  bool gfx_supports_timestamps{false};
  bool compute_supports_timestamps{false};
  float timestamp_period_ns{1.0f};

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

  //  Graphics & Compute Pipeline Related
  VkPipelineCache pipeline_cache{nullptr};
  VkPipelineLayout pipeline_layout{nullptr};
  VkPipeline pipeline{nullptr};
  VkPipeline pipeline_fade{nullptr};

  VkDescriptorSetLayout cull_descriptor_set_layout{VK_NULL_HANDLE};
  VkDescriptorPool cull_descriptor_pool{VK_NULL_HANDLE};
  VkPipelineLayout cull_pipeline_layout{VK_NULL_HANDLE};
  VkPipeline cull_pipeline{VK_NULL_HANDLE};

  // Shader Resources
  VkShaderModule vert_shader{nullptr};
  VkShaderModule frag_shader{nullptr};
  VkShaderModule fade_frag_shader{nullptr};
  VkShaderModule cull_shader{nullptr};

  //  Frame and synchronization resources
  VkSemaphore timeline_semaphore{nullptr};
  VkSemaphore compute_timeline{nullptr};
  uint64_t next_compute_signal_value{1};
  std::array<FrameResources, max_frames_in_flight> frame_resources;
  bool frame_begun{false};
  uint64_t latest_upload_timeline{0};
  uint64_t last_awaited_transfer_timeline{0};
  uint64_t last_awaited_transfer_timeline_compute{0};

  //  GPU Timestamp profiling
  VkQueryPool timestamp_query_pool{VK_NULL_HANDLE};
  float last_gfx_ms{0.0f};
  float last_compute_ms{0.0f};
  bool has_valid_timings{false};

  //  Phase 2 & 3 GPU memory & deferred lifecycle
  MegaBuffer mega_buffer_{};
  RingStagingTransfer transfer_staging_{};
  MeshSlotMap mesh_slot_map_{};
  MeshMetaTable mesh_meta_table_{};
  DeletionRing<PendingMeshRetirement, 4096> deletion_ring_{};
  DeletionRing<PendingImageRetirement, 64> image_deletion_ring_{};
  DeletionRing<PendingBufferRetirement, 64> buffer_deletion_ring_{};
  DeletionRing<PendingSwapchainRetirement, 16> swapchain_deletion_ring_{};

  void showError(const std::string &error_message) const;
  void flushDeletions(uint64_t completed_timeline);
  void retireCurrentSwapchainResources(uint64_t retire_timeline);
  bool createComputeCullingPipeline();
  bool createQueryPool();
  void readCompletedTimings(uint32_t frame_resource_index,
                            uint64_t completed_compute_timeline);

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
  void setFrameConstants(const NkFrameConstants &constants);
  void submitFrame(const NkDrawBatch *batches, uint32_t batch_count);
  void submitFrameIndirect(uint32_t instance_count);
  bool getGpuTimings(float &out_gfx_ms, float &out_compute_ms) const;
  void render();
  void shutdown();
};
