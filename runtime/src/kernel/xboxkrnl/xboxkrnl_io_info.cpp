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

#include <runtime/filesystem/device.h>
#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/memory.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/info/file.h>
#include <runtime/system/info/volume.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/util/string_utils.h>
#include <runtime/system/xevent.h>
#include <runtime/system/xfile.h>
#include <runtime/system/xiocompletion.h>
#include <runtime/system/xsymboliclink.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>
#include <runtime/thread/mutex.h>

namespace runtime::kernel::xboxkrnl {
using namespace runtime::system;

static bool IsValidPath(const std::string_view s, bool is_pattern) {
  // TODO(gibbed): validate path components individually.
  bool got_asterisk = false;
  for (const auto& c : s) {
    if (c <= 31 || c >= 127) {
      return false;
    }
    if (got_asterisk) {
      if (c != '.') {
        return false;
      }
      got_asterisk = false;
    }
    switch (c) {
      case '"':
      case '+':
      case ',':
      case ';':
      case '<':
      case '=':
      case '>':
      case '|': {
        return false;
      }
      case '*': {
        if (!is_pattern) {
          return false;
        }
        got_asterisk = true;
        break;
      }
      case '?': {
        if (!is_pattern) {
          return false;
        }
        break;
      }
      default: {
        break;
      }
    }
  }
  return true;
}

uint32_t GetQueryFileInfoMinimumLength(uint32_t info_class) {
  switch (info_class) {
    case XFileInternalInformation:
      return sizeof(X_FILE_INTERNAL_INFORMATION);
    case XFilePositionInformation:
      return sizeof(X_FILE_POSITION_INFORMATION);
    case XFileXctdCompressionInformation:
      return sizeof(X_FILE_XCTD_COMPRESSION_INFORMATION);
    case XFileNetworkOpenInformation:
      return sizeof(X_FILE_NETWORK_OPEN_INFORMATION);
    // TODO(gibbed): structures to get the size of.
    case XFileModeInformation:
    case XFileAlignmentInformation:
    case XFileSectorInformation:
    case XFileIoPriorityInformation:
      return 4;
    case XFileNameInformation:
    case XFileAllocationInformation:
      return 8;
    case XFileBasicInformation:
      return 40;
    default:
      return 0;
  }
}

u32 NtQueryInformationFile_entry(u32 file_handle, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block_ptr,
                                 mapped_void info_ptr, u32 info_length, u32 info_class) {
  uint32_t minimum_length = GetQueryFileInfoMinimumLength(info_class);
  if (!minimum_length) {
    return X_STATUS_INVALID_INFO_CLASS;
  }

  if (info_length < minimum_length) {
    return X_STATUS_INFO_LENGTH_MISMATCH;
  }

  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    return X_STATUS_INVALID_HANDLE;
  }

  info_ptr.Zero(info_length);

  X_STATUS status = X_STATUS_SUCCESS;
  uint32_t out_length;

