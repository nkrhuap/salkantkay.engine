#pragma once

#define VK_NO_PROTOTYPES
#include "nkrhuap_api.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <vulkan/vulkan.h>

struct VmaAllocator_T;
typedef struct VmaAllocator_T *VmaAllocator;
struct VmaAllocation_T;
typedef struct VmaAllocation_T *VmaAllocation;

// Fixed-capacity ring buffer for deferred retirements (zero heap alloc, zero vtable).
template <typename T, size_t Capacity>
class DeletionRing {
  struct Entry {
    uint64_t retire_timeline{0};
    T payload{};
  };

  std::array<Entry, Capacity> entries_{};
  size_t head_{0};
  size_t tail_{0};
  size_t count_{0};

public:
  [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
  [[nodiscard]] bool full() const noexcept { return count_ == Capacity; }
  [[nodiscard]] size_t size() const noexcept { return count_; }

  bool push(uint64_t retire_timeline, const T &payload) noexcept {
    if (full()) {
      return false;
    }
    entries_[tail_] = Entry{.retire_timeline = retire_timeline, .payload = payload};
    tail_ = (tail_ + 1) % Capacity;
    ++count_;
    return true;
  }

  template <typename Fn>
  void flush(uint64_t completed_timeline, Fn &&fn) {
    while (count_ > 0 && entries_[head_].retire_timeline <= completed_timeline) {
      fn(entries_[head_].payload);
      head_ = (head_ + 1) % Capacity;
      --count_;
    }
  }
};

struct PendingMeshRetirement {
  uint32_t slot_index{0};
  uint32_t first_vertex{0};
  uint32_t vertex_count{0};
  uint32_t index_byte_offset{0};
  uint32_t index_byte_size{0};
};

// Transient resource retirement payloads for non-stalling resize
// (depth images, HDR targets, Hi-Z pyramids, 3D volumes, shadow cascades, LUTs, swapchains).
struct PendingImageRetirement {
  VkImage image{VK_NULL_HANDLE};
  VkImageView view{VK_NULL_HANDLE};
  VmaAllocation allocation{nullptr};
};

struct PendingBufferRetirement {
  VkBuffer buffer{VK_NULL_HANDLE};
  VmaAllocation allocation{nullptr};
};

struct PendingSwapchainRetirement {
  static constexpr uint32_t max_images{8};
  VkSwapchainKHR swapchain{VK_NULL_HANDLE};
  std::array<VkImageView, max_images> views{};
  std::array<VkSemaphore, max_images> semaphores{};
  uint32_t count{0};
};

// Coalescing free-list sub-allocator over a contiguous index or byte range.
class FreeListAllocator {
public:
  struct Block {
    uint32_t offset{0};
    uint32_t size{0};
  };

private:
  uint32_t total_size_{0};
  std::vector<Block> free_blocks_;

public:
  void initialize(uint32_t total_size, size_t initial_block_capacity = 1024);
  [[nodiscard]] bool allocate(uint32_t size, uint32_t alignment, uint32_t &out_offset);
  void free(uint32_t offset, uint32_t size);
  void reset();
};

// Hot draw metadata (32 bytes: 2 entries per 64-byte L1 cache line).
struct alignas(32) MeshDrawMeta {
  uint64_t pos_address{0};
  uint64_t index_address{0};
  uint32_t vertex_offset{0};
  uint32_t first_index{0};
  uint32_t index_count{0};
  uint32_t vertex_count{0};
};
static_assert(sizeof(MeshDrawMeta) == 32);

// Cold lifetime metadata (isolated from hot draw loop).
struct MeshColdMeta {
  uint32_t generation{1};
  uint32_t first_vertex{0};
  uint32_t vertex_count{0};
  uint32_t index_byte_offset{0};
  uint32_t index_byte_size{0};
  uint64_t upload_timeline_value{0};
  bool alive{false};
};

// Separate SoA culling bounds (16 bytes: 4 entries per 64-byte L1 cache line).
struct alignas(16) MeshBounds {
  float center[3]{0.0f, 0.0f, 0.0f};
  float radius{0.0f};
};
static_assert(sizeof(MeshBounds) == 16);

// Generational SoA SlotMap: packed u64 handle (upper 32-bit gen | lower 32-bit index).
class MeshSlotMap {
  std::vector<MeshDrawMeta> hot_;
  std::vector<MeshBounds> bounds_;
  std::vector<MeshColdMeta> cold_;
  std::vector<uint32_t> free_indices_;

public:
  void reserve(size_t capacity);

