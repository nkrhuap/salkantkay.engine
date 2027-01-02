#include "gpu_memory.hpp"

#include <Volk/volk.h>
#include <vma/vk_mem_alloc.h>

#include <algorithm>
#include <cstring>

namespace {
constexpr uint32_t align_up(uint32_t value, uint32_t alignment) noexcept {
  return (value + alignment - 1u) & ~(alignment - 1u);
}
} // namespace

void FreeListAllocator::initialize(uint32_t total_size,
                                   size_t initial_block_capacity) {
  total_size_ = total_size;
  free_blocks_.reserve(initial_block_capacity);
  reset();
}

void FreeListAllocator::reset() {
  free_blocks_.clear();
  if (total_size_ > 0) {
    free_blocks_.push_back(Block{.offset = 0, .size = total_size_});
  }
}

bool FreeListAllocator::allocate(uint32_t size, uint32_t alignment,
                                 uint32_t &out_offset) {
  if (size == 0) {
    out_offset = 0;
    return true;
  }

  for (size_t i{0}; i < free_blocks_.size(); ++i) {
    const Block blk = free_blocks_[i];
    const uint32_t aligned_offset = align_up(blk.offset, alignment);
    const uint32_t padding = aligned_offset - blk.offset;
    if (blk.size < padding || blk.size - padding < size) {
      continue;
    }

    out_offset = aligned_offset;
    const uint32_t remaining_after = blk.size - padding - size;

    if (padding > 0 && remaining_after > 0) {
      free_blocks_[i].size = padding;
      free_blocks_.insert(free_blocks_.begin() + static_cast<ptrdiff_t>(i + 1),
                          Block{.offset = aligned_offset + size,
                                .size = remaining_after});
    } else if (padding > 0) {
      free_blocks_[i].size = padding;
    } else if (remaining_after > 0) {
      free_blocks_[i].offset = aligned_offset + size;
      free_blocks_[i].size = remaining_after;
    } else {
      free_blocks_.erase(free_blocks_.begin() + static_cast<ptrdiff_t>(i));
    }
    return true;
  }

  return false;
}

void FreeListAllocator::free(uint32_t offset, uint32_t size) {
  if (size == 0) {
    return;
  }

  auto it = std::lower_bound(
      free_blocks_.begin(), free_blocks_.end(), offset,
      [](const Block &b, uint32_t off) { return b.offset < off; });

  it = free_blocks_.insert(it, Block{.offset = offset, .size = size});

  // Coalesce with next block
  if (it + 1 != free_blocks_.end() &&
      it->offset + it->size == (it + 1)->offset) {
    it->size += (it + 1)->size;
    free_blocks_.erase(it + 1);
  }

  // Coalesce with previous block
  if (it != free_blocks_.begin()) {
    auto prev = it - 1;
    if (prev->offset + prev->size == it->offset) {
      prev->size += it->size;
      free_blocks_.erase(it);
    }
  }
}

void MeshSlotMap::reserve(size_t capacity) {
  hot_.reserve(capacity);
  bounds_.reserve(capacity);
  cold_.reserve(capacity);
  free_indices_.reserve(capacity);
}

NkMeshHandle MeshSlotMap::allocate(const MeshDrawMeta &hot,
                                   const MeshBounds &bounds,
                                   const MeshColdMeta &cold) {
  uint32_t idx{0};
  uint32_t gen{1};

  if (!free_indices_.empty()) {
    idx = free_indices_.back();
    free_indices_.pop_back();
    gen = cold_[idx].generation;
    hot_[idx] = hot;
    bounds_[idx] = bounds;
    cold_[idx] = cold;
    cold_[idx].generation = gen;
    cold_[idx].alive = true;
  } else {
    idx = static_cast<uint32_t>(hot_.size());
    hot_.push_back(hot);
    bounds_.push_back(bounds);
    cold_.push_back(cold);
    cold_[idx].generation = gen;
    cold_[idx].alive = true;
  }

  return make_handle(idx, gen);
}