  switch (info_class) {
    case XFileInternalInformation: {
      // Internal unique file pointer. Not sure why anyone would want this.
      // TODO(benvanik): use pointer to fs::entry?
      auto info = info_ptr.as<X_FILE_INTERNAL_INFORMATION*>();
      info->index_number = runtime::memory::hash_combine(0, file->path());
      out_length = sizeof(*info);
      break;
    }
    case XFilePositionInformation: {
      auto info = info_ptr.as<X_FILE_POSITION_INFORMATION*>();
      info->current_byte_offset = file->position();
      out_length = sizeof(*info);
      break;
    }
    case XFileSectorInformation: {
      RTKRNL_DEBUG("Stub XFileSectorInformation!");
      auto info = info_ptr.as<uint32_t*>();
      size_t fname_hash = runtime::memory::hash_combine(82589933LL, file->path());
      *info = static_cast<uint32_t>(fname_hash ^ (fname_hash >> 32));
      out_length = sizeof(uint32_t);
      break;
    }
    case XFileXctdCompressionInformation: {
      RTKRNL_ERROR(
          "NtQueryInformationFile(XFileXctdCompressionInformation) "
          "unimplemented");
      // Files that are XCTD compressed begin with the magic 0x0FF512ED but we
      // shouldn't detect this that way. There's probably a flag somewhere
      // (attributes?) that defines if it's compressed or not.
      status = X_STATUS_INVALID_PARAMETER;
      out_length = 0;
      break;
    };
    case XFileNetworkOpenInformation: {
      // Make sure we're working with up-to-date information, just in case the
      // file size has changed via something other than NtSetInfoFile
      // (eg. seems NtWriteFile might extend the file in some cases)
      file->entry()->update();

      auto info = info_ptr.as<X_FILE_NETWORK_OPEN_INFORMATION*>();
      info->creation_time = file->entry()->create_timestamp();
      info->last_access_time = file->entry()->access_timestamp();
      info->last_write_time = file->entry()->write_timestamp();
      info->change_time = file->entry()->write_timestamp();
      info->allocation_size = file->entry()->allocation_size();
      info->end_of_file = file->entry()->size();
      info->attributes = file->entry()->attributes();
      out_length = sizeof(*info);
      break;
    }
    case XFileBasicInformation: {
      file->entry()->update();

      auto info = info_ptr.as<X_FILE_BASIC_INFORMATION*>();
      info->creation_time = file->entry()->create_timestamp();
      info->last_access_time = file->entry()->access_timestamp();
      info->last_write_time = file->entry()->write_timestamp();
      info->change_time = file->entry()->write_timestamp();
      info->attributes = file->entry()->attributes();
      out_length = sizeof(*info);
      break;
    }
    case XFileAlignmentInformation: {
      // Requested by XMountUtilityDrive XAM-task
      auto info = info_ptr.as<uint32_t*>();
      *info = 0;  // FILE_BYTE_ALIGNMENT?
      out_length = sizeof(*info);
      break;
    }
    case XFileAllocationInformation: {
      file->entry()->update();
      auto info = info_ptr.as<X_FILE_ALLOCATION_INFORMATION*>();
      info->allocation_size = file->entry()->allocation_size();
      out_length = sizeof(*info);
      break;
    }
    default:
      // Name, mode, I/O priority: layout or value unknown, no caller seen.
      RTKRNL_WARN("NtQueryInformationFile: class {} refused", info_class);
      status = X_STATUS_INVALID_PARAMETER;
      out_length = 0;
      break;
  }

  if (io_status_block_ptr) {
    io_status_block_ptr->status = status;
    io_status_block_ptr->information = out_length;
  }

  return status;
}

uint32_t GetSetFileInfoMinimumLength(uint32_t info_class) {
  switch (info_class) {
    case XFileRenameInformation:
      return sizeof(X_FILE_RENAME_INFORMATION);
    case XFileDispositionInformation:
      return sizeof(X_FILE_DISPOSITION_INFORMATION);
    case XFilePositionInformation:
      return sizeof(X_FILE_POSITION_INFORMATION);
    case XFileCompletionInformation:
      return sizeof(X_FILE_COMPLETION_INFORMATION);
    case XFileAllocationInformation:
      return sizeof(X_FILE_ALLOCATION_INFORMATION);
    case XFileEndOfFileInformation:
      return sizeof(X_FILE_END_OF_FILE_INFORMATION);
    // TODO(gibbed): structures to get the size of.
    case XFileModeInformation:
    case XFileIoPriorityInformation:
      return 4;
    case XFileMountPartitionInformation:
      return 8;
    case XFileLinkInformation:
      return 16;
    case XFileBasicInformation:
      return 40;
    case XFileMountPartitionsInformation:
      return 152;
    default:
      return 0;
  }
}

