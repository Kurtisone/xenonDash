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

#include <runtime/kernel/xam/module.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/string.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

#if RT_PLATFORM_WIN32
#include <windows.h>
#endif

#include <fmt/format.h>
#include <fmt/xchar.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;

u32 XamFeatureEnabled_entry(u32 unk) {
  return 0;
}

// Empty stub schema binary.
uint8_t schema_bin[] = {
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x2C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
    0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x18,
};

u32 XamGetOnlineSchema_entry() {
  static uint32_t schema_guest = 0;

  if (!schema_guest) {
    schema_guest = RT_KERNEL_MEMORY()->SystemHeapAlloc(8 + sizeof(schema_bin));
    auto schema = RT_KERNEL_MEMORY()->TranslateVirtual(schema_guest);
    std::memcpy(schema + 8, schema_bin, sizeof(schema_bin));
    memory::store_and_swap<uint32_t>(schema + 0, schema_guest + 8);
    memory::store_and_swap<uint32_t>(schema + 4, sizeof(schema_bin));
  }

  // return pointer to the schema ptr/schema size struct
  return schema_guest;
}

#if RT_PLATFORM_WIN32
static SYSTEMTIME xeGetLocalSystemTime(uint64_t filetime) {
  FILETIME t;
  t.dwHighDateTime = filetime >> 32;
  t.dwLowDateTime = (uint32_t)filetime;

  SYSTEMTIME st;
  SYSTEMTIME local_st;
  FileTimeToSystemTime(&t, &st);
  SystemTimeToTzSpecificLocalTime(NULL, &st, &local_st);
  return local_st;
}
#endif

void XamFormatDateString_entry(u32 unk, u64 filetime, mapped_void output_buffer, u32 output_count) {
  std::memset(output_buffer, 0, output_count * sizeof(char16_t));

// TODO: implement this for other platforms
#if RT_PLATFORM_WIN32
  auto st = xeGetLocalSystemTime(filetime);
  // TODO: format this depending on users locale?
  auto str = fmt::format(u"{:02d}/{:02d}/{}", st.wMonth, st.wDay, st.wYear);
  runtime::string::copy_and_swap_truncating(output_buffer.as<char16_t*>(), str, output_count);
#else
  assert_always();
#endif
}

void XamFormatTimeString_entry(u32 unk, u64 filetime, mapped_void output_buffer, u32 output_count) {
  std::memset(output_buffer, 0, output_count * sizeof(char16_t));

// TODO: implement this for other platforms
#if RT_PLATFORM_WIN32
  auto st = xeGetLocalSystemTime(filetime);
  // TODO: format this depending on users locale?
  auto str = fmt::format(u"{:02d}:{:02d}", st.wHour, st.wMinute);
  runtime::string::copy_and_swap_truncating(output_buffer.as<char16_t*>(), str, output_count);
#else
  assert_always();
#endif
}

u32 keXamBuildResourceLocator(uint64_t module, std::u16string_view container,
                              std::u16string_view resource, mapped_void buffer_ptr,
                              uint32_t buffer_count) {
  std::u16string path;
  if (!module) {
    path = fmt::format(u"file://media:/{}.xzp#{}", container, resource);
    RTKRNL_DEBUG("XamBuildResourceLocator({0}) returning locator to local file {0}.xzp",
                  runtime::string::to_utf8(container));
  } else {
    path = fmt::format(u"section://{:X},{}#{}", (uint32_t)module, container, resource);
  }
  runtime::string::copy_and_swap_truncating(buffer_ptr.as<char16_t*>(), path, buffer_count);
  return 0;
}

u32 XamBuildResourceLocator_entry(u64 module, mapped_wstring container, mapped_wstring resource,
                                  mapped_void buffer_ptr, u32 buffer_count) {
  return keXamBuildResourceLocator(module, container.value(), resource.value(), buffer_ptr,
                                   buffer_count);
}

