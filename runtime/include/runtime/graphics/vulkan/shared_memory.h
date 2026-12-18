#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include <runtime/graphics/shared_memory.h>
#include <runtime/memory.h>
#include <runtime/ui/vulkan/upload_buffer_pool.h>

namespace runtime::graphics::vulkan {

class VulkanCommandProcessor;

class VulkanSharedMemory : public SharedMemory {
 public:
  VulkanSharedMemory(VulkanCommandProcessor& command_processor, memory::Memory& memory,
                     VkPipelineStageFlags guest_shader_pipeline_stages);
  ~VulkanSharedMemory() override;

  bool Initialize();
  void Shutdown(bool from_destructor = false);

  void CompletedSubmissionUpdated();
  void EndSubmission();

  enum class Usage {
    // Index buffer, vfetch, compute read, transfer source.
    kRead,
    // Index buffer, vfetch, memexport.
    kGuestDrawReadWrite,
    kComputeWrite,
    kTransferDestination,
  };
  // Inserts a pipeline barrier for the target usage, also ensuring consecutive
  // read-write accesses are ordered with each other.
  void Use(Usage usage, std::pair<uint32_t, uint32_t> written_range = {});

  VkBuffer buffer() const { return buffer_; }

 protected:
  bool AllocateSparseHostGpuMemoryRange(uint32_t offset_allocations,
                                        uint32_t length_allocations) override;

  bool UploadRanges(const std::vector<std::pair<uint32_t, uint32_t>>& upload_page_ranges) override;
  void OnRangesRequested(const std::pair<uint32_t, uint32_t>* ranges, size_t count) override;

 private:
  // Pages requested since the current render pass began: an upload may be
  // moved before the render pass only if none of its pages was, so that no
  // draw already recorded in the pass sees the new data.
  void SyncPassRequestedPages();
  bool IsAnyPassRequestedPage(uint32_t page_first, uint32_t page_count) const;
  bool UploadRangesBeforeRenderPass(
      const std::vector<std::pair<uint32_t, uint32_t>>& upload_page_ranges);
  void GetUsageMasks(Usage usage, VkPipelineStageFlags& stage_mask,
                     VkAccessFlags& access_mask) const;

  VulkanCommandProcessor& command_processor_;
  VkPipelineStageFlags guest_shader_pipeline_stages_;

  VkBuffer buffer_ = VK_NULL_HANDLE;
  uint32_t buffer_memory_type_;
  // Single for non-sparse, every allocation so far for sparse.
  std::vector<VkDeviceMemory> buffer_memory_;

  Usage last_usage_;
  std::pair<uint32_t, uint32_t> last_written_range_;

  std::unique_ptr<ui::vulkan::VulkanUploadBufferPool> upload_buffer_pool_;
  std::vector<VkBufferCopy> upload_regions_;

  std::vector<uint64_t> pass_requested_pages_;
  std::vector<uint32_t> pass_requested_blocks_touched_;
  uint64_t pass_requested_pages_serial_ = UINT64_MAX;
};

}  // namespace runtime::graphics::vulkan
