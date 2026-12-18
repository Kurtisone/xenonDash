/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2015 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {

uint32_t xeRtlNtStatusToDosError(uint32_t source_status);

}  // namespace runtime::kernel::xboxkrnl