u32 XamBuildGamercardResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                           u32 buffer_count) {
  // On an actual xbox these funcs would return a locator to xam.xex resources,
  // but for Xenia we can return a locator to the resources as local files. (big
  // thanks to MS for letting XamBuildResourceLocator return local file
  // locators!)

  // If you're running an app that'll need them, make sure to extract xam.xex
  // resources with xextool ("xextool -d . xam.xex") and add a .xzp extension.

  return keXamBuildResourceLocator(0, u"gamercrd", filename.value(), buffer_ptr, buffer_count);
}

u32 XamBuildSharedSystemResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                              u32 buffer_count) {
  // see notes inside XamBuildGamercardResourceLocator above
  return keXamBuildResourceLocator(0, u"shrdres", filename.value(), buffer_ptr, buffer_count);
}

u32 XamBuildLegacySystemResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                              u32 buffer_count) {
  return XamBuildSharedSystemResourceLocator_entry(filename, buffer_ptr, buffer_count);
}

u32 XamBuildXamResourceLocator_entry(mapped_wstring filename, mapped_void buffer_ptr,
                                     u32 buffer_count) {
  return keXamBuildResourceLocator(0, u"xam", filename.value(), buffer_ptr, buffer_count);
}

u32 XamGetSystemVersion_entry() {
  // eh, just picking one. If we go too low we may break new games, but
  // this value seems to be used for conditionally loading symbols and if
  // we pretend to be old we have less to worry with implementing.
  // 0x200A3200
  // 0x20096B00
  return 0;
}

void XCustomRegisterDynamicActions_entry() {
  // ???
}

u32 XGetAVPack_entry() {
  // DWORD
  // Not sure what the values are for this, but 6 is VGA.
  // Other likely values are 3/4/8 for HDMI or something.
  // Games seem to use this as a PAL check - if the result is not 3/4/6/8
  // they explode with errors if not in PAL mode.
  RTKRNL_IMPORT_RESULT("XGetAVPack", "6");
  return 6;
}

uint32_t xeXGetGameRegion() {
  return 0xFFFFu;
}

u32 XGetGameRegion_entry() {
  return xeXGetGameRegion();
}

u32 XGetLanguage_entry() {
  auto desired_language = XLanguage::kEnglish;

  // Switch the language based on game region.
  // TODO(benvanik): pull from xex header.
  uint32_t game_region = XEX_REGION_NTSCU;
  if (game_region & XEX_REGION_NTSCU) {
    desired_language = XLanguage::kEnglish;
  } else if (game_region & XEX_REGION_NTSCJ) {
    desired_language = XLanguage::kJapanese;
  }
  // Add more overrides?

  return uint32_t(desired_language);
}

u32 XamGetCurrentTitleId_entry() {
  // NOTE(tomc): Switched this up to get title ID from executable module instead of runtime
  // (emulator)
  auto module = RT_KERNEL_STATE()->GetExecutableModule();
  if (module) {
    return module->title_id();
  }
  return 0;
}

u32 XamGetExecutionId_entry(mapped_u32 info_ptr) {
  *info_ptr = 0;
  auto module = RT_KERNEL_STATE()->GetExecutableModule();

  // GetOptHeader(u32*) renvoie bien une adresse invitée.
  uint32_t guest_hdr_ptr = 0;
  if (!module || XFAILED(module->GetOptHeader(XEX_HEADER_EXECUTION_INFO, &guest_hdr_ptr)) ||
      guest_hdr_ptr == 0) {
    return X_STATUS_NOT_FOUND;
  }

  *info_ptr = guest_hdr_ptr;
  return X_STATUS_SUCCESS;
}

u32 XamLoaderSetLaunchData_entry(mapped_void data, u32 size) {
  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  auto& loader_data = xam->loader_data();
  loader_data.launch_data_present = size ? true : false;
  loader_data.launch_data.resize(size);
  std::memcpy(loader_data.launch_data.data(), data, size);
  return 0;
}

u32 XamLoaderGetLaunchDataSize_entry(mapped_u32 size_ptr) {
  if (!size_ptr) {
    return X_ERROR_INVALID_PARAMETER;
  }

  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  auto& loader_data = xam->loader_data();
  if (!loader_data.launch_data_present) {
    *size_ptr = 0;
    return X_ERROR_NOT_FOUND;
  }

  *size_ptr = uint32_t(xam->loader_data().launch_data.size());
  return X_ERROR_SUCCESS;
}

