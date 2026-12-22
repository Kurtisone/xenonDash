/**
 * @file        kernel/crt/file.cpp
 *
 * @brief       rtcrt File I/O hooks -- Win32-style CRT wrappers backed by VFS.
 *              Generic implementations with no game-specific logic.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */

#include <cstring>
#include <memory>
#include <span>

#include <runtime/filesystem.h>
#include <runtime/filesystem/device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/logging.h>
#include <runtime/memory.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/string.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/thread_state.h>
#include <runtime/system/xfile.h>
#include <runtime/system/xtypes.h>

using runtime::X_STATUS;

namespace runtime::kernel::crt {

constexpr uint32_t kCreateNew = 1;
constexpr uint32_t kCreateAlways = 2;
constexpr uint32_t kOpenExisting = 3;
constexpr uint32_t kOpenAlways = 4;
constexpr uint32_t kTruncateExisting = 5;

constexpr uint32_t kFileBegin = 0;
constexpr uint32_t kFileCurrent = 1;
constexpr uint32_t kFileEnd = 2;

constexpr uint32_t kInvalidHandleValue = 0xFFFFFFFF;

static runtime::filesystem::FileDisposition MapDisposition(uint32_t win32_disp) {
  using FD = runtime::filesystem::FileDisposition;
  switch (win32_disp) {
    case kCreateNew:
      return FD::kCreate;
    case kCreateAlways:
      return FD::kOverwriteIf;
    case kOpenExisting:
      return FD::kOpen;
    case kOpenAlways:
      return FD::kOpenIf;
    case kTruncateExisting:
      return FD::kOverwrite;
    default:
      return FD::kOpen;
  }
}

u32 CreateFileA_entry(mapped_string lpFileName, u32 dwDesiredAccess, u32 dwShareMode,
                      mapped_void lpSecurityAttributes, u32 dwCreationDisposition,
                      u32 dwFlagsAndAttributes, u32 hTemplateFile) {
  const char* path = static_cast<const char*>(lpFileName);
  auto* ks = RT_KERNEL_STATE();
  auto disposition = MapDisposition(static_cast<uint32_t>(dwCreationDisposition));

  runtime::filesystem::File* vfs_file = nullptr;
  runtime::filesystem::FileAction action;
  X_STATUS status = ks->file_system()->OpenFile(nullptr, path, disposition,
                                                static_cast<uint32_t>(dwDesiredAccess), false, true,
                                                &vfs_file, &action);

  if (XFAILED(status) || !vfs_file) {
    RTKRNL_NOISY_DEBUG("rtcrt_CreateFileA: FAILED path='{}' status={:#x}", path, status);
    return kInvalidHandleValue;
  }

  auto file =
      runtime::system::object_ref<runtime::system::XFile>(new runtime::system::XFile(ks, vfs_file, true));
  auto handle = file->handle();
  RTKRNL_NOISY_DEBUG("rtcrt_CreateFileA: '{}' -> handle={:#x}", path, handle);
  return handle;
}

u32 ReadFile_entry(u32 hFile, mapped_void lpBuffer, u32 nNumberOfBytesToRead,
                   mapped_u32 lpNumberOfBytesRead, mapped_void lpOverlapped) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file) {
    RTKRNL_WARN("rtcrt_ReadFile: invalid handle {:#x}", static_cast<uint32_t>(hFile));
    if (lpNumberOfBytesRead)
      *lpNumberOfBytesRead = 0;
    return 0;
  }

  uint64_t offset = static_cast<uint64_t>(-1);
  if (lpOverlapped) {
    auto* ov = reinterpret_cast<runtime::be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpOverlapped)));
    offset =
        (static_cast<uint64_t>(static_cast<uint32_t>(ov[3])) << 32) | static_cast<uint32_t>(ov[2]);
  }

  uint32_t bytes_read = 0;
  X_STATUS status = file->Read(lpBuffer.guest_address(),
                               static_cast<uint32_t>(nNumberOfBytesToRead), offset, &bytes_read, 0);

  if (lpOverlapped) {
    auto* ov = reinterpret_cast<runtime::be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpOverlapped)));
    ov[0] = 0;
    ov[1] = bytes_read;
  } else if (lpNumberOfBytesRead) {
    *lpNumberOfBytesRead = bytes_read;
  }

  return XSUCCEEDED(status) ? 1u : 0u;
}

