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

#include <runtime/cvar.h>
#include <runtime/filesystem/devices/host_path_entry.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/string.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xam/content_device.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xtypes.h>

RTCVAR_DEFINE_UINT32(license_mask, 0, "Kernel", "Set license mask for activated content");

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

u32 XamContentGetLicenseMask_entry(mapped_u32 mask_ptr, mapped_void overlapped_ptr) {
  // Each bit in the mask represents a granted license. Available licenses
  // seems to vary from game to game, but most appear to use bit 0 to indicate
  // if the game is purchased or not.
  *mask_ptr = RTCVAR_GET(license_mask);

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(),
                                                    X_ERROR_SUCCESS);
    return X_ERROR_IO_PENDING;
  } else {
    return X_ERROR_SUCCESS;
  }
}

u32 XamContentResolve_entry(u32 user_index, mapped_void content_data_ptr, mapped_void buffer_ptr,
                            u32 buffer_size, u32 unk1, u32 unk2, u32 unk3) {
  auto content_data = content_data_ptr.as<XCONTENT_DATA*>();

  // Result of buffer_ptr is sent to RtlInitAnsiString.
  // buffer_size is usually 260 (max path).
  // Games expect zero if resolve was successful.
  assert_always();
  RTKRNL_WARN("XamContentResolve unimplemented!");
  return X_ERROR_NOT_FOUND;
}

// https://github.com/MrColdbird/gameservice/blob/master/ContentManager.cpp
// https://github.com/LestaD/SourceEngine2007/blob/master/se2007/engine/xboxsystem.cpp#L499
u32 XamContentCreateEnumerator_entry(u32 user_index, u32 device_id, u32 content_type,
                                     u32 content_flags, u32 items_per_enumerate,
                                     mapped_u32 buffer_size_ptr, mapped_u32 handle_out) {
  assert_not_null(handle_out);

  auto device_info = device_id == 0 ? nullptr : GetDummyDeviceInfo(device_id);
  if ((device_id && device_info == nullptr) || !handle_out) {
    if (buffer_size_ptr) {
      *buffer_size_ptr = 0;
    }
    return X_E_INVALIDARG;
  }

  if (buffer_size_ptr) {
    *buffer_size_ptr = sizeof(XCONTENT_DATA) * items_per_enumerate;
  }

  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();

  auto e = make_object<XStaticEnumerator<XCONTENT_DATA>>(RT_KERNEL_STATE(), items_per_enumerate);
  auto result = e->Initialize(0xFF, 0xFE, 0x20005, 0x20007, 0);
  if (XFAILED(result)) {
    return result;
  }

  if (!device_info || device_info->device_id == DummyDeviceId::HDD) {
    // Enumerate user-specific content
    auto content_datas = RT_KERNEL_STATE()->content_manager()->ListContent(
        static_cast<uint32_t>(DummyDeviceId::HDD), xuid, XContentType(uint32_t(content_type)));
    for (const auto& content_data : content_datas) {
      auto item = e->AppendItem();
      *item = content_data;
    }

    // Also enumerate common content (xuid=0)
    if (xuid != 0) {
      auto common_datas = RT_KERNEL_STATE()->content_manager()->ListContent(
          static_cast<uint32_t>(DummyDeviceId::HDD), 0, XContentType(uint32_t(content_type)));
      for (const auto& content_data : common_datas) {
        auto item = e->AppendItem();
        *item = content_data;
      }
    }
  }

  if (!device_info || device_info->device_id == DummyDeviceId::ODD) {
    // TODO(gibbed): disc drive content
  }

  RTKRNL_DEBUG("XamContentCreateEnumerator: added {} items to enumerator", e->item_count());

  *handle_out = e->handle();
  return X_ERROR_SUCCESS;
}

enum class kDispositionState : uint32_t { Unknown = 0, Create = 1, Open = 2 };