const MeshDrawMeta *MeshSlotMap::resolve_hot(NkMeshHandle handle) const noexcept {
  if (handle == NK_INVALID_MESH_HANDLE) {
    return nullptr;
  }
  const uint32_t idx = extract_index(handle);
  const uint32_t gen = extract_generation(handle);
  if (idx >= cold_.size()) {
    return nullptr;
  }
  const MeshColdMeta &c = cold_[idx];
  if (!c.alive || c.generation != gen) {
    return nullptr;
  }
  return &hot_[idx];
}

const MeshBounds *MeshSlotMap::resolve_bounds(NkMeshHandle handle) const noexcept {
  if (handle == NK_INVALID_MESH_HANDLE) {
    return nullptr;
  }
  const uint32_t idx = extract_index(handle);
  const uint32_t gen = extract_generation(handle);
  if (idx >= cold_.size()) {
    return nullptr;
  }
  const MeshColdMeta &c = cold_[idx];
  if (!c.alive || c.generation != gen) {
    return nullptr;
  }
  return &bounds_[idx];
}

uint64_t MeshSlotMap::upload_timeline(NkMeshHandle handle) const noexcept {
  if (handle == NK_INVALID_MESH_HANDLE) {
    return 0;
  }
  const uint32_t idx = extract_index(handle);
  const uint32_t gen = extract_generation(handle);
  if (idx >= cold_.size()) {
    return 0;
  }
  const MeshColdMeta &c = cold_[idx];
  if (!c.alive || c.generation != gen) {
    return 0;
  }
  return c.upload_timeline_value;
}

bool MeshSlotMap::retire(NkMeshHandle handle,
                         PendingMeshRetirement &out_retirement) noexcept {
  if (handle == NK_INVALID_MESH_HANDLE) {
    return false;
  }
  const uint32_t idx = extract_index(handle);
  const uint32_t gen = extract_generation(handle);
  if (idx >= cold_.size()) {
    return false;
  }
  MeshColdMeta &c = cold_[idx];
  if (!c.alive || c.generation != gen) {
    return false;
  }

  c.alive = false;
  c.generation = (c.generation == UINT32_MAX) ? 1u : (c.generation + 1u);

  out_retirement = PendingMeshRetirement{
      .slot_index = idx,
      .first_vertex = c.first_vertex,
      .vertex_count = c.vertex_count,
      .index_byte_offset = c.index_byte_offset,
      .index_byte_size = c.index_byte_size,
  };
  return true;
}

void MeshSlotMap::recycle_slot(uint32_t index) {
  free_indices_.push_back(index);
}

bool MegaBuffer::initialize(VkDevice device, VmaAllocator allocator,
                            const uint32_t *queue_families,
                            uint32_t queue_family_count, uint32_t max_vertices,
                            uint32_t index_bytes) {
  allocator_ = allocator;

  const VkSharingMode sharing_mode =
      (queue_family_count > 1) ? VK_SHARING_MODE_CONCURRENT
                               : VK_SHARING_MODE_EXCLUSIVE;
  const uint32_t qf_count =
      (sharing_mode == VK_SHARING_MODE_CONCURRENT) ? queue_family_count : 0u;
  const uint32_t *qf_ptr =
      (sharing_mode == VK_SHARING_MODE_CONCURRENT) ? queue_families : nullptr;

  const VmaAllocationCreateInfo vma_dev_info{
      .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};

  const VkBufferCreateInfo pos_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = static_cast<VkDeviceSize>(max_vertices) * sizeof(NkVertexPos),
      .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = sharing_mode,
      .queueFamilyIndexCount = qf_count,
      .pQueueFamilyIndices = qf_ptr};
  if (vmaCreateBuffer(allocator_, &pos_info, &vma_dev_info, &pos_buffer_,
                      &pos_alloc_, nullptr) != VK_SUCCESS) {
    return false;
  }

  const VkBufferCreateInfo attr_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = static_cast<VkDeviceSize>(max_vertices) * sizeof(NkVertexAttr),
      .usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = sharing_mode,
      .queueFamilyIndexCount = qf_count,
      .pQueueFamilyIndices = qf_ptr};
  if (vmaCreateBuffer(allocator_, &attr_info, &vma_dev_info, &attr_buffer_,
                      &attr_alloc_, nullptr) != VK_SUCCESS) {
    shutdown();
    return false;
  }

  const VkBufferCreateInfo ib_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = index_bytes,
      .usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = sharing_mode,
      .queueFamilyIndexCount = qf_count,
      .pQueueFamilyIndices = qf_ptr};
  if (vmaCreateBuffer(allocator_, &ib_info, &vma_dev_info, &index_buffer_,
                      &index_alloc_, nullptr) != VK_SUCCESS) {
    shutdown();
    return false;
  }

  VkBufferDeviceAddressInfo pos_bda_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
      .buffer = pos_buffer_};
  pos_bda_ = vkGetBufferDeviceAddress(device, &pos_bda_info);

  VkBufferDeviceAddressInfo attr_bda_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
      .buffer = attr_buffer_};
  attr_bda_ = vkGetBufferDeviceAddress(device, &attr_bda_info);

  VkBufferDeviceAddressInfo ib_bda_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
      .buffer = index_buffer_};
  index_bda_ = vkGetBufferDeviceAddress(device, &ib_bda_info);

  vertex_suballoc_.initialize(max_vertices);
  index_suballoc_.initialize(index_bytes);
  return true;
}