u32 WriteFile_entry(u32 hFile, mapped_void lpBuffer, u32 nNumberOfBytesToWrite,
                    mapped_u32 lpNumberOfBytesWritten, mapped_void lpOverlapped) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file) {
    if (lpNumberOfBytesWritten)
      *lpNumberOfBytesWritten = 0;
    return 0;
  }

  uint64_t offset = static_cast<uint64_t>(-1);
  if (lpOverlapped) {
    auto* ov = reinterpret_cast<runtime::be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpOverlapped)));
    offset =
        (static_cast<uint64_t>(static_cast<uint32_t>(ov[3])) << 32) | static_cast<uint32_t>(ov[2]);
  }

  uint32_t bytes_written = 0;
  X_STATUS status =
      file->Write(lpBuffer.guest_address(), static_cast<uint32_t>(nNumberOfBytesToWrite), offset,
                  &bytes_written, 0);

  if (lpOverlapped) {
    auto* ov = reinterpret_cast<runtime::be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpOverlapped)));
    ov[0] = 0;
    ov[1] = bytes_written;
  } else if (lpNumberOfBytesWritten) {
    *lpNumberOfBytesWritten = bytes_written;
  }

  return XSUCCEEDED(status) ? 1u : 0u;
}

u32 SetFilePointer_entry(u32 hFile, u32 lDistanceToMove, mapped_u32 lpDistanceToMoveHigh,
                         u32 dwMoveMethod) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file)
    return kInvalidHandleValue;

  int64_t distance = static_cast<int32_t>(static_cast<uint32_t>(lDistanceToMove));
  if (lpDistanceToMoveHigh) {
    distance |=
        static_cast<int64_t>(static_cast<int32_t>(static_cast<uint32_t>(*lpDistanceToMoveHigh)))
        << 32;
  }

  uint64_t new_pos = 0;
  switch (static_cast<uint32_t>(dwMoveMethod)) {
    case kFileBegin:
      new_pos = static_cast<uint64_t>(distance);
      break;
    case kFileCurrent:
      new_pos = file->position() + distance;
      break;
    case kFileEnd:
      new_pos = file->entry()->size() + distance;
      break;
    default:
      return kInvalidHandleValue;
  }

  file->set_position(new_pos);
  if (lpDistanceToMoveHigh)
    *lpDistanceToMoveHigh = static_cast<uint32_t>(new_pos >> 32);
  return static_cast<uint32_t>(new_pos & 0xFFFFFFFF);
}

u32 GetFileSize_entry(u32 hFile, mapped_u32 lpFileSizeHigh) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file)
    return kInvalidHandleValue;

  uint64_t size = file->entry()->size();
  if (lpFileSizeHigh)
    *lpFileSizeHigh = static_cast<uint32_t>(size >> 32);
  return static_cast<uint32_t>(size & 0xFFFFFFFF);
}

u32 GetFileSizeEx_entry(u32 hFile, mapped_void lpFileSize) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file)
    return 0;

  uint64_t size = file->entry()->size();
  if (lpFileSize) {
    auto* out =
        reinterpret_cast<runtime::be<uint32_t>*>(static_cast<uint8_t*>(static_cast<void*>(lpFileSize)));
    out[0] = static_cast<uint32_t>(size >> 32);
    out[1] = static_cast<uint32_t>(size & 0xFFFFFFFF);
  }
  return 1;
}

u32 SetEndOfFile_entry(u32 hFile) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file)
    return 0;
  X_STATUS status = file->SetLength(file->position());
  return XSUCCEEDED(status) ? 1u : 0u;
}

u32 FlushFileBuffers_entry(u32 hFile) {
  (void)hFile;
  return 1;
}