u32 xeXamContentCreate(u32 user_index, mapped_string root_name, mapped_void content_data_ptr,
                       u32 content_data_size, u32 flags, mapped_u32 disposition_ptr,
                       mapped_u32 license_mask_ptr, u32 cache_size, u64 content_size,
                       mapped_void overlapped_ptr) {
  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();

  XCONTENT_AGGREGATE_DATA content_data;
  if (content_data_size == sizeof(XCONTENT_DATA)) {
    content_data = *content_data_ptr.as<XCONTENT_DATA*>();
  } else if (content_data_size == sizeof(XCONTENT_AGGREGATE_DATA)) {
    content_data = *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>();
  } else {
    assert_always();
    return X_ERROR_INVALID_PARAMETER;
  }

  if (content_data.content_type == XContentType::kMarketplaceContent) {
    xuid = 0;
  }

  auto content_manager = RT_KERNEL_STATE()->content_manager();

  if (overlapped_ptr && disposition_ptr) {
    *disposition_ptr = 0;
  }

  auto run = [content_manager, xuid, root_name = std::string(root_name.value()), flags, content_data,
              disposition_ptr,
              license_mask_ptr](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    X_RESULT result = X_ERROR_INVALID_PARAMETER;
    kDispositionState disposition = kDispositionState::Unknown;
    switch (flags & 0xF) {
      case 1:  // CREATE_NEW
               // Fail if exists.
        if (content_manager->ContentExists(xuid, content_data)) {
          result = X_ERROR_ALREADY_EXISTS;
        } else {
          disposition = kDispositionState::Create;
        }
        break;
      case 2:  // CREATE_ALWAYS
               // Overwrite existing, if any.
        // Close any existing mount under this root name first.
        // Games may reuse the same root without explicitly closing.
        content_manager->CloseContent(root_name);
        if (content_manager->ContentExists(xuid, content_data) &&
            content_manager->DeleteContent(xuid, content_data) != X_ERROR_SUCCESS) {
          result = X_ERROR_ACCESS_DENIED;
          break;
        }
        disposition = kDispositionState::Create;
        break;
      case 3:  // OPEN_EXISTING
               // Open only if exists.
        if (!content_manager->ContentExists(xuid, content_data)) {
          result = X_ERROR_PATH_NOT_FOUND;
        } else {
          disposition = kDispositionState::Open;
        }
        break;
      case 4:  // OPEN_ALWAYS
               // Create if needed.
        if (!content_manager->ContentExists(xuid, content_data)) {
          disposition = kDispositionState::Create;
        } else {
          disposition = kDispositionState::Open;
        }
        break;
      case 5:  // TRUNCATE_EXISTING
               // Fail if doesn't exist, if does exist delete and recreate.
        if (!content_manager->ContentExists(xuid, content_data)) {
          result = X_ERROR_PATH_NOT_FOUND;
        } else {
          content_manager->CloseContent(root_name);
          if (content_manager->DeleteContent(xuid, content_data) != X_ERROR_SUCCESS) {
            result = X_ERROR_ACCESS_DENIED;
          } else {
            disposition = kDispositionState::Create;
          }
        }
        break;
      default:
        assert_unhandled_case(flags & 0xF);
        break;
    }

    uint32_t content_license = 0;
    if (disposition == kDispositionState::Create) {
      result = content_manager->CreateContent(root_name, xuid, content_data);
      if (result == X_ERROR_SUCCESS) {
        content_manager->WriteContentHeaderFile(xuid, content_data);
      }
    } else if (disposition == kDispositionState::Open) {
      result = content_manager->OpenContent(root_name, xuid, content_data, content_license);
    }

    if (license_mask_ptr && result == X_ERROR_SUCCESS) {
      *license_mask_ptr = content_license;
    }

    if (disposition_ptr) {
      *disposition_ptr = static_cast<uint32_t>(disposition);
    }

    extended_error = X_HRESULT_FROM_WIN32(result);
    length = static_cast<uint32_t>(disposition);
    return result;
  };

  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    return run(extended_error, length);
  } else {
    RT_KERNEL_STATE()->CompleteOverlappedDeferredEx(run, overlapped_ptr.guest_address());
    return X_ERROR_IO_PENDING;
  }
}

u32 XamContentCreateEx_entry(u32 user_index, mapped_string root_name, mapped_void content_data_ptr,
                             u32 flags, mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                             u32 cache_size, u64 content_size, mapped_void overlapped_ptr) {
  return xeXamContentCreate(user_index, root_name, content_data_ptr, sizeof(XCONTENT_DATA), flags,
                            disposition_ptr, license_mask_ptr, cache_size, content_size,
                            overlapped_ptr);
}

u32 XamContentCreate_entry(u32 user_index, mapped_string root_name, mapped_void content_data_ptr,
                           u32 flags, mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                           mapped_void overlapped_ptr) {
  return xeXamContentCreate(user_index, root_name, content_data_ptr, sizeof(XCONTENT_DATA), flags,
                            disposition_ptr, license_mask_ptr, 0, 0, overlapped_ptr);
}

u32 XamContentCreateInternal_entry(mapped_string root_name, mapped_void content_data_ptr, u32 flags,
                                   mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                                   u32 cache_size, u64 content_size, mapped_void overlapped_ptr) {
  return xeXamContentCreate(0xFE, root_name, content_data_ptr, sizeof(XCONTENT_AGGREGATE_DATA),
                            flags, disposition_ptr, license_mask_ptr, cache_size, content_size,
                            overlapped_ptr);
}

