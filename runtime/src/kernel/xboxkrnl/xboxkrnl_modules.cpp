/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/thread/mutex.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xexception.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {
using namespace runtime::system;

u32 XexCheckExecutablePrivilege_entry(u32 privilege) {
  RTKRNL_IMPORT_TRACE("XexCheckExecutablePrivilege", "priv={}", (uint32_t)privilege);
  // BOOL
  // DWORD Privilege

  // Privilege is bit position in xe_xex2_system_flags enum - so:
  // Privilege=6 -> 0x00000040 -> XEX_SYSTEM_INSECURE_SOCKETS
  uint32_t mask = 1 << privilege;

  auto module = RT_KERNEL_STATE()->GetExecutableModule();
  if (!module) {
    return 0;
  }

  uint32_t flags = 0;
  module->GetOptHeader<uint32_t>(XEX_HEADER_SYSTEM_FLAGS, &flags);

  return (flags & mask) > 0;
}

u32 XexGetModuleHandle_entry(mapped_string module_name, mapped_u32 hmodule_ptr) {
  object_ref<XModule> module;

  if (!module_name) {
    module = RT_KERNEL_STATE()->GetExecutableModule();
  } else {
    module = RT_KERNEL_STATE()->GetModule(module_name.value());
  }

  if (!module) {
    *hmodule_ptr = 0;
    return X_ERROR_NOT_FOUND;
  }

  // NOTE: we don't retain the handle for return.
  *hmodule_ptr = module->hmodule_ptr();

  return X_ERROR_SUCCESS;
}

u32 XexGetModuleSection_entry(mapped_void hmodule, mapped_string name, mapped_u32 data_ptr,
                              mapped_u32 size_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  auto module = XModule::GetFromHModule(RT_KERNEL_STATE(), hmodule);
  if (module) {
    uint32_t section_data = 0;
    uint32_t section_size = 0;
    result = module->GetSection(name.value(), &section_data, &section_size);
    if (XSUCCEEDED(result)) {
      *data_ptr = section_data;
      *size_ptr = section_size;
    }
  } else {
    result = X_STATUS_INVALID_HANDLE;
  }

  return result;
}

u32 XexLoadImage_entry(mapped_string module_name, u32 module_flags, u32 min_version,
                       mapped_u32 hmodule_ptr) {
  X_STATUS result = X_STATUS_NO_SUCH_FILE;

  uint32_t hmodule = 0;
  {
    // Lookup + load_count++ must be atomic vs XexUnloadImage to prevent
    // resurrecting a module between the read of hmodule and the increment.
    // The fresh-load path can't share this lock: LoadUserModule runs
    // DllMain ATTACH outside the global lock by design.
    auto lock = runtime::thread::global_critical_region::AcquireDirect();
    auto module = RT_KERNEL_STATE()->GetModule(module_name.value());
    if (module) {
      hmodule = module->hmodule_ptr();
      auto ldr_data = RT_KERNEL_MEMORY()->TranslateVirtual<X_LDR_DATA_TABLE_ENTRY*>(hmodule);
      ldr_data->load_count++;
      result = X_STATUS_SUCCESS;
    }
  }

  if (!hmodule) {
    auto user_module = RT_KERNEL_STATE()->LoadUserModule(module_name.value());
    if (user_module) {
      hmodule = user_module->hmodule_ptr();
      auto lock = runtime::thread::global_critical_region::AcquireDirect();
      auto ldr_data = RT_KERNEL_MEMORY()->TranslateVirtual<X_LDR_DATA_TABLE_ENTRY*>(hmodule);
      ldr_data->load_count++;
      result = X_STATUS_SUCCESS;
    }
  }

  *hmodule_ptr = hmodule;

  return result;
}

u32 XexUnloadImage_entry(mapped_void hmodule) {
  auto module = XModule::GetFromHModule(RT_KERNEL_STATE(), hmodule);
  if (!module) {
    return X_STATUS_INVALID_HANDLE;
  }
  if (module->module_type() == XModule::ModuleType::kKernelModule) {
    return X_STATUS_SUCCESS;
  }

  // Decrement-and-check under the global lock so concurrent unloads can't both
  // observe zero and double-free.
  bool last_ref;
  {
    auto lock = runtime::thread::global_critical_region::AcquireDirect();
    auto ldr_data = hmodule.as<X_LDR_DATA_TABLE_ENTRY*>();
    last_ref = (--ldr_data->load_count == 0);
  }

  if (last_ref) {
    RT_KERNEL_STATE()->UnloadUserModule(
        object_ref<UserModule>(reinterpret_cast<UserModule*>(module.release())));
  }

  return X_STATUS_SUCCESS;
}

// FreeLibraryAndExitThread : le module peut contenir le code de l'appelant, d'où l'appel unique. Ne rend jamais.
u32 XexUnloadImageAndExitThread_entry(mapped_void hmodule, u32 exit_code) {
  XexUnloadImage_entry(hmodule);
  return XThread::GetCurrentThread()->Exit(exit_code);
}

u32 XexGetProcedureAddress_entry(mapped_void hmodule, u32 ordinal, mapped_u32 out_function_ptr) {
  // May be entry point?
  assert_not_zero(ordinal);

  uint32_t caller_address = 0;
  auto* thread = XThread::GetCurrentThread();
  if (thread && thread->thread_state() && thread->thread_state()->context()) {
    caller_address = static_cast<uint32_t>(thread->thread_state()->context()->lr);
  }

  bool is_string_name = (ordinal & 0xFFFF0000) != 0;
  auto string_name = reinterpret_cast<const char*>(RT_KERNEL_MEMORY()->TranslateVirtual(ordinal));

  X_STATUS result = X_STATUS_INVALID_HANDLE;

  object_ref<XModule> module;
  if (!hmodule) {
    module = RT_KERNEL_STATE()->GetExecutableModule();
  } else {
    module = XModule::GetFromHModule(RT_KERNEL_STATE(), hmodule);
  }
  if (module) {
    uint32_t ptr;
    if (is_string_name) {
      ptr = module->GetProcAddressByName(string_name);
    } else {
      ptr = module->GetProcAddressByOrdinal(ordinal, caller_address);
    }
    if (ptr) {
      *out_function_ptr = ptr;
      result = X_STATUS_SUCCESS;
    } else {
      if (is_string_name) {
        RTKRNL_WARN("ERROR: XexGetProcedureAddress export '{}' in '{}' not found!", string_name,
                     module->name());
      } else {
        RTKRNL_WARN(
            "ERROR: XexGetProcedureAddress ordinal {} (0x{:X}) in '{}' not "
            "found!",
            ordinal, ordinal, module->name());
      }
      *out_function_ptr = 0;
      result = X_STATUS_DRIVER_ENTRYPOINT_NOT_FOUND;
    }
  }

  return result;
}

void ExRegisterTitleTerminateNotification_entry(ppc_ptr_t<X_EX_TITLE_TERMINATE_REGISTRATION> reg,
                                                u32 create) {
  if (create) {
    // Adding.
    RT_KERNEL_STATE()->RegisterTitleTerminateNotification(reg->notification_routine,
                                                           reg->priority);
  } else {
    // Removing.
    RT_KERNEL_STATE()->RemoveTitleTerminateNotification(reg->notification_routine);
  }
}

u32 XexLoadImageHeaders_entry(mapped_string path, mapped_void headers) {
  RTKRNL_DEBUG("XexLoadImageHeaders({}) - stub", path.value());
  return X_STATUS_NOT_IMPLEMENTED;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__XexCheckExecutablePrivilege,
           runtime::kernel::xboxkrnl::XexCheckExecutablePrivilege_entry)
RT_EXPORT(__imp__XexGetModuleHandle, runtime::kernel::xboxkrnl::XexGetModuleHandle_entry)
RT_EXPORT(__imp__XexGetModuleSection, runtime::kernel::xboxkrnl::XexGetModuleSection_entry)
RT_EXPORT(__imp__XexLoadImage, runtime::kernel::xboxkrnl::XexLoadImage_entry)
RT_EXPORT(__imp__XexUnloadImage, runtime::kernel::xboxkrnl::XexUnloadImage_entry)
RT_EXPORT(__imp__XexUnloadImageAndExitThread,
           runtime::kernel::xboxkrnl::XexUnloadImageAndExitThread_entry)
RT_EXPORT(__imp__XexGetProcedureAddress, runtime::kernel::xboxkrnl::XexGetProcedureAddress_entry)
RT_EXPORT(__imp__ExRegisterTitleTerminateNotification,
           runtime::kernel::xboxkrnl::ExRegisterTitleTerminateNotification_entry)
RT_EXPORT(__imp__XexLoadImageHeaders, runtime::kernel::xboxkrnl::XexLoadImageHeaders_entry)

RT_EXPORT_STUB(__imp__XexLoadExecutable);
RT_EXPORT_STUB(__imp__XexLoadImageFromMemory);
RT_EXPORT_STUB(__imp__XexPcToFileHeader);
RT_EXPORT_STUB(__imp__XexRegisterPatchDescriptor);
// Aucune notification différée (aucun module chargé à la volée) ; XAM (81879B04) n'utilise pas r3.
RT_EXPORT_NOEFFECT(__imp__XexSendDeferredNotifications, 0);
RT_EXPORT_STUB(__imp__XexStartExecutable);
RT_EXPORT_STUB(__imp__XexUnloadTitleModules);
// Vérification de l'en-tête XEX (signature RSA + hachages) : NON faite (clés publiques Microsoft absentes), succès comme
// XeKeysVerifyRSASignature (common/src/xam_kernel_stubs.cpp). Sites (`blt` = échec) : XAM 8187761C/818A6580, dash.xex 92332AA0 (`cmpwi r3,0`).
RT_EXPORT_NOEFFECT(__imp__XexVerifyImageHeaders, 0);
RT_EXPORT_STUB(__imp__XexGetModuleImportVersions);
RT_EXPORT_STUB(__imp__XexActivationGetNonce);
RT_EXPORT_STUB(__imp__XexActivationSetLicense);
RT_EXPORT_STUB(__imp__XexActivationVerifyOwnership);
RT_EXPORT_STUB(__imp__XexDisableVerboseDbgPrint);
RT_EXPORT_STUB(__imp__XexImportTraceEnable);
RT_EXPORT_STUB(__imp__XexSetExecutablePrivilege);
RT_EXPORT_STUB(__imp__XexSetLastKdcTime);
RT_EXPORT_STUB(__imp__XexTransformImageKey);
RT_EXPORT_STUB(__imp__XexShimDisable);
RT_EXPORT_STUB(__imp__XexShimEnable);
RT_EXPORT_STUB(__imp__XexShimEntryDisable);
RT_EXPORT_STUB(__imp__XexShimEntryEnable);
RT_EXPORT_STUB(__imp__XexShimEntryRegister);
// Verrou des « shims » XEX : aucun shim enregistré (XexShim* restent des stubs, non appelés) ; XAM (81872568) ignore r3.
RT_EXPORT_NOEFFECT(__imp__XexShimLock, 0);
RT_EXPORT_STUB(__imp__XexTitleHash);
RT_EXPORT_STUB(__imp__XexTitleHashClose);
RT_EXPORT_STUB(__imp__XexTitleHashContinue);
RT_EXPORT_STUB(__imp__XexTitleHashOpen);
RT_EXPORT_STUB(__imp__XexReserveCodeBuffer);
RT_EXPORT_STUB(__imp__XexCommitCodeBuffer);
RT_EXPORT_STUB(__imp__XexRegisterUsermodeModule);
RT_EXPORT_STUB(__imp__LDICreateDecompression);
RT_EXPORT_STUB(__imp__LDIDecompress);
RT_EXPORT_STUB(__imp__LDIDestroyDecompression);
RT_EXPORT_STUB(__imp__LDIResetDecompression);