u32 XamLoaderGetLaunchData_entry(mapped_void buffer_ptr, u32 buffer_size) {
  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");
  auto& loader_data = xam->loader_data();
  if (!loader_data.launch_data_present) {
    return X_ERROR_NOT_FOUND;
  }

  uint32_t copy_size = std::min(uint32_t(loader_data.launch_data.size()), uint32_t(buffer_size));
  std::memcpy(buffer_ptr, loader_data.launch_data.data(), copy_size);
  return X_ERROR_SUCCESS;
}

void XamLoaderLaunchTitle_entry(mapped_string raw_name_ptr, u32 flags) {
  auto xam = RT_KERNEL_STATE()->GetKernelModule<XamModule>("xam.xex");

  auto& loader_data = xam->loader_data();
  loader_data.launch_flags = flags;

  // Translate the launch path to a full path.
  if (raw_name_ptr) {
    auto path = raw_name_ptr.value();
    if (path.empty()) {
      loader_data.launch_path = "game:\\default.xex";
    } else {
      if (runtime::string::utf8_find_name_from_guest_path(path) == path) {
        path = runtime::string::utf8_join_guest_paths(
            runtime::string::utf8_find_base_guest_path(
                RT_KERNEL_STATE()->GetExecutableModule()->path()),
            path);
      }
      loader_data.launch_path = path;
    }
  } else {
    assert_always("Game requested exit to dashboard via XamLoaderLaunchTitle");
  }

  // This function does not return.
  RT_KERNEL_STATE()->TerminateTitle();
}

void XamLoaderTerminateTitle_entry() {
  // This function does not return.
  RT_KERNEL_STATE()->TerminateTitle();
}

namespace {
constexpr uint32_t kXamAllocWorkspace = 0x10000000;
constexpr uint32_t kXamAllocSystem = 0x04000000;
}  // namespace

// Renvoie des HRESULT console (runtime f305a281 + 41259246). Nous n'avons qu'un seul tas
// (SystemHeap) : les indicateurs workspace et système y aboutissent tous deux.
u32 XamAlloc_entry(u32 flags, u32 size, mapped_u32 out_ptr) {
  if (!out_ptr) {
    return X_E_INVALIDARG;
  }
  *out_ptr = 0;
  // Flags 0 sélectionne le tas de travail, comme kXamAllocWorkspace.
  if (flags != 0 && !(flags & (kXamAllocWorkspace | kXamAllocSystem))) {
    return X_E_UNEXPECTED;
  }

  uint32_t ptr = RT_KERNEL_MEMORY()->SystemHeapAlloc(size);
  if (!ptr) {
    return X_E_OUTOFMEMORY;
  }
  *out_ptr = ptr;
  return X_E_SUCCESS;
}

void XamFree_entry(mapped_u32 ptr) {
  if (!ptr.guest_address()) {
    return;
  }
  RT_KERNEL_MEMORY()->SystemHeapFree(ptr.guest_address());
}

u32 XamQueryLiveHiveW_entry(mapped_wstring name, mapped_void out_buf, u32 out_size,
                            u32 type /* guess */) {
  return X_STATUS_INVALID_PARAMETER_1;
}

// XamLoaderGetDvdTrayState() : SANS argument, rend l'état du plateau. Énumération de XAM 2.0.13604 (sub_81884580 convertit
// la réponse SMC 0x0A : 0x62 fermé, 0x64 fermeture, 0x60 ouvert, 0x63 ouverture) : 0 = fermé (le média se lit ensuite par
// XamLoaderGetMediaInfo), 1 = fermeture, 2 = ouvert, 3 = ouverture, 4 = fermé, détection du média en cours. Le Dashboard
// l'utilise ainsi : tuile du plateau (0-1 -> HalOpenCloseODDTray(1), 2-3 -> HalOpenCloseODDTray(0)), disque de jeu
// cherché seulement à l'état 0. Le lecteur reste vide (directive utilisateur) : plateau fermé, et
// XamLoaderGetMediaInfo/Ex répondent « aucun média ».
// Version précédente : un pointeur de sortie en r3, où elle écrivait l'état. r3 contenait ce qu'y avait laissé l'appelant :
// dans le Dashboard 13604, `this` du gestionnaire de l'« Async Loader » (sub_922A47D8), dont la vtable devenait 2, d'où un
// appel indirect nul à sa destruction au retour de la Game Library (mesure du 2026-11-26).
u32 XamLoaderGetDvdTrayState_entry() { return 0; }

