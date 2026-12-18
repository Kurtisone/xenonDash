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

#include <runtime/ppc/function.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/kernel_module.h>
#include <runtime/system/kernel_state.h>
#include <runtime/thread.h>

// All of the exported functions:
#include <runtime/kernel/xboxkrnl/rtl.h>

namespace runtime::kernel::xboxkrnl {

class XboxkrnlModule : public system::KernelModule {
 public:
  XboxkrnlModule(Runtime* emulator, system::KernelState* kernel_state);
  virtual ~XboxkrnlModule();

  static void RegisterExportTable(runtime::exec::ExportResolver* export_resolver);

  bool SendPIXCommand(const char* cmd);

  void set_pix_function(uint32_t addr) { pix_function_ = addr; }

 protected:
  uint32_t pix_function_ = 0;

 private:
  std::unique_ptr<runtime::thread::HighResolutionTimer> timestamp_timer_;
};

}  // namespace runtime::kernel::xboxkrnl
