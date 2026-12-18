/**
 * @file        core/platform/console_posix.cpp
 * @brief       POSIX implementation of runtime::platform::console.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <runtime/platform.h>
#include <runtime/platform/console.h>

static_assert(RT_PLATFORM_LINUX || RT_PLATFORM_MAC, "This file is POSIX-only");

#include <unistd.h>

namespace runtime::platform::console {

bool is_tty(FILE* stream) {
  if (!stream) {
    return false;
  }
  return ::isatty(::fileno(stream)) != 0;
}

bool enable_ansi_escapes(FILE* stream) {
  return stream != nullptr;
}

void set_utf8_output_codepage() {}

}  // namespace runtime::platform::console
