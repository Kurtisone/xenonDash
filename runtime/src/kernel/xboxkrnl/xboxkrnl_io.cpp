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

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <execinfo.h>
#include <cstring>

#include <runtime/chrono/clock.h>
#include <runtime/filesystem/device.h>
#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/memory.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/info/file.h>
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

static bool IoTrace() {   // diagnostic des fichiers ; lu une fois : ces fonctions sont appelees a chaque lecture et ecriture
  static const bool on = std::getenv("XD_IOTRACE") != nullptr;
  return on;
}

struct CreateOptions {
  // https://processhacker.sourceforge.io/doc/ntioapi_8h.html
  static const uint32_t FILE_DIRECTORY_FILE = 0x00000001;
  // Optimization - files access will be sequential, not random.
  static const uint32_t FILE_SEQUENTIAL_ONLY = 0x00000004;
  static const uint32_t FILE_NO_INTERMEDIATE_BUFFERING = 0x00000008;
  static const uint32_t FILE_SYNCHRONOUS_IO_ALERT = 0x00000010;
  static const uint32_t FILE_SYNCHRONOUS_IO_NONALERT = 0x00000020;
  static const uint32_t FILE_NON_DIRECTORY_FILE = 0x00000040;
  static const uint32_t FILE_DELETE_ON_CLOSE = 0x00001000;
  // Optimization - file access will be random, not sequential.
  static const uint32_t FILE_RANDOM_ACCESS = 0x00000800;
};

