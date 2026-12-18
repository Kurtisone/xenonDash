/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <runtime/logging.h>
#include <runtime/ppc/function.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_module.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/thread/mutex.h>

namespace runtime::system {

KernelModule::KernelModule(KernelState* kernel_state, const std::string_view path)
    : XModule(kernel_state, ModuleType::kKernelModule) {
  emulator_ = kernel_state->emulator();
  memory_ = emulator_->memory();
  export_resolver_ = kernel_state->emulator()->export_resolver();

  path_ = path;
  name_ = runtime::string::utf8_find_base_name_from_guest_path(path);

  // Persist this object through reloads.
  host_object_ = true;

  OnLoad();
}

KernelModule::~KernelModule() {}

uint32_t KernelModule::GetProcAddressByOrdinal(uint16_t ordinal, uint32_t caller_address) {
  // Look up the export in the resolver
  auto export_entry = export_resolver_->GetExportByOrdinal(name_, ordinal);
  if (!export_entry) {
    RTSYS_DEBUG("GetProcAddressByOrdinal: ordinal {:04X} not found in {}", ordinal, name_);
    return 0;
  }

  if (export_entry->type == runtime::exec::Export::Type::kVariable) {
    // Variables have guest addresses we can return directly
    RTSYS_DEBUG("GetProcAddressByOrdinal: {} ({:04X}) -> variable at {:08X}", export_entry->name,
                 ordinal, export_entry->variable_ptr);
    return export_entry->variable_ptr;
  }

  auto* dispatcher = emulator_->function_dispatcher();
  uint32_t caller_module_base = dispatcher->FindCallerModuleBase(caller_address);
  ThunkKey key{caller_module_base, ordinal};

  // Check thunk cache first (already allocated for this caller's module)
  auto thunk_it = thunk_cache_.find(key);
  if (thunk_it != thunk_cache_.end()) {
    RTSYS_DEBUG("GetProcAddressByOrdinal: {} ({:04X}) in {} -> cached thunk {:08X}",
                 export_entry->name, ordinal, name_, thunk_it->second);
    return thunk_it->second;
  }

  // Look up native implementation by name from the auto-registry
  std::string imp_name = std::string("__imp__") + export_entry->name;
  RTSYS_DEBUG("GetProcAddressByOrdinal: searching registry for '{}'", imp_name);
  PPCFunc* func = runtime::ppc::FindPPCFuncByName(imp_name.c_str());
  if (func) {
    uint32_t thunk_addr = dispatcher->AllocateThunk(func, caller_address);
    if (thunk_addr) {
      thunk_cache_[key] = thunk_addr;
      RTSYS_DEBUG("GetProcAddressByOrdinal: {} ({:04X}) in {} -> thunk at {:08X}",
                   export_entry->name, ordinal, name_, thunk_addr);
      return thunk_addr;
    }
  }

  // No native implementation available
  RTSYS_WARN("GetProcAddressByOrdinal: function {} ({:04X}) in {} - no native implementation",
              export_entry->name, ordinal, name_);
  return 0;
}

uint32_t KernelModule::GetProcAddressByName(const std::string_view name) {
  // TODO: Does this even work for kernel modules?
  (void)name;
  RTSYS_ERROR("KernelModule::GetProcAddressByName not implemented");
  return 0;
}

void KernelModule::InvalidateThunkCacheInRange(uint32_t lo, uint32_t hi) {
  for (auto it = thunk_cache_.begin(); it != thunk_cache_.end();) {
    if (it->second >= lo && it->second < hi) {
      it = thunk_cache_.erase(it);
    } else {
      ++it;
    }
  }
}

}  // namespace runtime::system
