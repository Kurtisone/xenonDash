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

#include <runtime/filesystem/devices/host_path_entry.h>
#include <runtime/filesystem/devices/host_path_file.h>
#include <runtime/filesystem/devices/null_file.h>

#include <runtime/filesystem.h>
#include <runtime/filesystem/device.h>
#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/memory/mapped_memory.h>
#include <runtime/string.h>

namespace runtime::filesystem {

HostPathEntry::HostPathEntry(Device* device, Entry* parent, const std::string_view path,
                             const std::filesystem::path& host_path)
    : Entry(device, parent, path), host_path_(host_path) {}

HostPathEntry::~HostPathEntry() = default;

HostPathEntry* HostPathEntry::Create(Device* device, Entry* parent,
                                     const std::filesystem::path& full_path,
                                     runtime::filesystem::FileInfo file_info) {
  auto path = runtime::string::utf8_join_guest_paths(parent->path(), runtime::path_to_utf8(file_info.name));
  auto entry = new HostPathEntry(device, parent, path, full_path);

  entry->create_timestamp_ = file_info.create_timestamp;
  entry->access_timestamp_ = file_info.access_timestamp;
  entry->write_timestamp_ = file_info.write_timestamp;
  if (file_info.type == runtime::filesystem::FileInfo::Type::kDirectory) {
    entry->attributes_ = kFileAttributeDirectory;
  } else {
    entry->attributes_ = kFileAttributeNormal;
    if (device->is_read_only()) {
      entry->attributes_ |= kFileAttributeReadOnly;
    }
    entry->size_ = file_info.total_size;
    entry->allocation_size_ = runtime::round_up(file_info.total_size, device->bytes_per_sector());
  }
  return entry;
}

X_STATUS HostPathEntry::Open(uint32_t desired_access, File** out_file) {
  if (is_read_only() &&
      (desired_access & (FileAccess::kFileWriteData | FileAccess::kFileAppendData))) {
    RTFS_ERROR("Attempting to open file for write access on read-only device");
    return X_STATUS_ACCESS_DENIED;
  }
  if (attributes_ & kFileAttributeDirectory) {
    *out_file = new NullFile(desired_access, this);
    return X_STATUS_SUCCESS;
  }
  auto file_handle = runtime::filesystem::FileHandle::OpenExisting(
      host_path_, desired_access, static_cast<HostPathDevice*>(device_)->allow_share_delete());
  if (!file_handle) {
    // TODO(benvanik): pick correct response.
    return X_STATUS_NO_SUCH_FILE;
  }
  *out_file = new HostPathFile(desired_access, this, std::move(file_handle));
  return X_STATUS_SUCCESS;
}

std::unique_ptr<memory::MappedMemory> HostPathEntry::OpenMapped(memory::MappedMemory::Mode mode,
                                                                size_t offset, size_t length) {
  return memory::MappedMemory::Open(host_path_, mode, offset, length);
}

bool HostPathEntry::Truncate() {
  if (is_read_only() || (attributes_ & kFileAttributeDirectory)) {
    return false;
  }
  auto file_handle = runtime::filesystem::FileHandle::OpenExisting(
      host_path_, FileAccess::kGenericWrite,
      static_cast<HostPathDevice*>(device_)->allow_share_delete());
  if (file_handle) {
    if (!file_handle->SetLength(0)) {
      return false;
    }
  } else {
    auto file = runtime::filesystem::OpenFile(host_path_, "wb");
    if (!file) {
      return false;
    }
    fclose(file);
  }
  size_ = 0;
  allocation_size_ = 0;
  return true;
}

std::unique_ptr<Entry> HostPathEntry::CreateEntryInternal(const std::string_view name,
                                                          uint32_t attributes) {
  auto full_path = host_path_ / runtime::to_path(name);
  if (attributes & kFileAttributeDirectory) {
    // No exception: it would unwind through guest frames (full disk, permissions, name too long).
    std::error_code ec;
    if (!std::filesystem::create_directories(full_path, ec)) {
      if (ec) {
        RTFS_ERROR("CreateEntryInternal: failed to create '{}': {}", runtime::path_to_utf8(full_path),
                    ec.message());
      }
      return nullptr;
    }
  } else {
    auto file = runtime::filesystem::OpenFile(full_path, "wb");
    if (!file) {
      return nullptr;
    }
    fclose(file);
  }
  runtime::filesystem::FileInfo file_info;
  if (!runtime::filesystem::GetInfo(full_path, &file_info)) {
    return nullptr;
  }
  return std::unique_ptr<Entry>(HostPathEntry::Create(device_, this, full_path, file_info));
}

bool HostPathEntry::DeleteEntryInternal(Entry* entry) {
  auto full_path = host_path_ / runtime::to_path(entry->name());
  std::error_code ec;  // avoid exception on remove/remove_all failure
  if (entry->attributes() & kFileAttributeDirectory) {
    // Delete entire directory and contents.
    auto removed = std::filesystem::remove_all(full_path, ec);
    if (removed < 1 || removed == static_cast<std::uintmax_t>(-1)) {
      return false;
    }
  } else {
    // Delete file.
    if (std::filesystem::is_directory(full_path, ec) || !std::filesystem::remove(full_path, ec)) {
      return false;
    }
  }
  return std::filesystem::status(full_path, ec).type() == std::filesystem::file_type::not_found;
}

X_STATUS HostPathEntry::RenameEntryInternal(const std::vector<std::string_view>& path_parts) {
  auto new_host_path = static_cast<HostPathDevice*>(device_)->host_path();
  for (const auto& path_part : path_parts) {
    new_host_path /= runtime::to_path(path_part);
  }

  std::error_code ec;
  std::filesystem::rename(host_path_, new_host_path, ec);
  if (ec) {
    RTFS_ERROR("RenameEntryInternal: failed to rename '{}' to '{}': {}",
                runtime::path_to_utf8(host_path_), runtime::path_to_utf8(new_host_path), ec.message());
    return X_STATUS_ACCESS_DENIED;
  }
  return X_STATUS_SUCCESS;
}

bool HostPathEntry::IsEmpty() const {
  // The host's word: files that no one asked for yet are not among the children.
  std::error_code ec;
  return std::filesystem::is_empty(host_path_, ec) && !ec;
}

void HostPathEntry::OnMoved() {
  host_path_ = static_cast<HostPathEntry*>(parent_)->host_path_ / runtime::to_path(name_);
}

void HostPathEntry::update() {
  runtime::filesystem::FileInfo file_info;
  if (!runtime::filesystem::GetInfo(host_path_, &file_info)) {
    return;
  }
  if (file_info.type == runtime::filesystem::FileInfo::Type::kFile) {
    size_ = file_info.total_size;
    allocation_size_ = runtime::round_up(file_info.total_size, device()->bytes_per_sector());
  }
}

void HostPathEntry::GrowSize(uint64_t end) {
  if (end <= size_) return;
  SetSize(end);
}

void HostPathEntry::SetSize(uint64_t length) {
  size_ = length;
  allocation_size_ = runtime::round_up(length, device()->bytes_per_sector());
}

bool HostPathEntry::SetAttributes(uint64_t attributes) {
  if (device_->is_read_only()) {
    return false;
  }
  attributes_ = static_cast<uint32_t>(attributes);
  return true;
}

bool HostPathEntry::SetCreateTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  create_timestamp_ = timestamp;
  return true;
}

bool HostPathEntry::SetAccessTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  access_timestamp_ = timestamp;
  return true;
}

bool HostPathEntry::SetWriteTimestamp(uint64_t timestamp) {
  if (device_->is_read_only()) {
    return false;
  }
  write_timestamp_ = timestamp;
  return true;
}

}  // namespace runtime::filesystem