u32 XamContentOpenFile_entry(u32 user_index, mapped_string root_name, mapped_string path, u32 flags,
                             mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                             mapped_void overlapped_ptr) {
  // Arguments assumed based on XamContentCreate: mounts the STFS package at `path` (e.g. "game:\\Database.xmplr")
  // under `root_name:`.
  const std::string root(root_name.value());
  const std::string guest_path(path.value());
  auto run = [root, guest_path](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    X_RESULT result = X_ERROR_FILE_NOT_FOUND;
    auto* entry = RT_KERNEL_STATE()->file_system()->ResolvePath(guest_path);
    if (auto* host_entry = dynamic_cast<runtime::filesystem::HostPathEntry*>(entry)) {
      result = RT_KERNEL_STATE()->content_manager()->OpenContentFile(root, host_entry->host_path());
    }
    RTKRNL_DEBUG("XamContentOpenFile({}, {}) -> {:08X}", root, guest_path, static_cast<uint32_t>(result));
    extended_error = X_HRESULT_FROM_WIN32(result);
    length = 0;
    return result;
  };
  if (disposition_ptr) {
    *disposition_ptr = 0;
  }
  if (license_mask_ptr) {
    *license_mask_ptr = 0;
  }
  if (!overlapped_ptr) {
    uint32_t extended_error, length;
    return run(extended_error, length);
  }
  RT_KERNEL_STATE()->CompleteOverlappedDeferredEx(run, overlapped_ptr.guest_address());
  return X_ERROR_IO_PENDING;
}

