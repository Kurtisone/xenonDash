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

#include <vector>

#include <runtime/chrono/clock.h>
#include <runtime/dbg.h>
#include <runtime/kernel/xboxkrnl/cert_monitor.h>
#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/ppc/context.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xthread.h>

namespace runtime::kernel::xboxkrnl {

void KeCertMonitorCallback(PPCContext* ppc_context, runtime::system::KernelState* kernel_state) {
  auto id = ppc_context->r[3];
  auto arg = ppc_context->r[4];
  RTKRNL_DEBUG("KeCertMonitorCallback({}, {:08X})", id, arg);
  // TODO: Implement cert monitor callback if needed
}

}  // namespace runtime::kernel::xboxkrnl