void MegaBuffer::shutdown() {
  if (allocator_) {
    if (pos_buffer_) {
      vmaDestroyBuffer(allocator_, pos_buffer_, pos_alloc_);
      pos_buffer_ = VK_NULL_HANDLE;
      pos_alloc_ = nullptr;
    }
    if (attr_buffer_) {
      vmaDestroyBuffer(allocator_, attr_buffer_, attr_alloc_);
      attr_buffer_ = VK_NULL_HANDLE;
      attr_alloc_ = nullptr;
    }
    if (index_buffer_) {
      vmaDestroyBuffer(allocator_, index_buffer_, index_alloc_);
      index_buffer_ = VK_NULL_HANDLE;
      index_alloc_ = nullptr;
    }
  }
  pos_bda_ = 0;
  attr_bda_ = 0;
  index_bda_ = 0;
}

bool MegaBuffer::allocate_mesh(uint32_t vertex_count, uint32_t index_bytes,
                               uint32_t &out_first_vertex,
                               uint32_t &out_index_byte_offset) {
  // Align logical vertex slot to 4 vertices (48 B pos / 128 B attr) so both SoA
  // streams share an identical vertexOffset and stay friendly to L1/fetch lines.
  if (!vertex_suballoc_.allocate(vertex_count, 4u, out_first_vertex)) {
    return false;
  }
  if (!index_suballoc_.allocate(index_bytes, sizeof(uint32_t),
                                out_index_byte_offset)) {
    vertex_suballoc_.free(out_first_vertex, vertex_count);
    return false;
  }
  return true;
}

void MegaBuffer::free_mesh(uint32_t first_vertex, uint32_t vertex_count,
                           uint32_t index_byte_offset, uint32_t index_bytes) {
  vertex_suballoc_.free(first_vertex, vertex_count);
  index_suballoc_.free(index_byte_offset, index_bytes);
}

