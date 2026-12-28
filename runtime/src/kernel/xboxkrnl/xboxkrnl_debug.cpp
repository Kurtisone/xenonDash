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

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <cstdlib>
#include <algorithm>
#include <iterator>
#include <string>

#include <fmt/format.h>
#include <runtime/dbg.h>
#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/guest_exception.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xexception.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {
using namespace runtime::system;

void DbgBreakPoint_entry() {
  runtime::debug::Break();
}

// https://msdn.microsoft.com/en-us/library/xcb2z8hs.aspx
typedef struct {
  runtime::be<uint32_t> type;
  runtime::be<uint32_t> name_ptr;
  runtime::be<uint32_t> thread_id;
  runtime::be<uint32_t> flags;
} X_THREADNAME_INFO;
static_assert_size(X_THREADNAME_INFO, 0x10);

void HandleSetThreadName(X_EXCEPTION_RECORD* record) {
  // SetThreadName. FFS.
  // https://msdn.microsoft.com/en-us/library/xcb2z8hs.aspx

  // TODO(benvanik): check record->number_parameters to make sure it's a
  // correct size.
  auto thread_info = reinterpret_cast<X_THREADNAME_INFO*>(&record->exception_information[0]);

  assert_true(thread_info->type == 0x1000);

  if (!thread_info->name_ptr) {
    RTKRNL_DEBUG("SetThreadName called with null name_ptr");
    return;
  }

  // 4D5307D6 (and its demo) has a bug where it ends up passing freed memory for
  // the name, so at the point of SetThreadName it's filled with junk.

  // TODO(gibbed): cvar for thread name encoding for conversion, some games use
  // SJIS and there's no way to automatically know this.
  auto name =
      std::string(RT_KERNEL_MEMORY()->TranslateVirtual<const char*>(thread_info->name_ptr));
  std::replace_if(name.begin(), name.end(), [](auto c) { return c < 32 || c > 127; }, '?');

  object_ref<XThread> thread;
  if (thread_info->thread_id == -1) {
    // Current thread.
    thread = retain_object(XThread::GetCurrentThread());
  } else {
    // Lookup thread by ID.
    thread = RT_KERNEL_STATE()->GetThreadByID(thread_info->thread_id);
  }

  if (thread) {
    RTKRNL_DEBUG("SetThreadName({}, {})", thread->thread_id(), name);
    if (static const bool trace = std::getenv("XD_IOTRACE") != nullptr; trace)   // diagnostic : nom -> fonction d'entree invitee
      RTLOG_INFO("[iotrace] thread {} nomme {} entree {:08X} contexte {:08X}", thread->thread_id(), name, thread->creation_params()->start_address, thread->creation_params()->start_context);
    thread->set_name(name);
  }

  // TODO(benvanik): unwinding required here?
}

// SetThreadName (406D1388) est un message au débogueur ; tout le reste (`throw` C++ E06D7363, RaiseException) cherche son gestionnaire
// dans la pile invitée, et s'arrête (*** STOP) s'il n'y en a pas.
void RtlRaiseException_raw(PPCContext& ctx) {
  auto* record = RT_KERNEL_MEMORY()->TranslateVirtual<X_EXCEPTION_RECORD*>(ctx.r3.u32);
  if (record->code == 0x406D1388) {
    HandleSetThreadName(record);
    return;
  }
  GuestExceptions(RT_KERNEL_MEMORY(), RT_KERNEL_STATE()->function_dispatcher()).RaiseException(ctx, ctx.r3.u32);
}

// KeBugCheck / KeBugCheckEx : écran STOP de la console, qui ne revient jamais. Revenir (ancien comportement : journal
// de niveau debug, Break() sans débogueur, assert_always() vide en Release) laissait le code invité continuer après un
// état jugé irrécupérable : erreurs secondaires sans lien avec la cause, voire exécution du code placé après l'appel,
// qui appartient souvent à la fonction suivante. Arrêt déterministe : code, paramètres, appelant invité (lr = adresse
// de retour de l'appel) et fil au niveau critique, journal vidé, puis abort() (pile hôte dans le débogueur ou le
// fichier core). Le recompilateur termine aussi le bloc après un bl vers ces imports (FunctionGraph::isNoReturn).
[[noreturn]] void KeBugCheckEx_entry(u32 code, u32 param1, u32 param2, u32 param3, u32 param4) {
  uint32_t lr = 0;
  uint32_t handle = 0;
  uint32_t thread_id = 0;
  if (auto* thread = XThread::GetCurrentThread()) {
    handle = thread->handle();
    thread_id = thread->thread_id();
    if (auto* state = thread->thread_state(); state && state->context()) {
      lr = static_cast<uint32_t>(state->context()->lr);
    }
  }
  RT_FATAL_CAT(::runtime::log::krnl(),
                "*** STOP: 0x{:08X} (0x{:08X}, 0x{:08X}, 0x{:08X}, 0x{:08X}), appelant lr=0x{:08X}, fil {:08X} "
                "(id {:X})",
                static_cast<uint32_t>(code), static_cast<uint32_t>(param1), static_cast<uint32_t>(param2),
                static_cast<uint32_t>(param3), static_cast<uint32_t>(param4), lr, handle, thread_id);
}

[[noreturn]] void KeBugCheck_entry(u32 code) {
  KeBugCheckEx_entry(code, 0, 0, 0, 0);
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__DbgBreakPoint, runtime::kernel::xboxkrnl::DbgBreakPoint_entry)
RT_HOOK_RAW(__imp__RtlRaiseException) {
  RT_EXPORT_COUNT(__imp__RtlRaiseException, 'e');
  runtime::kernel::xboxkrnl::RtlRaiseException_raw(ctx);
}
static runtime::ppc::detail::PPCFuncRegistrar rt_reg_RtlRaiseException("__imp__RtlRaiseException", &__imp__RtlRaiseException);
RT_EXPORT(__imp__KeBugCheckEx, runtime::kernel::xboxkrnl::KeBugCheckEx_entry)
RT_EXPORT(__imp__KeBugCheck, runtime::kernel::xboxkrnl::KeBugCheck_entry)

RT_EXPORT_STUB(__imp__DbgBreakPointWithStatus);
RT_EXPORT_STUB(__imp__DbgPrompt);
RT_EXPORT_STUB(__imp__DbgLoadImageSymbols);
RT_EXPORT_STUB(__imp__DbgUnLoadImageSymbols);
RT_EXPORT_STUB(__imp__DmPrintData);

// r3 laissé tel quel (adresse du tampon, donc non nul) À DESSEIN : avec 0, XAM (81872294) démarre en type 0, lance systemupdate.xex et saute
// la première utilisation (mesuré 14/12, docs/xam_recompile.md « Pitfalls »).
RT_EXPORT_NOEFFECT(__imp__DumpGetRawDumpInfo, ctx.r3.u64);
// (id, pointeur, taille) : XAM enregistre ses blocs de crash (id 3/4, 4 sites) sans lire le retour ; aucun vidage n'est jamais produit.
RT_EXPORT_NOEFFECT(__imp__DumpRegisterDedicatedDataBlock, 0);
RT_EXPORT_STUB(__imp__DumpSetCollectionFacility);
RT_EXPORT_STUB(__imp__DumpUpdateDumpSettings);
RT_EXPORT_STUB(__imp__DumpWriteDump);
RT_EXPORT_STUB(__imp__DumpXitThread);
RT_EXPORT_STUB(__imp__RtlAssert);
RT_EXPORT_STUB(__imp__RtlRaiseStatus);
RT_EXPORT_STUB(__imp__RtlRip);