static bool IsValidPath(const std::string_view s, bool is_pattern) {
  // TODO(gibbed): validate path components individually
  bool got_asterisk = false;
  for (const auto& c : s) {
    if (c <= 31 || c >= 127) {
      return false;
    }
    if (got_asterisk) {
      // * must be followed by a . (*.)
      //
      // 4D530819 has a bug in its game code where it attempts to
      // FindFirstFile() with filters of "Game:\\*_X3.rkv", "Game:\\m*_X3.rkv",
      // and "Game:\\w*_X3.rkv" and will infinite loop if the path filter is
      // allowed.
      if (c != '.') {
        return false;
      }
      got_asterisk = false;
    }
    switch (c) {
      case '"':
      // case '*':
      case '+':
      case ',':
      // case ':':
      // case ';':
      case '<':
      // case '=':
      case '>':
      // case '?':
      case '|': {
        return false;
      }
      case '*': {
        // Pattern-specific (for NtQueryDirectoryFile)
        if (!is_pattern) {
          return false;
        }
        got_asterisk = true;
        break;
      }
      case '?': {
        // Pattern-specific (for NtQueryDirectoryFile)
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

u32 NtCreateFile_entry(mapped_u32 handle_out, u32 desired_access,
                       ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attrs,
                       ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_u64 allocation_size_ptr,
                       u32 file_attributes, u32 share_access, u32 creation_disposition,
                       u32 create_options) {
  // note used. maybe later
  // uint64_t allocation_size = 0;  // is this correct???
  // if (allocation_size_ptr) {
  //  allocation_size = *allocation_size_ptr;
  //}

  if (!object_attrs) {
    // ..? Some games do this. This parameter is not optional.
    return X_STATUS_INVALID_PARAMETER;
  }
  assert_not_null(handle_out);

  auto object_name = RT_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(object_attrs->name_ptr);

  runtime::filesystem::Entry* root_entry = nullptr;

  // Compute path, possibly attrs relative.
  auto target_path = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), object_name);
  RTKRNL_IMPORT_TRACE(
      "NtCreateFile", "path={} access={:#x} attrs={:#x} share={:#x} disp={:#x} options={:#x}",
      target_path, (uint32_t)desired_access, (uint32_t)file_attributes, (uint32_t)share_access,
      (uint32_t)creation_disposition, (uint32_t)create_options);

  // Enforce that the path is ASCII.
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }

  if (object_attrs->root_directory != 0xFFFFFFFD &&  // ObDosDevices
      object_attrs->root_directory != 0) {
    auto root_file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(object_attrs->root_directory);
    if (!root_file) {  // unknown handle, or not a file
      return X_STATUS_INVALID_HANDLE;
    }

    root_entry = root_file->entry();
  }

  // Attempt open (or create).
  runtime::filesystem::File* vfs_file;
  runtime::filesystem::FileAction file_action = runtime::filesystem::FileAction::kDoesNotExist;
  X_STATUS result = RT_KERNEL_FS()->OpenFile(
      root_entry, target_path, runtime::filesystem::FileDisposition((uint32_t)creation_disposition),
      desired_access, (create_options & CreateOptions::FILE_DIRECTORY_FILE) != 0,
      (create_options & CreateOptions::FILE_NON_DIRECTORY_FILE) != 0, &vfs_file, &file_action);
  object_ref<XFile> file = nullptr;

  X_HANDLE handle = X_INVALID_HANDLE_VALUE;
  if (XSUCCEEDED(result)) {
    // If true, desired_access SYNCHRONIZE flag must be set.
    bool synchronous = (create_options & CreateOptions::FILE_SYNCHRONOUS_IO_ALERT) ||
                       (create_options & CreateOptions::FILE_SYNCHRONOUS_IO_NONALERT);
    file = object_ref<XFile>(new XFile(RT_KERNEL_STATE(), vfs_file, synchronous));
    if (create_options & CreateOptions::FILE_DELETE_ON_CLOSE) {
      vfs_file->set_delete_on_close();
    }

    // Handle ref is incremented, so return that.
    handle = file->handle();
  }

  if (io_status_block) {
    io_status_block->status = result;
    io_status_block->information = (uint32_t)file_action;
  }

  *handle_out = handle;
  if (IoTrace()) {   // diagnostic : ouvertures (chemin, resultat, options) ; pile invitee des fichiers vtex
    RTLOG_INFO("[iotrace] NtCreateFile {} -> {:08X} (acces {:X}, disposition {}, options {:X})", target_path, uint32_t(result), uint32_t(desired_access), uint32_t(creation_disposition), uint32_t(create_options));
    static std::atomic<int> opens{0};
    if (target_path.find("vtex") != std::string::npos && opens++ < 6) {
      void* frames[40];
      const int depth = backtrace(frames, 40);
      char** names = backtrace_symbols(frames, depth);
      std::string stack;
      for (int i = 0; i < depth; ++i)
        if (const char* f = names ? std::strstr(names[i], "sub_") : nullptr) stack += std::string(" ") + std::string(f, std::strcspn(f, ") "));
      std::free(names);
      RTLOG_INFO("[iotrace] pile ouverture {} :{}", target_path, stack);
    }
  }
  if (XFAILED(result)) {
    // Games probe loose files before their archives: not finding one is routine.
    // Routine aussi : créer un dossier déjà là, ouvrir une racine de volume comme un fichier (Content1:..6:), et l'accès refusé sur
    // la clé USB (lecture seule voulue) ou la partition du cache web (absente : console hors ligne).
    const bool refused_as_expected =
        result == X_STATUS_ACCESS_DENIED && (target_path.starts_with("\\Device\\Mass0\\") ||
                                             target_path == "\\Device\\Harddisk0\\SystemURLCachePartition");
    if (result == X_STATUS_NO_SUCH_FILE) {
      RTKRNL_DEBUG("[NtCreateFile] not found: path='{}'", target_path);
    } else if (result == X_STATUS_OBJECT_NAME_COLLISION || result == X_STATUS_FILE_IS_A_DIRECTORY || refused_as_expected) {
      RTKRNL_DEBUG("[NtCreateFile] path='{}' -> {:#x}", target_path, result);
    } else {
      RTKRNL_IMPORT_FAIL("NtCreateFile", "path='{}' -> {:#x}", target_path, result);
    }
  } else {
    RTKRNL_IMPORT_RESULT("NtCreateFile", "{:#x} handle={:#x}", result, handle);
  }
  return result;
}

u32 NtOpenFile_entry(mapped_u32 handle_out, u32 desired_access,
                     ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attributes,
                     ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, u32 share_access,
                     u32 open_options) {
  // 6 arguments (share_access en r7, open_options en r8) : open_options était lu dans r7 (runtime 0eec4fa7).
  return NtCreateFile_entry(handle_out, desired_access, object_attributes, io_status_block, nullptr,
                            0, share_access, static_cast<uint32_t>(runtime::filesystem::FileDisposition::kOpen),
                            open_options);
}

// NtDeleteFile(POBJECT_ATTRIBUTES) : supprime l'entrée du système de fichiers virtuel. Les périphériques en lecture seule
// (disque, XEX) refusent ; absent -> STATUS_OBJECT_NAME_NOT_FOUND.
u32 NtDeleteFile_entry(ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attrs) {
  if (!object_attrs) {
    return X_STATUS_INVALID_PARAMETER;
  }
  auto object_name = RT_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(object_attrs->name_ptr);
  auto target_path = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), object_name);
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }
  if (!RT_KERNEL_FS()->ResolvePath(target_path)) {
    return 0xC0000034;  // STATUS_OBJECT_NAME_NOT_FOUND
  }
  return RT_KERNEL_FS()->DeletePath(target_path) ? X_STATUS_SUCCESS : 0xC0000022;  // ACCESS_DENIED
}

// NtSetSystemTime(nouvelle, ancienne) : l'horloge de l'hôte n'est jamais modifiée. L'ancienne valeur est rendue,
// le changement refusé comme sans le privilège SeSystemtimePrivilege (STATUS_PRIVILEGE_NOT_HELD).
u32 NtSetSystemTime_entry(mapped_u64 new_time, mapped_u64 old_time) {
  if (old_time) {
    *old_time = runtime::chrono::Clock::QueryGuestSystemTime();
  }
  return 0xC0000061;
}

// Statut d'erreur NT (bits de sévérité 11) : pas de bloc d'état ni de signalement (runtime a795c933).
static bool IsErrorStatus(X_STATUS status) {
  return (status & 0xC0000000) == 0xC0000000;
}