bool RingStagingTransfer::initialize(VkDevice device, VmaAllocator allocator,
                                     uint32_t transfer_queue_family,
                                     VkQueue transfer_queue,
                                     uint32_t staging_bytes) {
  device_ = device;
  allocator_ = allocator;
  transfer_queue_ = transfer_queue;
  capacity_ = staging_bytes;

  VkSemaphoreTypeCreateInfo sem_type{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
      .initialValue = 0};
  VkSemaphoreCreateInfo sem_info{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &sem_type};
  if (vkCreateSemaphore(device_, &sem_info, nullptr, &transfer_timeline_) !=
      VK_SUCCESS) {
    return false;
  }

  const VkBufferCreateInfo staging_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = staging_bytes,
      .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
  const VmaAllocationCreateInfo staging_alloc_info{
      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
               VMA_ALLOCATION_CREATE_MAPPED_BIT,
      .usage = VMA_MEMORY_USAGE_AUTO};
  VmaAllocationInfo out_info{};
  if (vmaCreateBuffer(allocator_, &staging_info, &staging_alloc_info,
                      &staging_buffer_, &staging_alloc_,
                      &out_info) != VK_SUCCESS) {
    shutdown();
    return false;
  }
  mapped_ptr_ = static_cast<uint8_t *>(out_info.pMappedData);

  for (auto &slot : slots_) {
    VkCommandPoolCreateInfo pool_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .queueFamilyIndex = transfer_queue_family};
    if (vkCreateCommandPool(device_, &pool_info, nullptr, &slot.cmd_pool) !=
        VK_SUCCESS) {
      shutdown();
      return false;
    }

    VkCommandBufferAllocateInfo cmd_info{
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = slot.cmd_pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1};
    if (vkAllocateCommandBuffers(device_, &cmd_info, &slot.cmd_buffer) !=
        VK_SUCCESS) {
      shutdown();
      return false;
    }
  }

  return true;
}

void RingStagingTransfer::shutdown() {
  if (device_) {
    for (auto &slot : slots_) {
      if (slot.cmd_pool) {
        vkDestroyCommandPool(device_, slot.cmd_pool, nullptr);
        slot.cmd_pool = VK_NULL_HANDLE;
      }
      slot.cmd_buffer = VK_NULL_HANDLE;
    }
    if (transfer_timeline_) {
      vkDestroySemaphore(device_, transfer_timeline_, nullptr);
      transfer_timeline_ = VK_NULL_HANDLE;
    }
  }
  if (allocator_ && staging_buffer_) {
    vmaDestroyBuffer(allocator_, staging_buffer_, staging_alloc_);
    staging_buffer_ = VK_NULL_HANDLE;
    staging_alloc_ = nullptr;
    mapped_ptr_ = nullptr;
  }
}

void RingStagingTransfer::reclaim_completed() {
  uint64_t completed{0};
  vkGetSemaphoreCounterValue(device_, transfer_timeline_, &completed);
  while (reg_count_ > 0 &&
         in_flight_regions_[reg_head_].timeline_value <= completed) {
    const RingRegion &reg = in_flight_regions_[reg_head_];
    head_ = (reg.offset + reg.size) % capacity_;
    reg_head_ = (reg_head_ + 1) % in_flight_regions_.size();
    --reg_count_;
    if (reg_count_ == 0) {
      head_ = 0;
      tail_ = 0;
    }
  }
}

bool RingStagingTransfer::reserve_staging(uint32_t bytes, uint32_t alignment,
                                          uint32_t &out_offset) {
  if (bytes > capacity_) {
    return false;
  }

  if (reg_count_ == in_flight_regions_.size()) {
    const uint64_t wait_val = in_flight_regions_[reg_head_].timeline_value;
    VkSemaphoreWaitInfo wait_info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores = &transfer_timeline_,
        .pValues = &wait_val};
    vkWaitSemaphores(device_, &wait_info, UINT64_MAX);
    reclaim_completed();
  }

  for (int attempt = 0; attempt < 2; ++attempt) {
    reclaim_completed();

    const uint32_t aligned_tail = align_up(tail_, alignment);
    if (reg_count_ == 0) {
      head_ = 0;
      tail_ = bytes;
      out_offset = 0;
      return true;
    }

    if (tail_ >= head_) {
      if (aligned_tail + bytes <= capacity_) {
        out_offset = aligned_tail;
        tail_ = aligned_tail + bytes;
        return true;
      }
      if (bytes <= head_) {
        out_offset = 0;
        tail_ = bytes;
        return true;
      }
    } else {
      if (aligned_tail + bytes <= head_) {
        out_offset = aligned_tail;
        tail_ = aligned_tail + bytes;
        return true;
      }
    }

    // Ring is full: wait for the oldest in-flight transfer to retire.
    if (reg_count_ > 0) {
      const uint64_t wait_val = in_flight_regions_[reg_head_].timeline_value;
      VkSemaphoreWaitInfo wait_info{
          .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
          .semaphoreCount = 1,
          .pSemaphores = &transfer_timeline_,
          .pValues = &wait_val};
      vkWaitSemaphores(device_, &wait_info, UINT64_MAX);
    }
  }
  return false;
}