  [[nodiscard]] static constexpr uint32_t extract_index(NkMeshHandle h) noexcept {
    return static_cast<uint32_t>(h & 0xFFFFFFFFull);
  }
  [[nodiscard]] static constexpr uint32_t extract_generation(NkMeshHandle h) noexcept {
    return static_cast<uint32_t>(h >> 32);
  }
  [[nodiscard]] static constexpr NkMeshHandle make_handle(uint32_t index,
                                                          uint32_t generation) noexcept {
    return (static_cast<uint64_t>(generation) << 32) | static_cast<uint64_t>(index);
  }

  [[nodiscard]] NkMeshHandle allocate(const MeshDrawMeta &hot,
                                      const MeshBounds &bounds,
                                      const MeshColdMeta &cold);
  [[nodiscard]] const MeshDrawMeta *resolve_hot(NkMeshHandle handle) const noexcept;
  [[nodiscard]] const MeshBounds *resolve_bounds(NkMeshHandle handle) const noexcept;
  [[nodiscard]] uint64_t upload_timeline(NkMeshHandle handle) const noexcept;
  bool retire(NkMeshHandle handle, PendingMeshRetirement &out_retirement) noexcept;
  void recycle_slot(uint32_t index);
};

// Unified GPU-resident SoA vertex (pos 12 B + attr 32 B) and index Mega-Buffer with BDA.
// Both vertex streams share a single vertex-element FreeListAllocator so every mesh has
// a single identical vertexOffset for vkCmdDrawIndexed / vkCmdDrawIndexedIndirectCount.
class MegaBuffer {
  VmaAllocator allocator_{nullptr};

  VkBuffer pos_buffer_{VK_NULL_HANDLE};
  VmaAllocation pos_alloc_{nullptr};
  VkDeviceAddress pos_bda_{0};

  VkBuffer attr_buffer_{VK_NULL_HANDLE};
  VmaAllocation attr_alloc_{nullptr};
  VkDeviceAddress attr_bda_{0};

  VkBuffer index_buffer_{VK_NULL_HANDLE};
  VmaAllocation index_alloc_{nullptr};
  VkDeviceAddress index_bda_{0};

  FreeListAllocator vertex_suballoc_; // measured in vertex count (elements)
  FreeListAllocator index_suballoc_;  // measured in bytes

public:
  bool initialize(VkDevice device, VmaAllocator allocator,
                  const uint32_t *queue_families, uint32_t queue_family_count,
                  uint32_t max_vertices, uint32_t index_bytes);
  void shutdown();

  [[nodiscard]] bool allocate_mesh(uint32_t vertex_count, uint32_t index_bytes,
                                   uint32_t &out_first_vertex,
                                   uint32_t &out_index_byte_offset);
  void free_mesh(uint32_t first_vertex, uint32_t vertex_count,
                 uint32_t index_byte_offset, uint32_t index_bytes);

  [[nodiscard]] VkBuffer pos_buffer() const noexcept { return pos_buffer_; }
  [[nodiscard]] VkBuffer attr_buffer() const noexcept { return attr_buffer_; }
  [[nodiscard]] VkBuffer index_buffer() const noexcept { return index_buffer_; }
  [[nodiscard]] VkDeviceAddress pos_bda() const noexcept { return pos_bda_; }
  [[nodiscard]] VkDeviceAddress attr_bda() const noexcept { return attr_bda_; }
  [[nodiscard]] VkDeviceAddress index_bda() const noexcept { return index_bda_; }
};

// Asynchronous DMA staging ring for Transfer Queue uploads.
class RingStagingTransfer {
  static constexpr uint32_t upload_slot_count{4};

  struct UploadSlot {
    VkCommandPool cmd_pool{VK_NULL_HANDLE};
    VkCommandBuffer cmd_buffer{VK_NULL_HANDLE};
    uint64_t timeline_value{0};
  };

  VkDevice device_{VK_NULL_HANDLE};
  VmaAllocator allocator_{nullptr};
  VkQueue transfer_queue_{VK_NULL_HANDLE};
  VkSemaphore transfer_timeline_{VK_NULL_HANDLE};