u32 DeleteFileA_entry(mapped_string lpFileName) {
  const char* path = static_cast<const char*>(lpFileName);
  bool ok = RT_KERNEL_FS()->DeletePath(path);
  if (!ok)
    RTKRNL_NOISY_DEBUG("rtcrt_DeleteFileA: FAILED '{}'", path);
  return ok ? 1u : 0u;
}

u32 CloseHandle_entry(u32 hObject) {
  uint32_t h = static_cast<uint32_t>(hObject);
  if (h == kInvalidHandleValue || h == 0)
    return 0;
  auto status = RT_KERNEL_OBJECTS()->ReleaseHandle(h);
  if (XFAILED(status)) {
    RTKRNL_WARN("rtcrt_CloseHandle: unknown handle {:#x}", h);
    return 0;
  }
  return 1;
}

// FILETIME invité : mot haut puis mot bas (u64 big-endian).
static void StoreFileTime(be<uint32_t>* out, uint64_t time) {
  out[0] = static_cast<uint32_t>(time >> 32);
  out[1] = static_cast<uint32_t>(time & 0xFFFFFFFF);
}

static uint64_t LoadFileTime(const be<uint32_t>* in) {
  return (static_cast<uint64_t>(static_cast<uint32_t>(in[0])) << 32) | static_cast<uint32_t>(in[1]);
}

static void FillFindData(mapped_void lpFindFileData, runtime::filesystem::Entry* entry) {
  auto* buf = static_cast<uint8_t*>(static_cast<void*>(lpFindFileData));
  std::memset(buf, 0, 0x140);

  auto* fields = reinterpret_cast<be<uint32_t>*>(buf);
  fields[0] = entry->attributes();  // 0x00 dwFileAttributes
  StoreFileTime(&fields[1], entry->create_timestamp());  // 0x04 ftCreationTime
  StoreFileTime(&fields[3], entry->access_timestamp());  // 0x0C ftLastAccessTime
  StoreFileTime(&fields[5], entry->write_timestamp());   // 0x14 ftLastWriteTime
  fields[7] = static_cast<uint32_t>(entry->size() >> 32);             // 0x1C nFileSizeHigh
  fields[8] = static_cast<uint32_t>(entry->size() & 0xFFFFFFFF);      // 0x20 nFileSizeLow
  // 0x24 dwReserved0, 0x28 dwReserved1 already zero

  // 0x2C cFileName[260]
  const auto& name = entry->name();
  runtime::string::copy_truncating(reinterpret_cast<char*>(buf + 0x2C), name, 260);
  // 0x130 cAlternateFileName[14] already zero
}

u32 FindFirstFileA_entry(mapped_string lpFileName, mapped_void lpFindFileData) {
  const char* path = static_cast<const char*>(lpFileName);
  auto dir = runtime::string::utf8_find_base_guest_path(path);
  auto pattern = runtime::string::utf8_find_name_from_guest_path(path);

  auto* ks = RT_KERNEL_STATE();
  runtime::filesystem::File* vfs_file = nullptr;
  runtime::filesystem::FileAction action;
  X_STATUS status = ks->file_system()->OpenFile(
      nullptr, dir, runtime::filesystem::FileDisposition::kOpen, 0, true, false, &vfs_file, &action);
  if (XFAILED(status) || !vfs_file) {
    RTKRNL_DEBUG("rtcrt_FindFirstFileA: dir not found '{}'", dir);
    return kInvalidHandleValue;
  }

  auto xfile =
      runtime::system::object_ref<runtime::system::XFile>(new runtime::system::XFile(ks, vfs_file, true));
  xfile->SetFindPattern(pattern);

  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();  // the entry until it is copied
  auto* entry = xfile->FindNext();
  if (!entry) {
    RTKRNL_DEBUG("rtcrt_FindFirstFileA: no matches for '{}' in '{}'", pattern, dir);
    RT_KERNEL_OBJECTS()->ReleaseHandle(xfile->handle());
    return kInvalidHandleValue;
  }

  FillFindData(lpFindFileData, entry);
  RTKRNL_DEBUG("rtcrt_FindFirstFileA: '{}' first match='{}' handle={:#x}", path, entry->name(),
                xfile->handle());
  return xfile->handle();
}

