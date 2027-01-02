#pragma once

#define VK_NO_PROTOTYPES
#include <cstdint>
#include <vector>
#include <vulkan/vulkan.h>

struct VmaAllocator_T;
typedef struct VmaAllocator_T *VmaAllocator;
struct VmaAllocation_T;
typedef struct VmaAllocation_T *VmaAllocation;

struct GpuImageDesc {
  uint32_t width{1};
  uint32_t height{1};
  uint32_t mip_levels{1};
  uint32_t array_layers{1};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkImageUsageFlags usage{0};
  VkImageAspectFlags aspect_mask{VK_IMAGE_ASPECT_COLOR_BIT};
  bool dedicated{false};
  bool create_mip_views{false};
};

// Lightweight GPU image handle tracking layout and queue-family ownership
// for explicit Vulkan Synchronization2 transitions.
struct GpuImage {
  VkImage image{VK_NULL_HANDLE};
  VkImageView view{VK_NULL_HANDLE};
  std::vector<VkImageView> mip_views{};
  VmaAllocation allocation{nullptr};
  VkFormat format{VK_FORMAT_UNDEFINED};
  VkExtent3D extent{0, 0, 1};
  uint32_t mip_levels{1};
  uint32_t array_layers{1};
  VkImageAspectFlags aspect_mask{VK_IMAGE_ASPECT_COLOR_BIT};
  VkImageLayout current_layout{VK_IMAGE_LAYOUT_UNDEFINED};
  uint32_t owner_queue_family{VK_QUEUE_FAMILY_IGNORED};

  bool create2D(VkDevice device, VmaAllocator allocator,
                const GpuImageDesc &desc);
  void destroy(VkDevice device, VmaAllocator allocator);

  // Records a layout transition barrier and updates `current_layout`.
  void transition(VkCommandBuffer cmd, VkImageLayout new_layout,
                  VkPipelineStageFlags2 src_stage,
                  VkAccessFlags2 src_access,
                  VkPipelineStageFlags2 dst_stage,
                  VkAccessFlags2 dst_access,
                  uint32_t dst_queue_family = VK_QUEUE_FAMILY_IGNORED);
};

// Reusable immutable-style sampler set created once at engine initialization.
struct SamplerCache {
  VkSampler linear_clamp{VK_NULL_HANDLE};
  VkSampler linear_repeat{VK_NULL_HANDLE};
  VkSampler nearest_clamp{VK_NULL_HANDLE};
  VkSampler hiz_min_reduce{VK_NULL_HANDLE};
  bool has_min_reduce{false};

  bool initialize(VkDevice device, bool supports_filter_minmax);
  void shutdown(VkDevice device);
};

// Persistent bindless descriptor heap for world textures (`set = 0` or dedicated set).
// Uses UPDATE_AFTER_BIND + PARTIALLY_BOUND when supported so texture registration
// never stalls or rebuilds descriptor sets on the hot render path.
class BindlessTextureHeap {
  static constexpr uint32_t max_textures_{4096};

  VkDevice device_{VK_NULL_HANDLE};
  VkDescriptorSetLayout layout_{VK_NULL_HANDLE};
  VkDescriptorPool pool_{VK_NULL_HANDLE};
  VkDescriptorSet set_{VK_NULL_HANDLE};
  uint32_t next_slot_{0};
  bool supports_update_after_bind_{false};

public:
  bool initialize(VkDevice device, bool supports_descriptor_indexing,
                  bool supports_update_after_bind,
                  bool supports_partially_bound,
                  bool supports_runtime_array);
  void shutdown();

  // Registers a sampled image view and returns its bindless slot index (UINT32_MAX on failure).
  uint32_t register_texture(VkImageView view,
                            VkImageLayout layout =
                                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

  [[nodiscard]] VkDescriptorSetLayout layout() const noexcept { return layout_; }
  [[nodiscard]] VkDescriptorSet set() const noexcept { return set_; }
  [[nodiscard]] uint32_t capacity() const noexcept { return max_textures_; }
  [[nodiscard]] bool supports_update_after_bind() const noexcept {
    return supports_update_after_bind_;
  }
};