bool RingStagingTransfer::upload_batch_soa(const NkMeshSoaUploadDesc *descs,
                                           uint32_t count,
                                           const uint32_t *first_vertices,
                                           const uint32_t *i_dst_offsets,
                                           MegaBuffer &mega_buffer,
                                           uint64_t &out_timeline_value) {
  if (count == 0) {
    return true;
  }

  uint32_t total_staging_bytes{0};
  for (uint32_t i{0}; i < count; ++i) {
    const uint32_t pos_bytes =
        descs[i].vertex_count * static_cast<uint32_t>(sizeof(NkVertexPos));
    const uint32_t attr_bytes =
        descs[i].vertex_count * static_cast<uint32_t>(sizeof(NkVertexAttr));
    const uint32_t ib_bytes =
        descs[i].index_count * static_cast<uint32_t>(sizeof(uint32_t));
    total_staging_bytes = align_up(total_staging_bytes, 16u) + pos_bytes;
    total_staging_bytes = align_up(total_staging_bytes, 16u) + attr_bytes;
    total_staging_bytes = align_up(total_staging_bytes, 16u) + ib_bytes;
  }

  if (total_staging_bytes == 0) {
    return true;
  }

  uint32_t staging_base{0};
  if (!reserve_staging(total_staging_bytes, 16u, staging_base)) {
    return false;
  }

  UploadSlot &slot = slots_[next_slot_];
  next_slot_ = (next_slot_ + 1) % upload_slot_count;

  if (slot.timeline_value > 0) {
    VkSemaphoreWaitInfo wait_info{
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores = &transfer_timeline_,
        .pValues = &slot.timeline_value};
    vkWaitSemaphores(device_, &wait_info, UINT64_MAX);
  }

  vkResetCommandPool(device_, slot.cmd_pool, 0);
  VkCommandBufferBeginInfo begin_info{
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
      .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
  vkBeginCommandBuffer(slot.cmd_buffer, &begin_info);

  std::vector<VkBufferCopy2> pos_copies;
  std::vector<VkBufferCopy2> attr_copies;
  std::vector<VkBufferCopy2> ib_copies;
  pos_copies.reserve(count);
  attr_copies.reserve(count);
  ib_copies.reserve(count);

  uint32_t cursor{0};
  for (uint32_t i{0}; i < count; ++i) {
    const uint32_t pos_bytes =
        descs[i].vertex_count * static_cast<uint32_t>(sizeof(NkVertexPos));
    const uint32_t attr_bytes =
        descs[i].vertex_count * static_cast<uint32_t>(sizeof(NkVertexAttr));
    const uint32_t ib_bytes =
        descs[i].index_count * static_cast<uint32_t>(sizeof(uint32_t));

    if (pos_bytes > 0) {
      cursor = align_up(cursor, 16u);
      const uint32_t src_off = staging_base + cursor;
      std::memcpy(mapped_ptr_ + src_off, descs[i].positions, pos_bytes);
      pos_copies.push_back(VkBufferCopy2{
          .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
          .srcOffset = src_off,
          .dstOffset = static_cast<VkDeviceSize>(first_vertices[i]) *
                       sizeof(NkVertexPos),
          .size = pos_bytes});
      cursor += pos_bytes;
    }

    if (attr_bytes > 0) {
      cursor = align_up(cursor, 16u);
      const uint32_t src_off = staging_base + cursor;
      std::memcpy(mapped_ptr_ + src_off, descs[i].attributes, attr_bytes);
      attr_copies.push_back(VkBufferCopy2{
          .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
          .srcOffset = src_off,
          .dstOffset = static_cast<VkDeviceSize>(first_vertices[i]) *
                       sizeof(NkVertexAttr),
          .size = attr_bytes});
      cursor += attr_bytes;
    }

    if (ib_bytes > 0) {
      cursor = align_up(cursor, 16u);
      const uint32_t src_off = staging_base + cursor;
      std::memcpy(mapped_ptr_ + src_off, descs[i].indices, ib_bytes);
      ib_copies.push_back(VkBufferCopy2{
          .sType = VK_STRUCTURE_TYPE_BUFFER_COPY_2,
          .srcOffset = src_off,
          .dstOffset = i_dst_offsets[i],
          .size = ib_bytes});
      cursor += ib_bytes;
    }
  }

  vmaFlushAllocation(allocator_, staging_alloc_, 0, VK_WHOLE_SIZE);

  if (!pos_copies.empty()) {
    VkCopyBufferInfo2 copy_pos{
        .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
        .srcBuffer = staging_buffer_,
        .dstBuffer = mega_buffer.pos_buffer(),
        .regionCount = static_cast<uint32_t>(pos_copies.size()),
        .pRegions = pos_copies.data()};
    vkCmdCopyBuffer2(slot.cmd_buffer, &copy_pos);
  }

  if (!attr_copies.empty()) {
    VkCopyBufferInfo2 copy_attr{
        .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
        .srcBuffer = staging_buffer_,
        .dstBuffer = mega_buffer.attr_buffer(),
        .regionCount = static_cast<uint32_t>(attr_copies.size()),
        .pRegions = attr_copies.data()};
    vkCmdCopyBuffer2(slot.cmd_buffer, &copy_attr);
  }

  if (!ib_copies.empty()) {
    VkCopyBufferInfo2 copy_ib{
        .sType = VK_STRUCTURE_TYPE_COPY_BUFFER_INFO_2,
        .srcBuffer = staging_buffer_,
        .dstBuffer = mega_buffer.index_buffer(),
        .regionCount = static_cast<uint32_t>(ib_copies.size()),
        .pRegions = ib_copies.data()};
    vkCmdCopyBuffer2(slot.cmd_buffer, &copy_ib);
  }

  vkEndCommandBuffer(slot.cmd_buffer);

  const uint64_t signal_val = next_timeline_value_++;
  slot.timeline_value = signal_val;

  VkCommandBufferSubmitInfo cmd_submit{
      .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
      .commandBuffer = slot.cmd_buffer};
  VkSemaphoreSubmitInfo sig_submit{
      .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
      .semaphore = transfer_timeline_,
      .value = signal_val,
      .stageMask = VK_PIPELINE_STAGE_2_COPY_BIT};
  VkSubmitInfo2 submit_info{.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
                            .commandBufferInfoCount = 1,
                            .pCommandBufferInfos = &cmd_submit,
                            .signalSemaphoreInfoCount = 1,
                            .pSignalSemaphoreInfos = &sig_submit};
  if (vkQueueSubmit2(transfer_queue_, 1, &submit_info, VK_NULL_HANDLE) !=
      VK_SUCCESS) {
    return false;
  }

  if (reg_count_ < in_flight_regions_.size()) {
    in_flight_regions_[reg_tail_] = RingRegion{.offset = staging_base,
                                               .size = total_staging_bytes,
                                               .timeline_value = signal_val};
    reg_tail_ = (reg_tail_ + 1) % in_flight_regions_.size();
    ++reg_count_;
  }

  out_timeline_value = signal_val;
  return true;
}

bool FrameInstanceArena::initialize(VkDevice device, VmaAllocator allocator,
                                    uint32_t capacity_instances) {
  max_instances = capacity_instances;
  const VkDeviceSize byte_size =
      static_cast<VkDeviceSize>(capacity_instances) * sizeof(NkGpuInstance);

  const VkBufferCreateInfo buf_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = byte_size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE};

  // Automatically selects ReBAR (DEVICE_LOCAL | HOST_VISIBLE) when supported,
  // or Write-Combined HOST_VISIBLE staging otherwise.
  const VmaAllocationCreateInfo alloc_info{
      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
               VMA_ALLOCATION_CREATE_MAPPED_BIT,
      .usage = VMA_MEMORY_USAGE_AUTO};

  VmaAllocationInfo out_info{};
  if (vmaCreateBuffer(allocator, &buf_info, &alloc_info, &buffer, &allocation,
                      &out_info) != VK_SUCCESS) {
    return false;
  }

  mapped_ptr = static_cast<NkGpuInstance *>(out_info.pMappedData);
  VkBufferDeviceAddressInfo bda_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer};
  bda = vkGetBufferDeviceAddress(device, &bda_info);
  return true;
}