u32 FindNextFileA_entry(u32 hFindFile, mapped_void lpFindFileData) {
  auto file =
      RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFindFile));
  if (!file)
    return 0;

  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();  // the entry until it is copied
  auto* entry = file->FindNext();
  if (!entry)
    return 0;

  FillFindData(lpFindFileData, entry);
  return 1;
}

u32 FindClose_entry(u32 hFindFile) {
  return CloseHandle_entry(hFindFile);
}

u32 CreateDirectoryA_entry(mapped_string lpPathName, mapped_void lpSecurityAttributes) {
  const char* path = static_cast<const char*>(lpPathName);
  auto* entry = RT_KERNEL_FS()->CreatePath(path, runtime::filesystem::kFileAttributeDirectory);
  return entry ? 1u : 0u;
}

u32 MoveFileA_entry(mapped_string lpExistingFileName, mapped_string lpNewFileName) {
  RTKRNL_WARN("rtcrt_MoveFileA: STUB '{}' -> '{}'", static_cast<const char*>(lpExistingFileName),
               static_cast<const char*>(lpNewFileName));
  return 1;
}

u32 SetFileAttributesA_entry(mapped_string lpFileName, u32 dwFileAttributes) {
  (void)lpFileName;
  (void)dwFileAttributes;
  return 1;
}

u32 GetFileAttributesA_entry(mapped_string lpFileName) {
  const char* path = static_cast<const char*>(lpFileName);
  auto* entry = RT_KERNEL_FS()->ResolvePath(path);
  if (!entry) {
    RTKRNL_DEBUG("rtcrt_GetFileAttributesA: not found '{}'", path);
    return kInvalidHandleValue;  // INVALID_FILE_ATTRIBUTES
  }
  RTKRNL_DEBUG("rtcrt_GetFileAttributesA: '{}' -> attrs={:#x}", path, entry->attributes());
  return entry->attributes();
}

u32 GetFileAttributesExA_entry(u32 fInfoLevelId, mapped_string lpFileName,
                               mapped_void lpFileInformation) {
  const char* path = static_cast<const char*>(lpFileName);
  auto* entry = RT_KERNEL_FS()->ResolvePath(path);
  if (!entry) {
    RTKRNL_DEBUG("rtcrt_GetFileAttributesExA: not found '{}'", path);
    return 0;
  }

  // Fill WIN32_FILE_ATTRIBUTE_DATA (GetFileExInfoStandard = 0)
  auto* buf =
      reinterpret_cast<be<uint32_t>*>(static_cast<uint8_t*>(static_cast<void*>(lpFileInformation)));
  buf[0] = entry->attributes();                                            // dwFileAttributes
  StoreFileTime(&buf[1], entry->create_timestamp());  // ftCreationTime
  StoreFileTime(&buf[3], entry->access_timestamp());  // ftLastAccessTime
  StoreFileTime(&buf[5], entry->write_timestamp());   // ftLastWriteTime
  buf[7] = static_cast<uint32_t>(entry->size() >> 32);                     // nFileSizeHigh
  buf[8] = static_cast<uint32_t>(entry->size() & 0xFFFFFFFF);              // nFileSizeLow
  return 1;
}

u32 SetFilePointerEx_entry(u32 hFile, u32 distHigh, u32 distLow, mapped_void lpNewFilePointer,
                           u32 dwMoveMethod) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file)
    return 0;

  int64_t distance =
      static_cast<int64_t>((static_cast<uint64_t>(static_cast<uint32_t>(distHigh)) << 32) |
                           static_cast<uint32_t>(distLow));

  uint64_t new_pos = 0;
  switch (static_cast<uint32_t>(dwMoveMethod)) {
    case kFileBegin:
      new_pos = static_cast<uint64_t>(distance);
      break;
    case kFileCurrent:
      new_pos = file->position() + distance;
      break;
    case kFileEnd:
      new_pos = file->entry()->size() + distance;
      break;
    default:
      return 0;
  }

  file->set_position(new_pos);

  if (lpNewFilePointer) {
    auto* out = reinterpret_cast<be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpNewFilePointer)));
    out[0] = static_cast<uint32_t>(new_pos & 0xFFFFFFFF);  // LowPart
    out[1] = static_cast<uint32_t>(new_pos >> 32);         // HighPart
  }
  return 1;
}