u32 XamSwapDisc_entry(u32 disc_number) {
  // Stub for multi-disc games. Single-disc games (like Blue Dragon's reblue test)
  // don't need this, but the game may look it up dynamically via XexGetProcedureAddress.
  RTKRNL_DEBUG("XamSwapDisc({}) - stub, returning success", (uint32_t)disc_number);
  return X_STATUS_SUCCESS;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamFeatureEnabled, runtime::kernel::xam::XamFeatureEnabled_entry)
RT_EXPORT(__imp__XamGetOnlineSchema, runtime::kernel::xam::XamGetOnlineSchema_entry)
RT_EXPORT(__imp__XamFormatDateString, runtime::kernel::xam::XamFormatDateString_entry)
RT_EXPORT(__imp__XamFormatTimeString, runtime::kernel::xam::XamFormatTimeString_entry)
RT_EXPORT(__imp__XamBuildResourceLocator, runtime::kernel::xam::XamBuildResourceLocator_entry)
RT_EXPORT(__imp__XamBuildGamercardResourceLocator,
           runtime::kernel::xam::XamBuildGamercardResourceLocator_entry)
RT_EXPORT(__imp__XamBuildSharedSystemResourceLocator,
           runtime::kernel::xam::XamBuildSharedSystemResourceLocator_entry)
RT_EXPORT(__imp__XamBuildLegacySystemResourceLocator,
           runtime::kernel::xam::XamBuildLegacySystemResourceLocator_entry)
RT_EXPORT(__imp__XamBuildXamResourceLocator, runtime::kernel::xam::XamBuildXamResourceLocator_entry)
RT_EXPORT(__imp__XamGetSystemVersion, runtime::kernel::xam::XamGetSystemVersion_entry)
RT_EXPORT(__imp__XCustomRegisterDynamicActions,
           runtime::kernel::xam::XCustomRegisterDynamicActions_entry)
RT_EXPORT(__imp__XGetAVPack, runtime::kernel::xam::XGetAVPack_entry)
RT_EXPORT(__imp__XGetGameRegion, runtime::kernel::xam::XGetGameRegion_entry)
RT_EXPORT(__imp__XGetLanguage, runtime::kernel::xam::XGetLanguage_entry)
RT_EXPORT(__imp__XamGetCurrentTitleId, runtime::kernel::xam::XamGetCurrentTitleId_entry)
RT_EXPORT(__imp__XamGetExecutionId, runtime::kernel::xam::XamGetExecutionId_entry)
RT_EXPORT(__imp__XamLoaderSetLaunchData, runtime::kernel::xam::XamLoaderSetLaunchData_entry)
RT_EXPORT(__imp__XamLoaderGetLaunchDataSize, runtime::kernel::xam::XamLoaderGetLaunchDataSize_entry)
RT_EXPORT(__imp__XamLoaderGetLaunchData, runtime::kernel::xam::XamLoaderGetLaunchData_entry)
RT_EXPORT(__imp__XamLoaderLaunchTitle, runtime::kernel::xam::XamLoaderLaunchTitle_entry)
RT_EXPORT(__imp__XamLoaderTerminateTitle, runtime::kernel::xam::XamLoaderTerminateTitle_entry)
RT_EXPORT(__imp__XamAlloc, runtime::kernel::xam::XamAlloc_entry)
RT_EXPORT(__imp__XamFree, runtime::kernel::xam::XamFree_entry)
RT_EXPORT(__imp__XamQueryLiveHiveW, runtime::kernel::xam::XamQueryLiveHiveW_entry)
RT_EXPORT(__imp__XamLoaderGetDvdTrayState, runtime::kernel::xam::XamLoaderGetDvdTrayState_entry)
RT_EXPORT(__imp__XamSwapDisc, runtime::kernel::xam::XamSwapDisc_entry)