void FrameInstanceArena::shutdown(VmaAllocator allocator) {
  if (allocator && buffer) {
    vmaDestroyBuffer(allocator, buffer, allocation);
    buffer = VK_NULL_HANDLE;
    allocation = nullptr;
    mapped_ptr = nullptr;
    bda = 0;
  }
}

void FrameInstanceArena::flush(VmaAllocator allocator,
                               uint32_t instance_count) const {
  if (instance_count == 0 || !allocation) {
    return;
  }
  vmaFlushAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
}

bool FrameConstantsArena::initialize(VkDevice device, VmaAllocator allocator) {
  constexpr VkDeviceSize total_size =
      sizeof(NkFrameConstants) + sizeof(NkFrameAuxConstants);
  static_assert(total_size == 384);

  const VkBufferCreateInfo buf_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = total_size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE};

  const VmaAllocationCreateInfo alloc_info{
      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
               VMA_ALLOCATION_CREATE_MAPPED_BIT,
      .usage = VMA_MEMORY_USAGE_AUTO};

  VmaAllocationInfo out_info{};
  if (vmaCreateBuffer(allocator, &buf_info, &alloc_info, &buffer, &allocation,
                      &out_info) != VK_SUCCESS) {
    return false;
  }

  mapped_ptr = static_cast<uint8_t *>(out_info.pMappedData);
  VkBufferDeviceAddressInfo bda_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer};
  bda = vkGetBufferDeviceAddress(device, &bda_info);

  // Safe identity defaults so rendering never reads uninitialized memory.
  NkFrameConstants defaults{};
  defaults.view_proj[0] = 1.0f;
  defaults.view_proj[5] = 1.0f;
  defaults.view_proj[10] = 1.0f;
  defaults.view_proj[15] = 1.0f;
  defaults.prev_view_proj[0] = 1.0f;
  defaults.prev_view_proj[5] = 1.0f;
  defaults.prev_view_proj[10] = 1.0f;
  defaults.prev_view_proj[15] = 1.0f;
  defaults.camera_pos_exposure[3] = 1.0f;
  write(allocator, defaults);

  NkFrameAuxConstants aux_defaults{};
  write_aux(allocator, aux_defaults);
  return true;
}

