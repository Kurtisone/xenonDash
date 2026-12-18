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

struct X_KECERTMONITORDATA {
  runtime::be<uint32_t> callback_fn;
};

void KeCertMonitorCallback(::PPCContext* ppc_context, runtime::system::KernelState* kernel_state);

}  // namespace runtime::kernel::xboxkrnl
