/**
 * @file        kernel/crt/heap.h
 * @brief       RuntimeHeap -- O(1) native heap for guest memory using o1heap.
 *              Provides rtcrt hooks for RtlAllocateHeap, RtlFreeHeap, etc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#pragma once

#include <cstdint>
#include <mutex>
#include <vector>

#include <runtime/cvar.h>

RTCVAR_DECLARE(bool, rtcrt_heap_enable);
RTCVAR_DECLARE(uint32_t, rtcrt_heap_size_mb);

struct O1HeapInstance;

namespace runtime::memory {
class Memory;
}

namespace runtime::kernel::crt {

/// Mirrors O1HeapDiagnostics without requiring o1heap.h in consumer headers.
struct HeapDiagnostics {
  uint64_t capacity;
  uint64_t allocated;
  uint64_t peak_allocated;
  uint64_t peak_request_size;
  uint64_t oom_count;
};

class RuntimeHeap {
 public:
  bool Init(uint32_t heap_size_bytes, runtime::memory::Memory* memory);

  uint32_t Alloc(uint32_t size, bool zero = false);
  void Free(uint32_t guest_addr);
  uint32_t Size(uint32_t guest_addr);
  uint32_t Realloc(uint32_t guest_addr, uint32_t new_size, bool zero_new = false);

  bool InHeap(uint32_t guest_addr) const;
  HeapDiagnostics GetDiagnostics() const;

 private:
  struct HeapSegment {
    O1HeapInstance* heap = nullptr;
    uint32_t guest_base = 0;
    uint32_t guest_end = 0;
  };

  mutable std::mutex mutex_;
  std::vector<HeapSegment> segments_;
  uint8_t* membase_ = nullptr;
  uint32_t initial_segment_size_ = 0;
  runtime::memory::Memory* memory_ = nullptr;

  void* GuestToHost(uint32_t guest_addr) const;
  uint32_t HostToGuest(void* host_ptr) const;
  bool AllocateSegmentLocked(uint32_t segment_size_bytes);
  uint32_t AllocLocked(uint32_t size, bool zero = false);
  HeapSegment* FindSegmentByGuestLocked(uint32_t guest_addr);
  const HeapSegment* FindSegmentByGuestLocked(uint32_t guest_addr) const;
  HeapDiagnostics GetDiagnosticsLocked() const;
};

/// Initialize the global rtcrt heap. Called by Runtime::Setup() when enabled.
bool InitHeap(uint32_t heap_size_mb, runtime::memory::Memory* memory);

/// Access the global heap instance (valid after InitHeap).
RuntimeHeap& GetHeap();

}  // namespace runtime::kernel::crt