u32 NtSetInformationFile_entry(u32 file_handle, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                               mapped_void info_ptr, u32 info_length, u32 info_class) {
  uint32_t minimum_length = GetSetFileInfoMinimumLength(info_class);
  if (!minimum_length) {
    return X_STATUS_INVALID_INFO_CLASS;
  }

  if (info_length < minimum_length) {
    return X_STATUS_INFO_LENGTH_MISMATCH;
  }

  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    return X_STATUS_INVALID_HANDLE;
  }

  X_STATUS result = X_STATUS_SUCCESS;
  uint32_t out_length;

  switch (info_class) {
    case XFileBasicInformation: {
      auto info = info_ptr.as<X_FILE_BASIC_INFORMATION*>();

      bool basic_result = true;
      if (info->creation_time) {
        basic_result &= file->entry()->SetCreateTimestamp(info->creation_time);
      }

      if (info->last_access_time) {
        basic_result &= file->entry()->SetAccessTimestamp(info->last_access_time);
      }

      if (info->last_write_time) {
        basic_result &= file->entry()->SetWriteTimestamp(info->last_write_time);
      }

      // 0 = attributs inchangés (XAM 818540C0 ne pose que les dates) ; le bit répertoire appartient au système de fichiers.
      if (info->attributes) {
        const uint32_t directory =
            file->entry()->attributes() & runtime::filesystem::kFileAttributeDirectory;
        basic_result &= file->entry()->SetAttributes(info->attributes | directory);
      }
      if (!basic_result) {
        result = X_STATUS_UNSUCCESSFUL;
      }

      out_length = sizeof(*info);
      break;
    }
    case XFileDispositionInformation: {
      auto info = info_ptr.as<X_FILE_DISPOSITION_INFORMATION*>();
      bool delete_on_close = info->delete_file ? true : false;
      result = file->entry()->SetForDeletion(delete_on_close);
      out_length = 0;
      RTKRNL_DEBUG("NtSetInformationFile set deleting flag for {} on close to: {} -> {:08X}", file->name(),
                    delete_on_close, uint32_t(result));
      break;
    }
    case XFilePositionInformation: {
      auto info = info_ptr.as<X_FILE_POSITION_INFORMATION*>();
      file->set_position(info->current_byte_offset);
      out_length = sizeof(*info);
      break;
    }
    case XFileRenameInformation: {
      auto info = info_ptr.as<X_FILE_RENAME_INFORMATION*>();
      auto target_path = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), &info->ansi_string);
      if (!IsValidPath(target_path, false)) {
        return X_STATUS_OBJECT_NAME_INVALID;
      }

      runtime::filesystem::Entry* root_entry = nullptr;
      if (info->root_dir_handle && info->root_dir_handle != 0xFFFFFFFD) {  // ObDosDevices
        auto root_file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(info->root_dir_handle);
        if (!root_file) {
          return X_STATUS_INVALID_HANDLE;
        }
        root_entry = root_file->entry();
      }

      result = RT_KERNEL_FS()->RenameEntry(file->entry(), root_entry, target_path,
                                           info->replace_existing != 0);
      out_length = sizeof(*info);
      break;
    }
    case XFileAllocationInformation: {
      auto info = info_ptr.as<X_FILE_ALLOCATION_INFORMATION*>();
      result = file->SetAllocation(info->allocation_size);
      out_length = sizeof(*info);

      // Update the file entry information.
      file->entry()->update();
      break;
    }
    case XFileEndOfFileInformation: {
      auto info = info_ptr.as<X_FILE_END_OF_FILE_INFORMATION*>();
      result = file->SetLength(info->end_of_file);
      out_length = sizeof(*info);

      // Update the files runtime::filesystem::Entry information
      file->entry()->update();
      break;
    }
    case XFileCompletionInformation: {
      // Info contains IO Completion handle and completion key
      auto info = info_ptr.as<X_FILE_COMPLETION_INFORMATION*>();
      auto handle = uint32_t(info->handle);
      auto key = uint32_t(info->key);
      out_length = sizeof(*info);
      auto port = RT_KERNEL_OBJECTS()->LookupObject<XIOCompletion>(handle);
      if (!port) {
        result = X_STATUS_INVALID_HANDLE;
      } else {
        file->RegisterIOCompletionPort(key, port);
      }
      break;
    }
    case XFileModeInformation:
    case XFileIoPriorityInformation:
      // Caching and scheduling hints: nothing to do on the host.
      out_length = 0;
      break;
    default:
      // Hard links, partition mounts: refused as by a file system without them, not reported as done.
      RTKRNL_WARN("NtSetInformationFile: class {} refused", info_class);
      result = X_STATUS_INVALID_PARAMETER;
      out_length = 0;
      break;
  }

  if (io_status_block) {
    io_status_block->status = result;
    io_status_block->information = out_length;
  }

  return result;
}