u32 SetFileTime_entry(u32 hFile, mapped_void lpCreationTime, mapped_void lpLastAccessTime,
                      mapped_void lpLastWriteTime) {
  // VFS doesn't support modifying timestamps; report success.
  (void)hFile;
  (void)lpCreationTime;
  (void)lpLastAccessTime;
  (void)lpLastWriteTime;
  return 1;
}

u32 CompareFileTime_entry(mapped_void lpFileTime1, mapped_void lpFileTime2) {
  auto* ft1 =
      reinterpret_cast<be<uint32_t>*>(static_cast<uint8_t*>(static_cast<void*>(lpFileTime1)));
  auto* ft2 =
      reinterpret_cast<be<uint32_t>*>(static_cast<uint8_t*>(static_cast<void*>(lpFileTime2)));
  uint64_t t1 = LoadFileTime(ft1);
  uint64_t t2 = LoadFileTime(ft2);
  if (t1 < t2)
    return static_cast<uint32_t>(-1);
  if (t1 > t2)
    return 1u;
  return 0u;
}

u32 CopyFileA_entry(mapped_string lpExistingFileName, mapped_string lpNewFileName,
                    u32 bFailIfExists) {
  const char* src = static_cast<const char*>(lpExistingFileName);
  const char* dst = static_cast<const char*>(lpNewFileName);

  auto* ks = RT_KERNEL_STATE();

  // Open source for reading
  runtime::filesystem::File* src_file = nullptr;
  runtime::filesystem::FileAction action;
  X_STATUS status = ks->file_system()->OpenFile(
      nullptr, src, runtime::filesystem::FileDisposition::kOpen,
      runtime::filesystem::FileAccess::kFileReadData, false, true, &src_file, &action);
  if (XFAILED(status) || !src_file) {
    RTKRNL_DEBUG("rtcrt_CopyFileA: failed to open source '{}'", src);
    return 0;
  }

  // Open/create destination
  auto disp = static_cast<uint32_t>(bFailIfExists) ? runtime::filesystem::FileDisposition::kCreate
                                                   : runtime::filesystem::FileDisposition::kOverwriteIf;
  runtime::filesystem::File* dst_file = nullptr;
  status =
      ks->file_system()->OpenFile(nullptr, dst, disp, runtime::filesystem::FileAccess::kFileWriteData,
                                  false, true, &dst_file, &action);
  if (XFAILED(status) || !dst_file) {
    src_file->Destroy();
    RTKRNL_DEBUG("rtcrt_CopyFileA: failed to open dest '{}'", dst);
    return 0;
  }

  // Copy data in 64KB chunks
  constexpr size_t kBufSize = 65536;
  auto buf = std::make_unique<uint8_t[]>(kBufSize);
  uint64_t offset = 0;
  bool ok = true;
  for (;;) {
    size_t bytes_read = 0;
    status = src_file->ReadSync(std::span<uint8_t>(buf.get(), kBufSize), offset, &bytes_read);
    if (XFAILED(status) || bytes_read == 0)
      break;

    size_t bytes_written = 0;
    status = dst_file->WriteSync(std::span<const uint8_t>(buf.get(), bytes_read), offset,
                                 &bytes_written);
    if (XFAILED(status) || bytes_written != bytes_read) {
      ok = false;
      break;
    }
    offset += bytes_read;
  }

  dst_file->Destroy();
  src_file->Destroy();
  RTKRNL_DEBUG("rtcrt_CopyFileA: '{}' -> '{}' {}", src, dst, ok ? "OK" : "FAILED");
  return ok ? 1u : 0u;
}

