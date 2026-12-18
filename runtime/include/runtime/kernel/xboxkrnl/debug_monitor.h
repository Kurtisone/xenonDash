/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <memory>

#include <runtime/system/kernel_module.h>
#include <runtime/system/kernel_state.h>
#include <runtime/thread.h>
#include <runtime/types.h>

namespace runtime::kernel::xboxkrnl {

struct X_KEDEBUGMONITORDATA {
  runtime::be<uint32_t> unk_00;       // 0x00
  runtime::be<uint32_t> unk_04;       // 0x04
  runtime::be<uint32_t> unk_08;       // 0x08
  runtime::be<uint32_t> unk_0C;       // 0x0C
  runtime::be<uint32_t> unk_10;       // 0x10
  runtime::be<uint32_t> unk_14;       // 0x14
  runtime::be<uint32_t> callback_fn;  // 0x18 function
  runtime::be<uint32_t> unk_1C;       // 0x1C
  runtime::be<uint32_t> unk_20;       // 0x20 Vd graphics data?
};

void KeDebugMonitorCallback(::PPCContext* ppc_context, runtime::system::KernelState* kernel_state);

}  // namespace runtime::kernel::xboxkrnl