// An asynchronous handle (FILE_FLAG_OVERLAPPED) reports STATUS_PENDING even though the transfer is already done: the IO status
// block, the event and the APC carry the result. Titles rely on it, buffered or not: Crackdown's save library treats a TRUE
// WriteFile/ReadFile whose GetLastError is not ERROR_IO_PENDING as a failed device (sub_82551778, sub_82551218).
static X_STATUS AsyncCompletionStatus(const XFile* file, bool completed, X_STATUS result) {
  return completed && file && !file->is_synchronous() ? X_STATUS_PENDING : result;
}

u32 NtReadFile_entry(u32 file_handle, u32 event_handle, mapped_void apc_routine_ptr,
                     mapped_void apc_context, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                     mapped_void buffer, u32 buffer_length, mapped_u64 byte_offset_ptr) {
  uint64_t byte_offset = byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : 0;
  // Bits 0-1 de la routine APC = drapeaux (code aligné sur 4), masqués comme la console (amont 4c31c2e9).
  const bool apc_requested = (static_cast<uint32_t>(apc_routine_ptr) & ~3u) != 0;
  RTKRNL_IMPORT_TRACE(
      "NtReadFile",
      "handle={:#x} event={:#x} apc={:#x} apc_ctx={:#x} iosb={:#x} buf={:#x} len={:#x} offset={}",
      (uint32_t)file_handle, (uint32_t)event_handle, apc_routine_ptr.guest_address(),
      apc_context.guest_address(), io_status_block.guest_address(), buffer.guest_address(),
      (uint32_t)buffer_length, byte_offset_ptr ? (int64_t)byte_offset : -1);
  X_STATUS result = X_STATUS_SUCCESS;
  bool apc_queued = false;

  bool signal_event = false;
  auto ev = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
  if (event_handle && !ev) {
    result = X_STATUS_INVALID_HANDLE;
  }

  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  }

  if (file && IoTrace() && file->path().find("vtex") != std::string::npos) {   // pile invitee (symboles sub_ de l'executable) des lectures vtex
    static std::atomic<int> stacks{0};
    if (stacks++ < 60) {
      void* frames[40];
      const int depth = backtrace(frames, 40);
      char** names = backtrace_symbols(frames, depth);
      std::string stack;
      for (int i = 0; i < depth; ++i)
        if (const char* f = names ? std::strstr(names[i], "sub_") : nullptr) stack += std::string(" ") + std::string(f, std::strcspn(f, ") "));
      std::free(names);
      RTLOG_INFO("[iotrace] pile {} off={} :{}", file->path(), byte_offset_ptr ? int64_t(byte_offset) : -1, stack);
    }
  }
  if (file && IoTrace())  // diagnostic : lectures de fichier (chemin, tampon invite, taille, decalage)
    RTLOG_INFO("[iotrace] NtReadFile {} buf={:08X} len={:X} off={} thread={}", file->path(), buffer.guest_address(), uint32_t(buffer_length),
               byte_offset_ptr ? int64_t(byte_offset) : -1, XThread::GetCurrentThreadId());
  if (XSUCCEEDED(result)) {
    uint32_t bytes_read = 0;
    result = file->Read(buffer.guest_address(), buffer_length,
                        byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : -1,
                        &bytes_read, apc_context.guest_address());

    if (IoTrace() && (IsErrorStatus(result) || bytes_read != uint32_t(buffer_length)))   // diagnostic : lecture incomplete ou en erreur
      RTLOG_INFO("[iotrace] lecture {} off={} demandes {:X} lus {:X} statut {:08X}", file->path(), byte_offset_ptr ? int64_t(byte_offset) : -1, uint32_t(buffer_length), bytes_read, uint32_t(result));
    if (!IsErrorStatus(result)) {
      if (io_status_block) {
        io_status_block->status = result;
        io_status_block->information = bytes_read;
      }

      // Queue the APC callback. It must be delivered via the APC mechanism even
      // though were are completing immediately.
      // Low bit probably means do not queue to IO ports.
      if ((uint32_t)apc_routine_ptr & ~3) {
        if (apc_context && result == X_STATUS_SUCCESS) {
          auto thread = XThread::GetCurrentThread();
          uint32_t apc_routine = static_cast<uint32_t>(apc_routine_ptr) & ~3u;
          uint32_t apc_ctx = apc_context.guest_address();
          uint32_t apc_arg1 = io_status_block.guest_address();
          RTKRNL_IMPORT_TRACE("NtReadFile",
                               "queue_apc thid={} normal={:#x} ctx={:#x} arg1={:#x} arg2=0",
                               thread ? thread->thread_id() : 0, apc_routine, apc_ctx, apc_arg1);
          thread->EnqueueApc(apc_routine, apc_ctx, apc_arg1, 0);
          apc_queued = true;
        } else {
          RTKRNL_IMPORT_TRACE("NtReadFile", "skip_apc_queue (apc_ctx={:#x}, status={:#x})",
                               apc_context.guest_address(), result);
        }
      }

      // Mark that we should signal the event now. We do this after
      // we have written the info out.
      signal_event = true;
    }
  }

  if (ev && signal_event) {
    ev->Set(0, false);
  }

  // Log detailed completion info for debugging async IO issues
  if (file) {
    RTKRNL_IMPORT_RESULT(
        "NtReadFile",
        "{:#x} (sync={}, iosb_status={:#x}, iosb_info={}, ev_signaled={}, apc_requested={}, "
        "apc_queued={})",
        result, file->is_synchronous(),
        io_status_block ? (uint32_t)io_status_block->status : 0xDEAD,
        io_status_block ? (uint32_t)io_status_block->information : 0, ev && signal_event,
        apc_requested, apc_queued);
  } else {
    RTKRNL_IMPORT_RESULT("NtReadFile", "{:#x} (apc_requested={}, apc_queued={})", result,
                          apc_requested, apc_queued);
  }
  return AsyncCompletionStatus(file.get(), signal_event, result);
}