  VkBuffer staging_buffer_{VK_NULL_HANDLE};
  VmaAllocation staging_alloc_{nullptr};
  uint8_t *mapped_ptr_{nullptr};
  uint32_t capacity_{0};
  uint32_t head_{0};
  uint32_t tail_{0};

  std::array<UploadSlot, upload_slot_count> slots_{};
  uint32_t next_slot_{0};
  uint64_t next_timeline_value_{1};

  struct RingRegion {
    uint32_t offset{0};
    uint32_t size{0};
    uint64_t timeline_value{0};
  };
  std::array<RingRegion, 1024> in_flight_regions_{};
  size_t reg_head_{0};
  size_t reg_tail_{0};
  size_t reg_count_{0};

  void reclaim_completed();
  bool reserve_staging(uint32_t bytes, uint32_t alignment, uint32_t &out_offset);

public:
  bool initialize(VkDevice device, VmaAllocator allocator,
                  uint32_t transfer_queue_family, VkQueue transfer_queue,
                  uint32_t staging_bytes);
  void shutdown();

  // Copies SoA pos + attr + index batches into mapped WC staging and submits on transfer_queue.
  [[nodiscard]] bool upload_batch_soa(const NkMeshSoaUploadDesc *descs,
                                      uint32_t count,
                                      const uint32_t *first_vertices,
                                      const uint32_t *i_dst_offsets,
                                      MegaBuffer &mega_buffer,
                                      uint64_t &out_timeline_value);

  [[nodiscard]] VkSemaphore timeline_semaphore() const noexcept { return transfer_timeline_; }
};

// Persistent mapped ReBAR/WC per-frame instance buffer for zero-copy Rust writes.
struct FrameInstanceArena {
  VkBuffer buffer{VK_NULL_HANDLE};
  VmaAllocation allocation{nullptr};
  NkGpuInstance *mapped_ptr{nullptr};
  VkDeviceAddress bda{0};
  uint32_t max_instances{0};

  bool initialize(VkDevice device, VmaAllocator allocator, uint32_t capacity_instances);
  void shutdown(VmaAllocator allocator);
  void flush(VmaAllocator allocator, uint32_t instance_count) const;
};

// Persistent mapped per-frame constants: NkFrameConstants (256 B at +0) followed
// contiguously by NkFrameAuxConstants (128 B at +256) = 384 B (6 L1 cache lines).
struct FrameConstantsArena {
  VkBuffer buffer{VK_NULL_HANDLE};
  VmaAllocation allocation{nullptr};
  uint8_t *mapped_ptr{nullptr};
  VkDeviceAddress bda{0};

  bool initialize(VkDevice device, VmaAllocator allocator);
  void shutdown(VmaAllocator allocator);
  void write(VmaAllocator allocator, const NkFrameConstants &constants) const;
  void write_aux(VmaAllocator allocator, const NkFrameAuxConstants &aux) const;
};

// GPU-resident table of GpuMeshRecord entries indexed by MeshSlotMap slot index.
struct MeshMetaTable {
  VkBuffer buffer{VK_NULL_HANDLE};
  VmaAllocation allocation{nullptr};
  GpuMeshRecord *mapped_ptr{nullptr};
  VkDeviceAddress bda{0};
  uint32_t capacity{0};

  bool initialize(VkDevice device, VmaAllocator allocator, uint32_t max_meshes);
  void shutdown(VmaAllocator allocator);
  void write_record(VmaAllocator allocator, uint32_t slot_index,
                    const GpuMeshRecord &record) const;
};

// Per-frame GPU indirect command + draw count buffers for vkCmdDrawIndexedIndirectCount.
struct IndirectDrawBuffers {
  VkBuffer commands_buffer{VK_NULL_HANDLE};
  VmaAllocation commands_alloc{nullptr};
  VkBuffer count_buffer{VK_NULL_HANDLE};
  VmaAllocation count_alloc{nullptr};
  uint32_t max_commands{0};

  bool initialize(VkDevice device, VmaAllocator allocator,
                  const uint32_t *queue_families, uint32_t queue_family_count,
                  uint32_t max_cmds);
  void shutdown(VmaAllocator allocator);
};
