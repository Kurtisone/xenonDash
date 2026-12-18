/**
 * @file        kernel/xam/xam_debug.cpp
 * @brief       XAM debug export implementations
 *
 * @copyright   Copyright 2022 Ben Vanik. All rights reserved. (Xenia Project)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>

namespace runtime {
namespace kernel {
namespace xam {

// OutputDebugStringA - ANSI debug string output
void OutputDebugStringA_entry(mapped_string string) {
  if (string) {
    RTKRNL_INFO("OutputDebugStringA: {}", string.value());
  }
}

// OutputDebugStringW - Unicode debug string output
void OutputDebugStringW_entry(mapped_wstring string) {
  if (string) {
    // Convert char16_t to UTF-8 for logging (simple ASCII fallback)
    std::u16string_view sv = string.value();
    std::string utf8;
    utf8.reserve(sv.size());
    for (char16_t c : sv) {
      if (c < 0x80) {
        utf8.push_back(static_cast<char>(c));
      } else {
        utf8.push_back('?');  // Non-ASCII fallback
      }
    }
    RTKRNL_INFO("OutputDebugStringW: {}", utf8);
  }
}

// RtlOutputDebugString - Same as OutputDebugStringA
void RtlOutputDebugString_entry(mapped_string string) {
  if (string) {
    RTKRNL_INFO("RtlOutputDebugString: {}", string.value());
  }
}

// RtlDebugTrace - Debug trace output
void RtlDebugTrace_entry(mapped_string string) {
  if (string) {
    RTKRNL_INFO("RtlDebugTrace: {}", string.value());
  }
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

// Hook registrations
RT_EXPORT(__imp__OutputDebugStringA, runtime::kernel::xam::OutputDebugStringA_entry)
RT_EXPORT(__imp__OutputDebugStringW, runtime::kernel::xam::OutputDebugStringW_entry)
RT_EXPORT(__imp__RtlOutputDebugString, runtime::kernel::xam::RtlOutputDebugString_entry)
RT_EXPORT(__imp__RtlDebugTrace, runtime::kernel::xam::RtlDebugTrace_entry)