u32 NtReadFileScatter_entry(u32 file_handle, u32 event_handle, mapped_void apc_routine_ptr,
                            mapped_void apc_context, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                            mapped_u32 segment_array, u32 length, mapped_u64 byte_offset_ptr) {
  X_STATUS result = X_STATUS_SUCCESS;

  bool signal_event = false;
  auto ev = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
  if (event_handle && !ev) {
    result = X_STATUS_INVALID_HANDLE;
  }

  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  }

  if (file && IoTrace())
    RTLOG_INFO("[iotrace] NtReadFileScatter {} segments={:08X} len={:X} off={}", file->path(), segment_array.guest_address(), uint32_t(length),
               byte_offset_ptr ? int64_t(static_cast<uint64_t>(*byte_offset_ptr)) : -1);
  if (XSUCCEEDED(result)) {
    uint32_t bytes_read = 0;
    result = file->ReadScatter(segment_array.guest_address(), length,
                               byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : -1,
                               &bytes_read, apc_context.guest_address());

    if (!IsErrorStatus(result)) {
      if (io_status_block) {
        io_status_block->status = result;
        io_status_block->information = bytes_read;
      }

      // Queue the APC callback. It must be delivered via the APC mechanism even
      // though were are completing immediately.
      // Low bit probably means do not queue to IO ports.
      if ((uint32_t)apc_routine_ptr & ~3) {
        if (apc_context) {
          auto thread = XThread::GetCurrentThread();
          thread->EnqueueApc(static_cast<uint32_t>(apc_routine_ptr) & ~3u,
                             apc_context.guest_address(), io_status_block.guest_address(), 0);
        }
      }

      // Mark that we should signal the event now. We do this after
      // we have written the info out.
      signal_event = true;
    }
  }

  if (ev && signal_event) {
    ev->Set(0, false);
  }

  return AsyncCompletionStatus(file.get(), signal_event, result);
}

// Partie commune de NtWriteFile et NtWriteFileGather : seule l'écriture elle-même diffère.
template <typename Write>
static u32 WriteFileCommon(const char* name, u32 file_handle, u32 event_handle, u32 apc_routine, mapped_void apc_context,
                           ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, u32 length, mapped_u64 byte_offset_ptr,
                           Write&& write) {
  X_STATUS result = X_STATUS_SUCCESS;

  // Grab event to signal.
  bool signal_event = false;
  auto ev = RT_KERNEL_OBJECTS()->LookupObject<XEvent>(event_handle);
  if (event_handle && !ev) {
    result = X_STATUS_INVALID_HANDLE;
  }

  // Grab file.
  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  if (!file) {
    result = X_STATUS_INVALID_HANDLE;
  }

  // Execute write.
  if (XSUCCEEDED(result)) {
    uint32_t bytes_written = 0;
    result = write(*file, byte_offset_ptr ? static_cast<uint64_t>(*byte_offset_ptr) : uint64_t(-1), &bytes_written);
    if (IoTrace())
      RTLOG_INFO("[iotrace] {} {} len={:X} off={} -> {:08X} ({:X} ecrits)", name, file->path(), uint32_t(length),
                 byte_offset_ptr ? int64_t(byte_offset_ptr.value()) : -1, uint32_t(result), bytes_written);

    if (!IsErrorStatus(result)) {
      if (io_status_block) {
        io_status_block->status = result;
        io_status_block->information = static_cast<uint32_t>(bytes_written);
      }

      // Queue the APC callback. It must be delivered via the APC mechanism even
      // though were are completing immediately.
      // Low bit probably means do not queue to IO ports.
      if ((uint32_t)apc_routine & ~3) {
        if (apc_context) {
          auto thread = XThread::GetCurrentThread();
          thread->EnqueueApc(static_cast<uint32_t>(apc_routine) & ~3u, apc_context.guest_address(),
                             io_status_block.guest_address(), 0);
        }
      }

      // Mark that we should signal the event now. We do this after
      // we have written the info out.
      signal_event = true;
    }
  }

  if (ev && signal_event) {
    ev->Set(0, false);
  }

  return AsyncCompletionStatus(file.get(), signal_event, result);
}

