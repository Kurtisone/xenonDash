#pragma once
/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Joseph Lee, 2026 - Adapted for Runtime runtime
 */

#include <string>

#include <runtime/ppc/function.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/kernel_module.h>
#include <runtime/system/kernel_state.h>

namespace runtime {
namespace kernel {
namespace xbdm {

class XbdmModule : public system::KernelModule {
 public:
  XbdmModule(Runtime* emulator, system::KernelState* kernel_state);
  virtual ~XbdmModule();

  static void RegisterExportTable(runtime::exec::ExportResolver* export_resolver);
};

}  // namespace xbdm
}  // namespace kernel
}  // namespace runtime