u32 RemoveDirectoryA_entry(mapped_string lpPathName) {
  const char* path = static_cast<const char*>(lpPathName);
  bool ok = RT_KERNEL_FS()->DeletePath(path);
  if (!ok)
    RTKRNL_DEBUG("rtcrt_RemoveDirectoryA: FAILED '{}'", path);
  return ok ? 1u : 0u;
}

u32 GetFileType_entry(u32 hFile) {
  auto file = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XFile>(static_cast<uint32_t>(hFile));
  if (!file)
    return 0;  // FILE_TYPE_UNKNOWN
  return 1;    // FILE_TYPE_DISK
}

u32 GetDiskFreeSpaceExA_entry(mapped_string lpDirectoryName,
                              mapped_void lpFreeBytesAvailableToCaller,
                              mapped_void lpTotalNumberOfBytes,
                              mapped_void lpTotalNumberOfFreeBytes) {
  const char* path = static_cast<const char*>(lpDirectoryName);
  auto* entry = RT_KERNEL_FS()->ResolvePath(path);
  if (!entry) {
    RTKRNL_DEBUG("rtcrt_GetDiskFreeSpaceExA: path not found '{}'", path);
    return 0;
  }

  auto* dev = entry->device();
  uint64_t bytes_per_au =
      static_cast<uint64_t>(dev->sectors_per_allocation_unit()) * dev->bytes_per_sector();
  uint64_t total_bytes = static_cast<uint64_t>(dev->total_allocation_units()) * bytes_per_au;
  uint64_t free_bytes = static_cast<uint64_t>(dev->available_allocation_units()) * bytes_per_au;

  if (lpFreeBytesAvailableToCaller) {
    auto* out = reinterpret_cast<be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpFreeBytesAvailableToCaller)));
    out[0] = static_cast<uint32_t>(free_bytes & 0xFFFFFFFF);
    out[1] = static_cast<uint32_t>(free_bytes >> 32);
  }
  if (lpTotalNumberOfBytes) {
    auto* out = reinterpret_cast<be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpTotalNumberOfBytes)));
    out[0] = static_cast<uint32_t>(total_bytes & 0xFFFFFFFF);
    out[1] = static_cast<uint32_t>(total_bytes >> 32);
  }
  if (lpTotalNumberOfFreeBytes) {
    auto* out = reinterpret_cast<be<uint32_t>*>(
        static_cast<uint8_t*>(static_cast<void*>(lpTotalNumberOfFreeBytes)));
    out[0] = static_cast<uint32_t>(free_bytes & 0xFFFFFFFF);
    out[1] = static_cast<uint32_t>(free_bytes >> 32);
  }

  RTKRNL_DEBUG("rtcrt_GetDiskFreeSpaceExA: '{}' total={}MB free={}MB", path,
                total_bytes / (1024 * 1024), free_bytes / (1024 * 1024));
  return 1;
}

}  // namespace runtime::kernel::crt