void FrameConstantsArena::shutdown(VmaAllocator allocator) {
  if (allocator && buffer) {
    vmaDestroyBuffer(allocator, buffer, allocation);
    buffer = VK_NULL_HANDLE;
    allocation = nullptr;
    mapped_ptr = nullptr;
    bda = 0;
  }
}

void FrameConstantsArena::write(VmaAllocator allocator,
                                const NkFrameConstants &constants) const {
  if (!mapped_ptr) {
    return;
  }
  std::memcpy(mapped_ptr, &constants, sizeof(NkFrameConstants));
  vmaFlushAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
}

void FrameConstantsArena::write_aux(VmaAllocator allocator,
                                    const NkFrameAuxConstants &aux) const {
  if (!mapped_ptr) {
    return;
  }
  std::memcpy(mapped_ptr + sizeof(NkFrameConstants), &aux,
              sizeof(NkFrameAuxConstants));
  vmaFlushAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
}

bool MeshMetaTable::initialize(VkDevice device, VmaAllocator allocator,
                               uint32_t max_meshes) {
  capacity = max_meshes;
  const VkDeviceSize byte_size =
      static_cast<VkDeviceSize>(max_meshes) * sizeof(GpuMeshRecord);

  const VkBufferCreateInfo buf_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = byte_size,
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = VK_SHARING_MODE_EXCLUSIVE};

  const VmaAllocationCreateInfo alloc_info{
      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT |
               VMA_ALLOCATION_CREATE_MAPPED_BIT,
      .usage = VMA_MEMORY_USAGE_AUTO};

  VmaAllocationInfo out_info{};
  if (vmaCreateBuffer(allocator, &buf_info, &alloc_info, &buffer, &allocation,
                      &out_info) != VK_SUCCESS) {
    return false;
  }

  mapped_ptr = static_cast<GpuMeshRecord *>(out_info.pMappedData);
  VkBufferDeviceAddressInfo bda_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, .buffer = buffer};
  bda = vkGetBufferDeviceAddress(device, &bda_info);
  return true;
}

