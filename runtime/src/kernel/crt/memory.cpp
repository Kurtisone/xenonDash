/**
 * @file        kernel/crt/memory.cpp
 *
 * @brief       Native memory operation hooks -- replaces recompiled PPC
 *              implementations of memcpy, memmove, memset, etc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#include <cstring>

#include <runtime/hook.h>

namespace runtime::kernel::crt {

// ---------------------------------------------------------------------------
// Standard memory operations
// ---------------------------------------------------------------------------

static void* native_memcpy(void* dst, const void* src, size_t n) {
  return std::memcpy(dst, src, n);
}

static void* native_memmove(void* dst, const void* src, size_t n) {
  return std::memmove(dst, src, n);
}

static void* native_memset(void* dst, int val, size_t n) {
  return std::memset(dst, val, n);
}

static void* native_memchr(const void* ptr, int val, size_t n) {
  return const_cast<void*>(std::memchr(ptr, val, n));
}

// ---------------------------------------------------------------------------
// Xbox/VMX-optimized variants (same semantics, native speed)
// ---------------------------------------------------------------------------

static void* native_XMemCpy(void* dst, const void* src, size_t n) {
  return std::memcpy(dst, src, n);
}

static void* native_XMemSet(void* dst, int val, size_t n) {
  return std::memset(dst, val, n);
}

static void* native_XMemSet128(void* dst, int val, size_t n) {
  return std::memset(dst, val, n);
}

static void* native_memset_vmx(void* dst, int val, size_t n) {
  return std::memset(dst, val, n);
}

// ---------------------------------------------------------------------------
// Secure variants (return errno_t)
// ---------------------------------------------------------------------------

static int native_memcpy_s(void* dst, size_t dstsz, const void* src, size_t count) {
  if (!dst || !src || count > dstsz)
    return 22;  // EINVAL
  std::memcpy(dst, src, count);
  return 0;
}

static int native_memmove_s(void* dst, size_t dstsz, const void* src, size_t count) {
  if (!dst || !src || count > dstsz)
    return 22;  // EINVAL
  std::memmove(dst, src, count);
  return 0;
}

}  // namespace runtime::kernel::crt

RT_HOOK(rtcrt_memcpy, runtime::kernel::crt::native_memcpy)
RT_HOOK(rtcrt_memmove, runtime::kernel::crt::native_memmove)
RT_HOOK(rtcrt_memset, runtime::kernel::crt::native_memset)
RT_HOOK(rtcrt_memchr, runtime::kernel::crt::native_memchr)
RT_HOOK(rtcrt_XMemCpy, runtime::kernel::crt::native_XMemCpy)
RT_HOOK(rtcrt_XMemSet, runtime::kernel::crt::native_XMemSet)
RT_HOOK(rtcrt_XMemSet128, runtime::kernel::crt::native_XMemSet128)
RT_HOOK(rtcrt_memset_vmx, runtime::kernel::crt::native_memset_vmx)
RT_HOOK(rtcrt_memcpy_s, runtime::kernel::crt::native_memcpy_s)
RT_HOOK(rtcrt_memmove_s, runtime::kernel::crt::native_memmove_s)