u32 NtWriteFile_entry(u32 file_handle, u32 event_handle, u32 apc_routine, mapped_void apc_context,
                      ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_void buffer,
                      u32 buffer_length, mapped_u64 byte_offset_ptr) {
  return WriteFileCommon("NtWriteFile", file_handle, event_handle, apc_routine, apc_context, io_status_block, buffer_length,
                         byte_offset_ptr, [&](XFile& file, uint64_t offset, uint32_t* written) {
                           return file.Write(buffer.guest_address(), buffer_length, offset, written, apc_context.guest_address());
                         });
}

// WriteFileGather : tableau de pages de 4 Kio, comme NtReadFileScatter.
u32 NtWriteFileGather_entry(u32 file_handle, u32 event_handle, u32 apc_routine, mapped_void apc_context,
                            ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_u32 segment_array, u32 length,
                            mapped_u64 byte_offset_ptr) {
  return WriteFileCommon("NtWriteFileGather", file_handle, event_handle, apc_routine, apc_context, io_status_block, length,
                         byte_offset_ptr, [&](XFile& file, uint64_t offset, uint32_t* written) {
                           return file.WriteGather(segment_array.guest_address(), length, offset, written,
                                                   apc_context.guest_address());
                         });
}

u32 NtCreateIoCompletion_entry(mapped_u32 out_handle, u32 desired_access,
                               mapped_void object_attribs, u32 num_concurrent_threads) {
  auto completion = object_ref<XIOCompletion>(new XIOCompletion(RT_KERNEL_STATE()));
  if (out_handle) {
    *out_handle = completion->handle();
  }

  return X_STATUS_SUCCESS;
}

u32 NtSetIoCompletion_entry(u32 handle, u32 key_context, u32 apc_context, u32 completion_status,
                            u32 num_bytes) {
  auto port = RT_KERNEL_OBJECTS()->LookupObject<XIOCompletion>(handle);
  if (!port) {
    return X_STATUS_INVALID_HANDLE;
  }

  XIOCompletion::IONotification notification;
  notification.key_context = key_context;
  notification.apc_context = apc_context;
  notification.num_bytes = num_bytes;
  notification.status = completion_status;

  port->QueueNotification(notification);
  return X_STATUS_SUCCESS;
}

// Dequeues a packet from the completion port.
u32 NtRemoveIoCompletion_entry(u32 handle, mapped_u32 key_context, mapped_u32 apc_context,
                               ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block, mapped_u64 timeout) {
  X_STATUS status = X_STATUS_SUCCESS;
  // uint32_t info = 0;

  auto port = RT_KERNEL_OBJECTS()->LookupObject<XIOCompletion>(handle);
  if (!port) {
    return X_STATUS_INVALID_HANDLE;
  }

  // délai relatif = négatif : les 64 bits sont nécessaires (tronqué à 32 bits auparavant, runtime 1266bae5)
  uint64_t timeout_ticks = timeout ? static_cast<uint64_t>(*timeout)
                                   : static_cast<uint64_t>(std::numeric_limits<int64_t>::min());
  XIOCompletion::IONotification notification;
  if (port->WaitForNotification(timeout_ticks, &notification)) {
    if (key_context) {
      *key_context = notification.key_context;
    }
    if (apc_context) {
      *apc_context = notification.apc_context;
    }

    if (io_status_block) {
      io_status_block->status = notification.status;
      io_status_block->information = notification.num_bytes;
    }
  } else {
    status = X_STATUS_TIMEOUT;
  }

  return status;
}

u32 NtQueryFullAttributesFile_entry(ppc_ptr_t<X_OBJECT_ATTRIBUTES> obj_attribs,
                                    ppc_ptr_t<X_FILE_NETWORK_OPEN_INFORMATION> file_info) {
  auto object_name = RT_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(obj_attribs->name_ptr);
  auto path_str = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), object_name);
  RTKRNL_IMPORT_TRACE("NtQueryFullAttributesFile", "path={}", path_str);

  object_ref<XFile> root_file;
  if (obj_attribs->root_directory != 0xFFFFFFFD &&  // ObDosDevices
      obj_attribs->root_directory != 0) {
    root_file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(obj_attribs->root_directory);
    if (!root_file) {  // unknown handle, or not a file
      return X_STATUS_INVALID_HANDLE;
    }
    assert_always();
  }

  auto target_path = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), object_name);

  // Enforce that the path is ASCII.
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }

  // Resolve the file using the virtual file system.
  auto entry = RT_KERNEL_FS()->ResolvePath(target_path);
  if (entry) {
    // Found.
    file_info->creation_time = entry->create_timestamp();
    file_info->last_access_time = entry->access_timestamp();
    file_info->last_write_time = entry->write_timestamp();
    file_info->change_time = entry->write_timestamp();
    file_info->allocation_size = entry->allocation_size();
    file_info->end_of_file = entry->size();
    file_info->attributes = entry->attributes();

    RTKRNL_IMPORT_RESULT("NtQueryFullAttributesFile", "0x0 size={}", (uint64_t)entry->size());
    return X_STATUS_SUCCESS;
  }

  RTKRNL_IMPORT_RESULT("NtQueryFullAttributesFile", "X_STATUS_NO_SUCH_FILE");
  return X_STATUS_NO_SUCH_FILE;
}