void MeshMetaTable::shutdown(VmaAllocator allocator) {
  if (allocator && buffer) {
    vmaDestroyBuffer(allocator, buffer, allocation);
    buffer = VK_NULL_HANDLE;
    allocation = nullptr;
    mapped_ptr = nullptr;
    bda = 0;
    capacity = 0;
  }
}

void MeshMetaTable::write_record(VmaAllocator allocator, uint32_t slot_index,
                                 const GpuMeshRecord &record) const {
  if (!mapped_ptr || slot_index >= capacity) {
    return;
  }
  std::memcpy(mapped_ptr + slot_index, &record, sizeof(GpuMeshRecord));
  vmaFlushAllocation(allocator, allocation, 0, VK_WHOLE_SIZE);
}

bool IndirectDrawBuffers::initialize(VkDevice device, VmaAllocator allocator,
                                     const uint32_t *queue_families,
                                     uint32_t queue_family_count,
                                     uint32_t max_cmds) {
  (void)device;
  max_commands = max_cmds;
  const VkSharingMode sharing_mode =
      (queue_family_count > 1) ? VK_SHARING_MODE_CONCURRENT
                               : VK_SHARING_MODE_EXCLUSIVE;

  const VkBufferCreateInfo cmd_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = static_cast<VkDeviceSize>(max_cmds) *
              sizeof(VkDrawIndexedIndirectCommand),
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = sharing_mode,
      .queueFamilyIndexCount =
          (sharing_mode == VK_SHARING_MODE_CONCURRENT) ? queue_family_count : 0u,
      .pQueueFamilyIndices =
          (sharing_mode == VK_SHARING_MODE_CONCURRENT) ? queue_families : nullptr};

  const VmaAllocationCreateInfo dev_alloc{
      .usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};

  if (vmaCreateBuffer(allocator, &cmd_info, &dev_alloc, &commands_buffer,
                      &commands_alloc, nullptr) != VK_SUCCESS) {
    return false;
  }

  const VkBufferCreateInfo count_info{
      .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
      .size = sizeof(uint32_t),
      .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
               VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
               VK_BUFFER_USAGE_TRANSFER_DST_BIT |
               VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
      .sharingMode = sharing_mode,
      .queueFamilyIndexCount =
          (sharing_mode == VK_SHARING_MODE_CONCURRENT) ? queue_family_count : 0u,
      .pQueueFamilyIndices =
          (sharing_mode == VK_SHARING_MODE_CONCURRENT) ? queue_families : nullptr};

  if (vmaCreateBuffer(allocator, &count_info, &dev_alloc, &count_buffer,
                      &count_alloc, nullptr) != VK_SUCCESS) {
    shutdown(allocator);
    return false;
  }

  return true;
}

void IndirectDrawBuffers::shutdown(VmaAllocator allocator) {
  if (allocator) {
    if (commands_buffer) {
      vmaDestroyBuffer(allocator, commands_buffer, commands_alloc);
      commands_buffer = VK_NULL_HANDLE;
      commands_alloc = nullptr;
    }
    if (count_buffer) {
      vmaDestroyBuffer(allocator, count_buffer, count_alloc);
      count_buffer = VK_NULL_HANDLE;
      count_alloc = nullptr;
    }
  }
  max_commands = 0;
}