RT_HOOK(rtcrt_CreateFileA, runtime::kernel::crt::CreateFileA_entry)
RT_HOOK(rtcrt_ReadFile, runtime::kernel::crt::ReadFile_entry)
RT_HOOK(rtcrt_WriteFile, runtime::kernel::crt::WriteFile_entry)
RT_HOOK(rtcrt_SetFilePointer, runtime::kernel::crt::SetFilePointer_entry)
RT_HOOK(rtcrt_GetFileSize, runtime::kernel::crt::GetFileSize_entry)
RT_HOOK(rtcrt_GetFileSizeEx, runtime::kernel::crt::GetFileSizeEx_entry)
RT_HOOK(rtcrt_SetEndOfFile, runtime::kernel::crt::SetEndOfFile_entry)
RT_HOOK(rtcrt_FlushFileBuffers, runtime::kernel::crt::FlushFileBuffers_entry)
RT_HOOK(rtcrt_DeleteFileA, runtime::kernel::crt::DeleteFileA_entry)
RT_HOOK(rtcrt_CloseHandle, runtime::kernel::crt::CloseHandle_entry)
RT_HOOK(rtcrt_FindFirstFileA, runtime::kernel::crt::FindFirstFileA_entry)
RT_HOOK(rtcrt_FindNextFileA, runtime::kernel::crt::FindNextFileA_entry)
RT_HOOK(rtcrt_FindClose, runtime::kernel::crt::FindClose_entry)
RT_HOOK(rtcrt_CreateDirectoryA, runtime::kernel::crt::CreateDirectoryA_entry)
RT_HOOK(rtcrt_MoveFileA, runtime::kernel::crt::MoveFileA_entry)
RT_HOOK(rtcrt_SetFileAttributesA, runtime::kernel::crt::SetFileAttributesA_entry)
RT_HOOK(rtcrt_GetFileAttributesA, runtime::kernel::crt::GetFileAttributesA_entry)
RT_HOOK(rtcrt_GetFileAttributesExA, runtime::kernel::crt::GetFileAttributesExA_entry)
RT_HOOK(rtcrt_SetFilePointerEx, runtime::kernel::crt::SetFilePointerEx_entry)
RT_HOOK(rtcrt_SetFileTime, runtime::kernel::crt::SetFileTime_entry)
RT_HOOK(rtcrt_CompareFileTime, runtime::kernel::crt::CompareFileTime_entry)
RT_HOOK(rtcrt_CopyFileA, runtime::kernel::crt::CopyFileA_entry)
RT_HOOK(rtcrt_RemoveDirectoryA, runtime::kernel::crt::RemoveDirectoryA_entry)
RT_HOOK(rtcrt_GetFileType, runtime::kernel::crt::GetFileType_entry)

// XAM exports -- same implementations, for games that import file I/O from xam.xex
RT_EXPORT(__imp__CreateFileA, runtime::kernel::crt::CreateFileA_entry)
RT_EXPORT(__imp__ReadFile, runtime::kernel::crt::ReadFile_entry)
RT_EXPORT(__imp__WriteFile, runtime::kernel::crt::WriteFile_entry)
RT_EXPORT(__imp__SetFilePointer, runtime::kernel::crt::SetFilePointer_entry)
RT_EXPORT(__imp__GetFileSize, runtime::kernel::crt::GetFileSize_entry)
RT_EXPORT(__imp__GetFileSizeEx, runtime::kernel::crt::GetFileSizeEx_entry)
RT_EXPORT(__imp__SetEndOfFile, runtime::kernel::crt::SetEndOfFile_entry)
RT_EXPORT(__imp__FlushFileBuffers, runtime::kernel::crt::FlushFileBuffers_entry)
RT_EXPORT(__imp__DeleteFileA, runtime::kernel::crt::DeleteFileA_entry)
RT_EXPORT(__imp__CloseHandle, runtime::kernel::crt::CloseHandle_entry)
RT_EXPORT(__imp__FindFirstFileA, runtime::kernel::crt::FindFirstFileA_entry)
RT_EXPORT(__imp__FindNextFileA, runtime::kernel::crt::FindNextFileA_entry)
RT_EXPORT(__imp__CreateDirectoryA, runtime::kernel::crt::CreateDirectoryA_entry)
RT_EXPORT(__imp__MoveFileA, runtime::kernel::crt::MoveFileA_entry)
RT_EXPORT(__imp__SetFileAttributesA, runtime::kernel::crt::SetFileAttributesA_entry)
RT_EXPORT(__imp__GetFileAttributesA, runtime::kernel::crt::GetFileAttributesA_entry)
RT_EXPORT(__imp__GetFileAttributesExA, runtime::kernel::crt::GetFileAttributesExA_entry)
RT_EXPORT(__imp__SetFilePointerEx, runtime::kernel::crt::SetFilePointerEx_entry)
RT_EXPORT(__imp__SetFileTime, runtime::kernel::crt::SetFileTime_entry)
RT_EXPORT(__imp__CompareFileTime, runtime::kernel::crt::CompareFileTime_entry)
RT_EXPORT(__imp__CopyFileA, runtime::kernel::crt::CopyFileA_entry)
RT_EXPORT(__imp__GetDiskFreeSpaceExA, runtime::kernel::crt::GetDiskFreeSpaceExA_entry)