u32 NtQueryDirectoryFile_entry(u32 file_handle, u32 event_handle, u32 apc_routine,
                               mapped_void apc_context,
                               ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block,
                               ppc_ptr_t<X_FILE_DIRECTORY_INFORMATION> file_info_ptr, u32 length,
                               ppc_ptr_t<X_ANSI_STRING> file_name, u32 restart_scan) {
  if (length < 72) {
    return X_STATUS_INFO_LENGTH_MISMATCH;
  }

  X_STATUS result = X_STATUS_UNSUCCESSFUL;
  uint32_t info = 0;

  auto file = RT_KERNEL_OBJECTS()->LookupObject<XFile>(file_handle);
  auto name = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), file_name);

  // Enforce that the path is ASCII.
  if (!IsValidPath(name, true)) {
    return X_STATUS_INVALID_PARAMETER;
  }

  if (file) {
    // X_FILE_DIRECTORY_INFORMATION dir_info = {0};
    result = file->QueryDirectory(file_info_ptr, length, name, restart_scan != 0);
    if (XSUCCEEDED(result)) {
      info = length;
    }
  } else {
    result = X_STATUS_NO_SUCH_FILE;
  }

  if (XFAILED(result)) {
    info = 0;
  }

  if (io_status_block) {
    io_status_block->status = result;
    io_status_block->information = info;
  }

  return result;
}

u32 NtFlushBuffersFile_entry(u32 file_handle, ppc_ptr_t<X_IO_STATUS_BLOCK> io_status_block_ptr) {
  auto result = X_STATUS_SUCCESS;

  if (io_status_block_ptr) {
    io_status_block_ptr->status = result;
    io_status_block_ptr->information = 0;
  }

  return result;
}

// https://docs.microsoft.com/en-us/windows/win32/devnotes/ntopensymboliclinkobject
u32 NtOpenSymbolicLinkObject_entry(mapped_u32 handle_out,
                                   ppc_ptr_t<X_OBJECT_ATTRIBUTES> object_attrs) {
  if (!object_attrs) {
    return X_STATUS_INVALID_PARAMETER;
  }
  assert_not_null(handle_out);

  assert_true(object_attrs->attributes == 64);  // case insensitive

  auto object_name = RT_KERNEL_MEMORY()->TranslateVirtual<X_ANSI_STRING*>(object_attrs->name_ptr);

  auto target_path = util::TranslateAnsiPath(RT_KERNEL_MEMORY(), object_name);

  // Enforce that the path is ASCII.
  if (!IsValidPath(target_path, false)) {
    return X_STATUS_OBJECT_NAME_INVALID;
  }

  if (object_attrs->root_directory != 0) {
    assert_always();
  }

  if (runtime::string::utf8_starts_with(target_path, "\\??\\")) {
    target_path = target_path.substr(4);  // Strip the full qualifier
  }

  std::string link_path;
  if (!RT_KERNEL_FS()->FindSymbolicLink(target_path, link_path)) {
    return X_STATUS_NO_SUCH_FILE;
  }

  object_ref<XSymbolicLink> symlink(new XSymbolicLink(RT_KERNEL_STATE()));
  symlink->Initialize(target_path, link_path);

  *handle_out = symlink->handle();

  return X_STATUS_SUCCESS;
}

// https://docs.microsoft.com/en-us/windows/win32/devnotes/ntquerysymboliclinkobject
u32 NtQuerySymbolicLinkObject_entry(u32 handle, ppc_ptr_t<X_ANSI_STRING> target) {
  auto symlink = RT_KERNEL_OBJECTS()->LookupObject<XSymbolicLink>(handle);
  if (!symlink) {
    return X_STATUS_NO_SUCH_FILE;
  }
  auto length = std::min(static_cast<size_t>(target->maximum_length), symlink->target().size());
  if (length > 0) {
    auto target_buf = RT_KERNEL_MEMORY()->TranslateVirtual(target->pointer);
    std::memcpy(target_buf, symlink->target().c_str(), length);
  }
  target->length = static_cast<uint16_t>(length);
  return X_STATUS_SUCCESS;
}

u32 FscGetCacheElementCount_entry(u32 r3) {
  return 0;
}

u32 FscSetCacheElementCount_entry(u32 unk_0, u32 unk_1) {
  // unk_0 = 0
  // unk_1 looks like a count? in what units? 256 is a common value
  return X_STATUS_SUCCESS;
}

