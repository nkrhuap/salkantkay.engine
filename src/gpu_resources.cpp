#include "gpu_resources.hpp"

#include <Volk/volk.h>
#include <vma/vk_mem_alloc.h>

#include <algorithm>
#include <array>

bool GpuImage::create2D(VkDevice device, VmaAllocator allocator,
                        const GpuImageDesc &desc) {
  destroy(device, allocator);

  format = desc.format;
  extent = VkExtent3D{
      .width = std::max(desc.width, 1u),
      .height = std::max(desc.height, 1u),
      .depth = 1u};
  mip_levels = std::max(desc.mip_levels, 1u);
  array_layers = std::max(desc.array_layers, 1u);
  aspect_mask = desc.aspect_mask;
  current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  owner_queue_family = VK_QUEUE_FAMILY_IGNORED;

  const VkImageCreateInfo img_info{
      .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
      .imageType = VK_IMAGE_TYPE_2D,
      .format = format,
      .extent = extent,
      .mipLevels = mip_levels,
      .arrayLayers = array_layers,
      .samples = VK_SAMPLE_COUNT_1_BIT,
      .tiling = VK_IMAGE_TILING_OPTIMAL,
      .usage = desc.usage,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
      .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};

  const VmaAllocationCreateInfo alloc_info{
      .flags = desc.dedicated ? VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT : 0u,
      .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};

  if (vmaCreateImage(allocator, &img_info, &alloc_info, &image, &allocation,
                     nullptr) != VK_SUCCESS) {
    return false;
  }

  const VkImageViewType view_type =
      (array_layers > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;

  const VkImageViewCreateInfo view_info{
      .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
      .image = image,
      .viewType = view_type,
      .format = format,
      .subresourceRange = {.aspectMask = aspect_mask,
                           .baseMipLevel = 0,
                           .levelCount = mip_levels,
                           .baseArrayLayer = 0,
                           .layerCount = array_layers}};

  if (vkCreateImageView(device, &view_info, nullptr, &view) != VK_SUCCESS) {
    destroy(device, allocator);
    return false;
  }

  if (desc.create_mip_views && mip_levels > 1) {
    mip_views.resize(mip_levels, VK_NULL_HANDLE);
    for (uint32_t mip{0}; mip < mip_levels; ++mip) {
      const VkImageViewCreateInfo mip_view_info{
          .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
          .image = image,
          .viewType = view_type,
          .format = format,
          .subresourceRange = {.aspectMask = aspect_mask,
                               .baseMipLevel = mip,
                               .levelCount = 1,
                               .baseArrayLayer = 0,
                               .layerCount = array_layers}};
      if (vkCreateImageView(device, &mip_view_info, nullptr, &mip_views[mip]) !=
          VK_SUCCESS) {
        destroy(device, allocator);
        return false;
      }
    }
  }

  return true;
}

void GpuImage::destroy(VkDevice device, VmaAllocator allocator) {
  if (device) {
    for (VkImageView mv : mip_views) {
      if (mv) {
        vkDestroyImageView(device, mv, nullptr);
      }
    }
    mip_views.clear();

    if (view) {
      vkDestroyImageView(device, view, nullptr);
      view = VK_NULL_HANDLE;
    }
  }
  if (allocator && image) {
    vmaDestroyImage(allocator, image, allocation);
    image = VK_NULL_HANDLE;
    allocation = nullptr;
  }
  current_layout = VK_IMAGE_LAYOUT_UNDEFINED;
  owner_queue_family = VK_QUEUE_FAMILY_IGNORED;
}

void GpuImage::transition(VkCommandBuffer cmd, VkImageLayout new_layout,
                          VkPipelineStageFlags2 src_stage,
                          VkAccessFlags2 src_access,
                          VkPipelineStageFlags2 dst_stage,
                          VkAccessFlags2 dst_access,
                          uint32_t dst_queue_family) {
  uint32_t src_qf = VK_QUEUE_FAMILY_IGNORED;
  uint32_t dst_qf = VK_QUEUE_FAMILY_IGNORED;
  if (dst_queue_family != VK_QUEUE_FAMILY_IGNORED &&
      owner_queue_family != VK_QUEUE_FAMILY_IGNORED &&
      owner_queue_family != dst_queue_family) {
    src_qf = owner_queue_family;
    dst_qf = dst_queue_family;
  }

  const VkImageMemoryBarrier2 barrier{
      .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
      .srcStageMask = src_stage,
      .srcAccessMask = src_access,
      .dstStageMask = dst_stage,
      .dstAccessMask = dst_access,
      .oldLayout = current_layout,
      .newLayout = new_layout,
      .srcQueueFamilyIndex = src_qf,
      .dstQueueFamilyIndex = dst_qf,
      .image = image,
      .subresourceRange = {.aspectMask = aspect_mask,
                           .baseMipLevel = 0,
                           .levelCount = mip_levels,
                           .baseArrayLayer = 0,
                           .layerCount = array_layers}};

  const VkDependencyInfo dep{
      .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
      .imageMemoryBarrierCount = 1,
      .pImageMemoryBarriers = &barrier};
  vkCmdPipelineBarrier2(cmd, &dep);

  current_layout = new_layout;
  if (dst_queue_family != VK_QUEUE_FAMILY_IGNORED) {
    owner_queue_family = dst_queue_family;
  }
}

bool SamplerCache::initialize(VkDevice device, bool supports_filter_minmax) {
  has_min_reduce = supports_filter_minmax;

  const VkSamplerCreateInfo linear_clamp_info{
      .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
      .magFilter = VK_FILTER_LINEAR,
      .minFilter = VK_FILTER_LINEAR,
      .mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR,
      .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
      .maxLod = VK_LOD_CLAMP_NONE};
  if (vkCreateSampler(device, &linear_clamp_info, nullptr, &linear_clamp) !=
      VK_SUCCESS) {
    shutdown(device);
    return false;
  }

  VkSamplerCreateInfo linear_repeat_info = linear_clamp_info;
  linear_repeat_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  linear_repeat_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  linear_repeat_info.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
  if (vkCreateSampler(device, &linear_repeat_info, nullptr, &linear_repeat) !=
      VK_SUCCESS) {
    shutdown(device);
    return false;
  }

  VkSamplerCreateInfo nearest_clamp_info = linear_clamp_info;
  nearest_clamp_info.magFilter = VK_FILTER_NEAREST;
  nearest_clamp_info.minFilter = VK_FILTER_NEAREST;
  nearest_clamp_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
  if (vkCreateSampler(device, &nearest_clamp_info, nullptr, &nearest_clamp) !=
      VK_SUCCESS) {
    shutdown(device);
    return false;
  }

  if (supports_filter_minmax) {
    // Reversed-Z conservative occlusion reduction uses MIN mode (farthest depth).
    VkSamplerReductionModeCreateInfo reduction_info{
        .sType = VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
        .reductionMode = VK_SAMPLER_REDUCTION_MODE_MIN};
    VkSamplerCreateInfo hiz_info = linear_clamp_info;
    hiz_info.pNext = &reduction_info;
    hiz_info.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    hiz_info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    hiz_info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(device, &hiz_info, nullptr, &hiz_min_reduce) !=
        VK_SUCCESS) {
      has_min_reduce = false;
      hiz_min_reduce = nearest_clamp;
    }
  } else {
    hiz_min_reduce = nearest_clamp;
  }

  return true;
}