uint32_t GetQueryVolumeInfoMinimumLength(uint32_t info_class) {
  switch (info_class) {
    case XFileFsVolumeInformation:
      return sizeof(X_FILE_FS_VOLUME_INFORMATION);
    case XFileFsSizeInformation:
      return sizeof(X_FILE_FS_SIZE_INFORMATION);
    case XFileFsDeviceInformation:
      return sizeof(X_FILE_FS_DEVICE_INFORMATION);
    case XFileFsAttributeInformation:
      return sizeof(X_FILE_FS_ATTRIBUTE_INFORMATION);
    default:
      RTKRNL_WARN("Unimplemented Info Class: 0x{:08x}", info_class);
      return 0;
  }
}

u32 NtQueryVolumeInformationFile_entry(u32 file_handle,
                                       ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block_ptr,
                                       mapped_void info_ptr, u32 info_length, u32 info_class) {
  uint32_t minimum_length = GetQueryVolumeInfoMinimumLength(info_class);
  if (!minimum_length) {
    return X_STATUS_INVALID_INFO_CLASS;
  }

  if (info_length < minimum_length) {
    return X_STATUS_INFO_LENGTH_MISMATCH;
  }

  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    return X_STATUS_INVALID_HANDLE;
  }

  info_ptr.Zero(info_length);

  X_STATUS status = X_STATUS_SUCCESS;
  uint32_t out_length;

  switch (info_class) {
    case XFileFsVolumeInformation: {
      auto info = info_ptr.as<X_FILE_FS_VOLUME_INFORMATION*>();
      info->creation_time = 0;
      info->serial_number = 0;  // set for FATX, but we don't do that currently
      info->supports_objects = 0;
      info->label_length = 0;
      out_length = offsetof(X_FILE_FS_VOLUME_INFORMATION, label);
      break;
    }
    case XFileFsSizeInformation: {
      auto device = file->device();
      auto info = info_ptr.as<X_FILE_FS_SIZE_INFORMATION*>();
      info->total_allocation_units = device->total_allocation_units();
      info->available_allocation_units = device->available_allocation_units();
      info->sectors_per_allocation_unit = device->sectors_per_allocation_unit();
      info->bytes_per_sector = device->bytes_per_sector();
      // TODO(gibbed): sanity check, XCTD userland code seems to require this.
      assert_true(info->bytes_per_sector == 0x200);
      out_length = sizeof(*info);
      break;
    }
    case XFileFsAttributeInformation: {
      auto device = file->device();
      const auto& name = device->name();
      auto info = info_ptr.as<X_FILE_FS_ATTRIBUTE_INFORMATION*>();
      info->attributes = device->attributes();
      info->component_name_max_length = device->component_name_max_length();
      info->name_length = uint32_t(name.size());
      if (info_length >= 12 + name.size()) {
        std::memcpy(info->name, name.data(), name.size());
        out_length = offsetof(X_FILE_FS_ATTRIBUTE_INFORMATION, name) + info->name_length;
      } else {
        status = X_STATUS_BUFFER_OVERFLOW;
        out_length = offsetof(X_FILE_FS_ATTRIBUTE_INFORMATION, name);
      }
      break;
    }
    case XFileFsDeviceInformation: {
      auto info = info_ptr.as<X_FILE_FS_DEVICE_INFORMATION*>();
      RTKRNL_WARN("Stub XFileFsDeviceInformation!");
      info->device_type = FILE_DEVICE_UNKNOWN;
      info->characteristics = 0;
      out_length = sizeof(X_FILE_FS_DEVICE_INFORMATION);
      break;
    }
    default: {
      // Unsupported, for now.
      assert_always();
      out_length = 0;
      break;
    }
  }

  if (io_status_block_ptr) {
    io_status_block_ptr->status = status;
    io_status_block_ptr->information = out_length;
  }

  return status;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__NtQueryInformationFile, runtime::kernel::xboxkrnl::NtQueryInformationFile_entry)
RT_EXPORT(__imp__NtSetInformationFile, runtime::kernel::xboxkrnl::NtSetInformationFile_entry)
RT_EXPORT(__imp__NtQueryVolumeInformationFile,
           runtime::kernel::xboxkrnl::NtQueryVolumeInformationFile_entry)