u32 NtDeviceIoControlFile_entry(u32 handle, u32 event_handle, u32 apc_routine, u32 apc_context,
                                u32 io_status_block, u32 io_control_code, mapped_void input_buffer,
                                u32 input_buffer_len, mapped_void output_buffer,
                                u32 output_buffer_len) {
  // Called by XMountUtilityDrive cache-mounting code
  // (checks if the returned values look valid, values below seem to pass the
  // checks)
  const uint32_t cache_size = 0xFF000;

  const uint32_t X_IOCTL_DISK_GET_DRIVE_GEOMETRY = 0x70000;
  const uint32_t X_IOCTL_DISK_GET_PARTITION_INFO = 0x74004;

  if (io_control_code == X_IOCTL_DISK_GET_DRIVE_GEOMETRY) {
    if (output_buffer_len < 0x8) {
      assert_always();
      return X_STATUS_BUFFER_TOO_SMALL;
    }
    memory::store_and_swap<uint32_t>(output_buffer, cache_size / 512);
    memory::store_and_swap<uint32_t>(output_buffer + 4, 512);
  } else if (io_control_code == X_IOCTL_DISK_GET_PARTITION_INFO) {
    if (output_buffer_len < 0x10) {
      assert_always();
      return X_STATUS_BUFFER_TOO_SMALL;
    }
    memory::store_and_swap<uint64_t>(output_buffer, 0);
    memory::store_and_swap<uint64_t>(output_buffer + 8, cache_size);
  } else {
    RTKRNL_DEBUG("NtDeviceIoControlFile(0x{:X}) - unhandled IOCTL!", uint32_t(io_control_code));
    assert_always();
    return X_STATUS_INVALID_PARAMETER;
  }

  return X_STATUS_SUCCESS;
}

u32 IoCreateDevice_entry(u32 device_struct, u32 r4, u32 r5, u32 r6, u32 r7, mapped_u32 out_struct) {
  // Called from XMountUtilityDrive XAM-task code
  // That code tries writing things to a pointer at out_struct+0x18
  // We'll alloc some scratch space for it so it doesn't cause any exceptions

  // 0x24 is guessed size from accesses to out_struct - likely incorrect
  auto out_guest = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x24);

  auto out = RT_KERNEL_MEMORY()->TranslateVirtual<uint8_t*>(out_guest);
  memset(out, 0, 0x24);

  // XMountUtilityDrive writes some kind of header here
  // 0x1000 bytes should be enough to store it
  auto out_guest2 = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x1000);
  memory::store_and_swap(out + 0x18, out_guest2);

  *out_struct = out_guest;
  return X_STATUS_SUCCESS;
}

u32 IoDismountVolumeByFileHandle_entry(u32 handle) {
  RTKRNL_WARN("IoDismountVolumeByFileHandle({:#x}) - stub", (uint32_t)handle);
  return X_STATUS_SUCCESS;
}

u32 IoDismountVolumeByName_entry(ppc_ptr_t<X_ANSI_STRING> name) {
  RTKRNL_WARN("IoDismountVolumeByName - stub");
  return X_STATUS_SUCCESS;
}

u32 IoSynchronousDeviceIoControlRequest_entry(u32 ioctl, mapped_void device_object,
                                              mapped_void input_buffer, u32 input_length,
                                              mapped_void output_buffer, u32 output_length,
                                              mapped_u32 returned_length, u32 unk) {
  // 0x2D001C (sonde de la clé USB par XAM) : succès sans écriture, sans effet connu.
  if (ioctl == 0x2D001C) {
    RTKRNL_DEBUG("IoSynchronousDeviceIoControlRequest({:#x}) - stub", (uint32_t)ioctl);
  } else {
    RTKRNL_WARN("IoSynchronousDeviceIoControlRequest({:#x}) - stub", (uint32_t)ioctl);
  }
  return X_STATUS_SUCCESS;
}

u32 StfsCreateDevice_entry(mapped_void device_object, u32 flags, mapped_u32 out_device) {
  RTKRNL_WARN("StfsCreateDevice - stub");
  // if (out_device) *out_device = 0;
  return X_STATUS_SUCCESS;
}

u32 StfsControlDevice_entry(mapped_void device_object, u32 ioctl, mapped_void input_buffer,
                            u32 input_length, mapped_void output_buffer, u32 output_length) {
  RTKRNL_WARN("StfsControlDevice({:#x}) - stub", (uint32_t)ioctl);
  return X_STATUS_SUCCESS;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__NtDeleteFile, runtime::kernel::xboxkrnl::NtDeleteFile_entry)