void SamplerCache::shutdown(VkDevice device) {
  if (!device) {
    return;
  }
  if (has_min_reduce && hiz_min_reduce && hiz_min_reduce != nearest_clamp) {
    vkDestroySampler(device, hiz_min_reduce, nullptr);
  }
  hiz_min_reduce = VK_NULL_HANDLE;
  has_min_reduce = false;

  if (nearest_clamp) {
    vkDestroySampler(device, nearest_clamp, nullptr);
    nearest_clamp = VK_NULL_HANDLE;
  }
  if (linear_repeat) {
    vkDestroySampler(device, linear_repeat, nullptr);
    linear_repeat = VK_NULL_HANDLE;
  }
  if (linear_clamp) {
    vkDestroySampler(device, linear_clamp, nullptr);
    linear_clamp = VK_NULL_HANDLE;
  }
}

bool BindlessTextureHeap::initialize(VkDevice device,
                                     bool supports_descriptor_indexing,
                                     bool supports_update_after_bind,
                                     bool supports_partially_bound,
                                     bool supports_runtime_array) {
  device_ = device;
  supports_update_after_bind_ =
      supports_descriptor_indexing && supports_update_after_bind;
  (void)supports_runtime_array;

  VkDescriptorBindingFlags binding_flags = 0;
  VkDescriptorSetLayoutCreateFlags layout_flags = 0;
  VkDescriptorPoolCreateFlags pool_flags = 0;

  if (supports_descriptor_indexing) {
    if (supports_partially_bound) {
      binding_flags |= VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    }
    if (supports_update_after_bind) {
      binding_flags |= VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT;
      layout_flags |=
          VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
      pool_flags |= VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    }
  }

  const VkDescriptorSetLayoutBinding binding{
      .binding = 0,
      .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
      .descriptorCount = max_textures_,
      .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT};

  const VkDescriptorSetLayoutBindingFlagsCreateInfo flags_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO,
      .bindingCount = 1,
      .pBindingFlags = &binding_flags};

  const VkDescriptorSetLayoutCreateInfo dsl_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
      .pNext = supports_descriptor_indexing ? &flags_info : nullptr,
      .flags = layout_flags,
      .bindingCount = 1,
      .pBindings = &binding};

  if (vkCreateDescriptorSetLayout(device_, &dsl_info, nullptr, &layout_) !=
      VK_SUCCESS) {
    shutdown();
    return false;
  }

  const VkDescriptorPoolSize pool_size{
      .type = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
      .descriptorCount = max_textures_};

  const VkDescriptorPoolCreateInfo pool_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
      .flags = pool_flags,
      .maxSets = 1,
      .poolSizeCount = 1,
      .pPoolSizes = &pool_size};

  if (vkCreateDescriptorPool(device_, &pool_info, nullptr, &pool_) !=
      VK_SUCCESS) {
    shutdown();
    return false;
  }

  const VkDescriptorSetAllocateInfo alloc_info{
      .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
      .descriptorPool = pool_,
      .descriptorSetCount = 1,
      .pSetLayouts = &layout_};

  if (vkAllocateDescriptorSets(device_, &alloc_info, &set_) != VK_SUCCESS) {
    shutdown();
    return false;
  }

  next_slot_ = 0;
  return true;
}

void BindlessTextureHeap::shutdown() {
  if (device_) {
    if (pool_) {
      vkDestroyDescriptorPool(device_, pool_, nullptr);
      pool_ = VK_NULL_HANDLE;
    }
    if (layout_) {
      vkDestroyDescriptorSetLayout(device_, layout_, nullptr);
      layout_ = VK_NULL_HANDLE;
    }
  }
  set_ = VK_NULL_HANDLE;
  next_slot_ = 0;
}

uint32_t BindlessTextureHeap::register_texture(VkImageView view,
                                               VkImageLayout layout) {
  if (!set_ || !view || next_slot_ >= max_textures_) {
    return UINT32_MAX;
  }
  const uint32_t slot = next_slot_++;
  const VkDescriptorImageInfo img_info{
      .sampler = VK_NULL_HANDLE,
      .imageView = view,
      .imageLayout = layout};
  const VkWriteDescriptorSet write{
      .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
      .dstSet = set_,
      .dstBinding = 0,
      .dstArrayElement = slot,
      .descriptorCount = 1,
      .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
      .pImageInfo = &img_info};
  vkUpdateDescriptorSets(device_, 1, &write, 0, nullptr);
  return slot;
}
