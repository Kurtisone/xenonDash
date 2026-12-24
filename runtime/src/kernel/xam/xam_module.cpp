/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2019 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <vector>

#include <runtime/kernel/xam/module.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/math.h>
#include <runtime/hook.h>
#include <runtime/system/kernel_state.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

std::atomic<int> xam_dialogs_shown_ = {0};

bool xeXamIsUIActive() {
  return xam_dialogs_shown_ > 0;
}

XamModule::XamModule(Runtime* emulator, KernelState* kernel_state)
    : KernelModule(kernel_state, "xe:\\xam.xex"), loader_data_() {
  RegisterExportTable(export_resolver_);

  // g_XuiAutomation : pointeur vers le service d'automatisation XUI des consoles de développement, nul sur une console de détail.
  const uint32_t pXuiAutomation = kernel_state->memory()->SystemHeapAlloc(4);
  std::memset(kernel_state->memory()->TranslateVirtual(pXuiAutomation), 0, 4);
  export_resolver_->SetVariableMapping("xam.xex", 0x03DB, pXuiAutomation);

  // Register all exported functions.
  // #define XE_MODULE_EXPORT_GROUP(m, n) \
//  Register##n##Exports(export_resolver_, kernel_state_);
  // #include <runtime/kernel/xam/module_export_groups.inc>
  // #undef XE_MODULE_EXPORT_GROUP
}

std::vector<runtime::exec::Export*> xam_exports(4096);

runtime::exec::Export* RegisterExport_xam(runtime::exec::Export* export_entry) {
  assert_true(export_entry->ordinal < xam_exports.size());
  xam_exports[export_entry->ordinal] = export_entry;
  return export_entry;
}

void XamModule::RegisterExportTable(runtime::exec::ExportResolver* export_resolver) {
  assert_not_null(export_resolver);

// Build the export table used for resolution.
#include "../export_table_pre.inc"
  static runtime::exec::Export xam_export_table[] = {
#include "export_table.inc"
  };
#include "../export_table_post.inc"
  for (size_t i = 0; i < runtime::countof(xam_export_table); ++i) {
    auto& export_entry = xam_export_table[i];
    assert_true(export_entry.ordinal < xam_exports.size());
    if (!xam_exports[export_entry.ordinal]) {
      xam_exports[export_entry.ordinal] = &export_entry;
    }
  }
  export_resolver->RegisterTable("xam.xex", &xam_exports);
}

XamModule::~XamModule() {}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime
