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

void HandleSetThreadName(ppc_ptr_t<X_EXCEPTION_RECORD> record) {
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

typedef struct {
  runtime::be<int32_t> mdisp;
  runtime::be<int32_t> pdisp;
  runtime::be<int32_t> vdisp;
} x_PMD;

typedef struct {
  runtime::be<uint32_t> properties;
  runtime::be<uint32_t> type_ptr;
  x_PMD this_displacement;
  runtime::be<int32_t> size_or_offset;
  runtime::be<uint32_t> copy_function_ptr;
} x_s__CatchableType;

typedef struct {
  runtime::be<int32_t> number_catchable_types;
  runtime::be<uint32_t> catchable_type_ptrs[1];
} x_s__CatchableTypeArray;

typedef struct {
  runtime::be<uint32_t> attributes;
  runtime::be<uint32_t> unwind_ptr;
  runtime::be<uint32_t> forward_compat_ptr;
  runtime::be<uint32_t> catchable_type_array_ptr;
} x_s__ThrowInfo;

void HandleCppException(ppc_ptr_t<X_EXCEPTION_RECORD> record) {
  // C++ exception.
  // https://blogs.msdn.com/b/oldnewthing/archive/2010/07/30/10044061.aspx
  // http://www.drdobbs.com/visual-c-exception-handling-instrumentat/184416600
  // http://www.openrce.org/articles/full_view/21

  assert_true(record->number_parameters == 3);
  assert_true(record->exception_information[0] == 0x19930520);

  auto thrown_ptr = record->exception_information[1];
  auto thrown = RT_KERNEL_MEMORY()->TranslateVirtual(thrown_ptr);
  auto vftable_ptr = *reinterpret_cast<runtime::be<uint32_t>*>(thrown);

  auto throw_info_ptr = record->exception_information[2];
  auto throw_info = RT_KERNEL_MEMORY()->TranslateVirtual<x_s__ThrowInfo*>(throw_info_ptr);
  auto catchable_types = RT_KERNEL_MEMORY()->TranslateVirtual<x_s__CatchableTypeArray*>(
      throw_info->catchable_type_array_ptr);

  runtime::debug::Break();
}

void RtlRaiseException_entry(ppc_ptr_t<X_EXCEPTION_RECORD> record) {
  switch (record->code) {
    case 0x406D1388: {
      HandleSetThreadName(record);
      return;
    }
    case 0xE06D7363: {
      HandleCppException(record);
      return;
    }
  }

  // Exception non gérée : la journaliser (code, drapeaux, adresse, paramètres) avant Break (amont d6315951).
  const uint32_t count = std::min<uint32_t>(record->number_parameters,
                                            static_cast<uint32_t>(std::size(record->exception_information)));
  std::string parameters;
  for (uint32_t i = 0; i < count; ++i) {
    parameters += fmt::format("{}{:08X}", i ? " " : "", static_cast<uint32_t>(record->exception_information[i]));
  }
  RTKRNL_ERROR("RtlRaiseException : code {:08X}, drapeaux {:08X}, adresse {:08X}, paramètres [{}]",
                static_cast<uint32_t>(record->code), static_cast<uint32_t>(record->exception_flags),
                static_cast<uint32_t>(record->exception_address), parameters);
  // TODO(benvanik): unwinding.
  runtime::debug::Break();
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
RT_EXPORT(__imp__RtlRaiseException, runtime::kernel::xboxkrnl::RtlRaiseException_entry)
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