RT_EXPORT(__imp__NtSetSystemTime, runtime::kernel::xboxkrnl::NtSetSystemTime_entry)
RT_EXPORT(__imp__NtCreateFile, runtime::kernel::xboxkrnl::NtCreateFile_entry)
RT_EXPORT(__imp__NtOpenFile, runtime::kernel::xboxkrnl::NtOpenFile_entry)
RT_EXPORT(__imp__NtReadFile, runtime::kernel::xboxkrnl::NtReadFile_entry)
RT_EXPORT(__imp__NtReadFileScatter, runtime::kernel::xboxkrnl::NtReadFileScatter_entry)
RT_EXPORT(__imp__NtWriteFile, runtime::kernel::xboxkrnl::NtWriteFile_entry)
RT_EXPORT(__imp__NtWriteFileGather, runtime::kernel::xboxkrnl::NtWriteFileGather_entry)
RT_EXPORT(__imp__NtCreateIoCompletion, runtime::kernel::xboxkrnl::NtCreateIoCompletion_entry)
RT_EXPORT(__imp__NtSetIoCompletion, runtime::kernel::xboxkrnl::NtSetIoCompletion_entry)
RT_EXPORT(__imp__NtRemoveIoCompletion, runtime::kernel::xboxkrnl::NtRemoveIoCompletion_entry)
RT_EXPORT(__imp__NtQueryFullAttributesFile, runtime::kernel::xboxkrnl::NtQueryFullAttributesFile_entry)
RT_EXPORT(__imp__NtQueryDirectoryFile, runtime::kernel::xboxkrnl::NtQueryDirectoryFile_entry)
RT_EXPORT(__imp__NtFlushBuffersFile, runtime::kernel::xboxkrnl::NtFlushBuffersFile_entry)
RT_EXPORT(__imp__NtOpenSymbolicLinkObject, runtime::kernel::xboxkrnl::NtOpenSymbolicLinkObject_entry)
RT_EXPORT(__imp__NtQuerySymbolicLinkObject, runtime::kernel::xboxkrnl::NtQuerySymbolicLinkObject_entry)
RT_EXPORT(__imp__FscGetCacheElementCount, runtime::kernel::xboxkrnl::FscGetCacheElementCount_entry)
RT_EXPORT(__imp__FscSetCacheElementCount, runtime::kernel::xboxkrnl::FscSetCacheElementCount_entry)
RT_EXPORT(__imp__NtDeviceIoControlFile, runtime::kernel::xboxkrnl::NtDeviceIoControlFile_entry)
RT_EXPORT(__imp__IoCreateDevice, runtime::kernel::xboxkrnl::IoCreateDevice_entry)
RT_EXPORT(__imp__IoDismountVolumeByFileHandle,
           runtime::kernel::xboxkrnl::IoDismountVolumeByFileHandle_entry)
RT_EXPORT(__imp__IoDismountVolumeByName, runtime::kernel::xboxkrnl::IoDismountVolumeByName_entry)
RT_EXPORT(__imp__IoSynchronousDeviceIoControlRequest,
           runtime::kernel::xboxkrnl::IoSynchronousDeviceIoControlRequest_entry)
RT_EXPORT(__imp__StfsCreateDevice, runtime::kernel::xboxkrnl::StfsCreateDevice_entry)
RT_EXPORT(__imp__StfsControlDevice, runtime::kernel::xboxkrnl::StfsControlDevice_entry)

RT_EXPORT_STUB(__imp__IoAcquireDeviceObjectLock);
RT_EXPORT_STUB(__imp__IoAllocateIrp);
RT_EXPORT_STUB(__imp__IoBuildAsynchronousFsdRequest);
RT_EXPORT_STUB(__imp__IoBuildDeviceIoControlRequest);
RT_EXPORT_STUB(__imp__IoBuildSynchronousFsdRequest);
RT_EXPORT_STUB(__imp__IoCallDriver);
RT_EXPORT_STUB(__imp__IoCheckShareAccess);
RT_EXPORT_STUB(__imp__IoCompleteRequest);
RT_EXPORT_STUB(__imp__IoCreateFile);
RT_EXPORT_STUB(__imp__IoDeleteDevice);
RT_EXPORT_NOEFFECT(__imp__IoDismountVolume, 0);
RT_EXPORT_STUB(__imp__IoFreeIrp);
RT_EXPORT_STUB(__imp__IoInitializeIrp);
RT_EXPORT_STUB(__imp__IoInvalidDeviceRequest);
RT_EXPORT_STUB(__imp__IoQueueThreadIrp);
RT_EXPORT_STUB(__imp__IoReleaseDeviceObjectLock);
RT_EXPORT_STUB(__imp__IoRemoveShareAccess);
RT_EXPORT_STUB(__imp__IoSetIoCompletion);
RT_EXPORT_STUB(__imp__IoSetShareAccess);
RT_EXPORT_STUB(__imp__IoStartNextPacket);
RT_EXPORT_STUB(__imp__IoStartNextPacketByKey);
RT_EXPORT_STUB(__imp__IoStartPacket);
RT_EXPORT_STUB(__imp__IoSynchronousFsdRequest);
RT_EXPORT_STUB(__imp__IoAcquireCancelSpinLock);
RT_EXPORT_STUB(__imp__IoReleaseCancelSpinLock);
RT_EXPORT_STUB(__imp__NtCancelIoFile);
RT_EXPORT_STUB(__imp__NtCancelIoFileEx);
RT_EXPORT_STUB(__imp__SvodCreateDevice);

// SataCdRomRecordReset(enregistrement) : compteurs de réinitialisations du lecteur optique. XAM (8188EC1C, 8188EA94, 8188AC54) additionne les 4 mots
// de +44..+59 dans des compteurs u16 saturés ; 3e site : `cmpwi r3,259` (STATUS_PENDING) = relire. Lecteur vide et muet : 0 réinitialisation,
// succès. (Taille réelle de l'enregistrement non décodée : les 60 premiers octets suffisent aux lecteurs connus.)
static u32 SataCdRomRecordReset_entry(mapped_void record) {
  if (record) {
    std::memset(record.host_address(), 0, 60);
  }
  return 0;
}
RT_EXPORT(__imp__SataCdRomRecordReset, SataCdRomRecordReset_entry)