u32 XamContentFlush_entry(mapped_string root_name, mapped_void overlapped_ptr) {
  X_RESULT result = X_ERROR_SUCCESS;
  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentClose_entry(mapped_string root_name, mapped_void overlapped_ptr) {
  // Closes a previously opened root from XamContentCreate*.
  auto result = RT_KERNEL_STATE()->content_manager()->CloseContent(root_name.value());

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentGetCreator_entry(u32 user_index, mapped_void content_data_ptr,
                               mapped_u32 is_creator_ptr, mapped_u64 creator_xuid_ptr,
                               mapped_void overlapped_ptr) {
  auto result = X_ERROR_SUCCESS;

  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  bool content_exists = RT_KERNEL_STATE()->content_manager()->ContentExists(xuid, content_data);

  if (content_exists) {
    if (content_data.content_type == XContentType::kSavedGame) {
      // User always creates saves.
      *is_creator_ptr = 1;
      if (creator_xuid_ptr) {
        *creator_xuid_ptr = xuid;
      }
    } else {
      *is_creator_ptr = 0;
      if (creator_xuid_ptr) {
        *creator_xuid_ptr = 0;
      }
    }
  } else {
    result = X_ERROR_PATH_NOT_FOUND;
  }

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentGetThumbnail_entry(u32 user_index, mapped_void content_data_ptr,
                                 mapped_void buffer_ptr, mapped_u32 buffer_size_ptr,
                                 mapped_void overlapped_ptr) {
  assert_not_null(buffer_size_ptr);
  uint32_t buffer_size = *buffer_size_ptr;
  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  // Get thumbnail (if it exists).
  std::vector<uint8_t> buffer;
  auto result =
      RT_KERNEL_STATE()->content_manager()->GetContentThumbnail(xuid, content_data, &buffer);

  *buffer_size_ptr = uint32_t(buffer.size());

  if (result == X_ERROR_SUCCESS) {
    // Write data, if we were given a pointer.
    // This may have just been a size query.
    if (buffer_ptr) {
      if (buffer_size < buffer.size()) {
        // Dest buffer too small.
        result = X_ERROR_INSUFFICIENT_BUFFER;
      } else {
        // Copy data.
        std::memcpy((uint8_t*)buffer_ptr, buffer.data(), buffer.size());
      }
    }
  }

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentSetThumbnail_entry(u32 user_index, mapped_void content_data_ptr,
                                 mapped_void buffer_ptr, u32 buffer_size,
                                 mapped_void overlapped_ptr) {
  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  // Buffer is PNG data.
  auto buffer = std::vector<uint8_t>((uint8_t*)buffer_ptr, (uint8_t*)buffer_ptr + buffer_size);
  auto result = RT_KERNEL_STATE()->content_manager()->SetContentThumbnail(xuid, content_data,
                                                                           std::move(buffer));

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentDelete_entry(u32 user_index, mapped_void content_data_ptr,
                           mapped_void overlapped_ptr) {
  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_DATA*>();

  auto result = RT_KERNEL_STATE()->content_manager()->DeleteContent(xuid, content_data);

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

u32 XamContentDeleteInternal_entry(mapped_void content_data_ptr, mapped_void overlapped_ptr) {
  // INFO: Analysis of xam.xex shows that "internal" functions are wrappers with
  // 0xFE as user_index
  uint64_t xuid = RT_KERNEL_STATE()->user_profile()->xuid();
  XCONTENT_AGGREGATE_DATA content_data = *content_data_ptr.as<XCONTENT_AGGREGATE_DATA*>();

  auto result = RT_KERNEL_STATE()->content_manager()->DeleteContent(xuid, content_data);

  if (overlapped_ptr) {
    RT_KERNEL_STATE()->CompleteOverlappedImmediate(overlapped_ptr.guest_address(), result);
    return X_ERROR_IO_PENDING;
  } else {
    return result;
  }
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamContentGetLicenseMask, runtime::kernel::xam::XamContentGetLicenseMask_entry)
RT_EXPORT(__imp__XamContentResolve, runtime::kernel::xam::XamContentResolve_entry)
RT_EXPORT(__imp__XamContentCreateEnumerator, runtime::kernel::xam::XamContentCreateEnumerator_entry)
RT_EXPORT(__imp__XamContentCreateEx, runtime::kernel::xam::XamContentCreateEx_entry)
RT_EXPORT(__imp__XamContentCreate, runtime::kernel::xam::XamContentCreate_entry)
RT_EXPORT(__imp__XamContentCreateInternal, runtime::kernel::xam::XamContentCreateInternal_entry)
RT_EXPORT(__imp__XamContentOpenFile, runtime::kernel::xam::XamContentOpenFile_entry)
RT_EXPORT(__imp__XamContentFlush, runtime::kernel::xam::XamContentFlush_entry)
RT_EXPORT(__imp__XamContentClose, runtime::kernel::xam::XamContentClose_entry)
RT_EXPORT(__imp__XamContentGetCreator, runtime::kernel::xam::XamContentGetCreator_entry)
RT_EXPORT(__imp__XamContentGetThumbnail, runtime::kernel::xam::XamContentGetThumbnail_entry)
RT_EXPORT(__imp__XamContentSetThumbnail, runtime::kernel::xam::XamContentSetThumbnail_entry)
RT_EXPORT(__imp__XamContentDelete, runtime::kernel::xam::XamContentDelete_entry)
RT_EXPORT(__imp__XamContentDeleteInternal, runtime::kernel::xam::XamContentDeleteInternal_entry)

RT_EXPORT_STUB(__imp__XamContentClosePackageFile);
RT_EXPORT_STUB(__imp__XamContentCopyInternal);
RT_EXPORT_STUB(__imp__XamContentCreateAndMountPackage);
RT_EXPORT_STUB(__imp__XamContentCreateEnumeratorInternal);
RT_EXPORT_STUB(__imp__XamContentDismountAndClosePackage);
RT_EXPORT_STUB(__imp__XamContentDuplicateFileHandle);
RT_EXPORT_STUB(__imp__XamContentExistsOnDeviceInternal);
RT_EXPORT_STUB(__imp__XamContentFlushPackage);
RT_EXPORT_STUB(__imp__XamContentGetAttributes);
RT_EXPORT_STUB(__imp__XamContentGetAttributesInternal);
RT_EXPORT_STUB(__imp__XamContentGetHeaderInternal);
RT_EXPORT_STUB(__imp__XamContentGetLocalizedString);
RT_EXPORT_STUB(__imp__XamContentGetMetaDataInternal);
RT_EXPORT_STUB(__imp__XamContentGetMountedPackageByRootName);
RT_EXPORT_STUB(__imp__XamContentGetOnlineCreator);
RT_EXPORT_STUB(__imp__XamContentInstall);
RT_EXPORT_STUB(__imp__XamContentInstallInternal);
RT_EXPORT_STUB(__imp__XamContentIsGameInstalledToHDD);
RT_EXPORT_STUB(__imp__XamContentLaunchImage);
RT_EXPORT_STUB(__imp__XamContentLaunchImageFromFileInternal);
RT_EXPORT_STUB(__imp__XamContentLaunchImageInternal);
RT_EXPORT_STUB(__imp__XamContentLaunchImageInternalEx);
RT_EXPORT_STUB(__imp__XamContentLockUnlockPackageHeaders);
RT_EXPORT_STUB(__imp__XamContentMountInstalledGame);
RT_EXPORT_STUB(__imp__XamContentMountPackage);
RT_EXPORT_STUB(__imp__XamContentMoveInternal);
RT_EXPORT_STUB(__imp__XamContentOpenFileInternal);
RT_EXPORT_STUB(__imp__XamContentOpenPackageFile);
RT_EXPORT_STUB(__imp__XamContentQueryLicenseInternal);
RT_EXPORT_STUB(__imp__XamContentRegisterChangeCallback);
RT_EXPORT_STUB(__imp__XamContentResolveInternal);
RT_EXPORT_STUB(__imp__XamContentSetAttributes);
RT_EXPORT_STUB(__imp__XamContentSetMediaMetaDataInternal);
RT_EXPORT_STUB(__imp__XamContentSetThumbnailInternal);
RT_EXPORT_STUB(__imp__XamContentWritePackageHeader);
