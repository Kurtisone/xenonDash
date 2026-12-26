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

#include <algorithm>

#include <runtime/filesystem.h>
#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/string/utf8.h>

namespace runtime::filesystem {

namespace {

// 0 when the host filesystem cannot be queried.
uint32_t HostClusters(const std::filesystem::path& path, uint32_t cluster_bytes, bool free_only) {
  std::error_code ec;
  const auto space = std::filesystem::space(path, ec);
  if (ec) return 0;
  const uint64_t bytes = free_only ? space.available : space.capacity;
  return static_cast<uint32_t>(std::min<uint64_t>(bytes / cluster_bytes, UINT32_MAX));
}

}  // namespace

uint32_t HostPathDevice::total_allocation_units() const {
  return HostClusters(host_path_, sectors_per_allocation_unit() * bytes_per_sector(), false);
}

uint32_t HostPathDevice::available_allocation_units() const {
  return HostClusters(host_path_, sectors_per_allocation_unit() * bytes_per_sector(), true);
}

HostPathDevice::HostPathDevice(const std::string_view mount_path,
                               const std::filesystem::path& host_path, bool read_only,
                               bool allow_share_delete)
    : Device(mount_path),
      name_("STFS"),
      host_path_(host_path),
      read_only_(read_only),
      allow_share_delete_(allow_share_delete) {}

HostPathDevice::~HostPathDevice() = default;

bool HostPathDevice::Initialize() {
  std::error_code ec;  // no exception: this runs under guest frames
  if (!std::filesystem::exists(host_path_, ec)) {
    if (!read_only_) {
      // Create the path.
      std::filesystem::create_directories(host_path_, ec);
      if (ec) {
        RTFS_ERROR("Failed to create host path '{}': {}", runtime::path_to_utf8(host_path_), ec.message());
        return false;
      }
    } else {
      RTFS_ERROR("Host path does not exist");
      return false;
    }
  }

  auto root_entry = new HostPathEntry(this, nullptr, "", host_path_);
  root_entry->attributes_ = kFileAttributeDirectory;
  root_entry_ = std::unique_ptr<Entry>(root_entry);
  PopulateEntry(root_entry);

  return true;
}

void HostPathDevice::Dump(string::StringBuffer* string_buffer) {
  auto global_lock = global_critical_region_.Acquire();
  root_entry_->Dump(string_buffer, 0);
}

Entry* HostPathDevice::ResolvePath(const std::string_view path) {
  // The filesystem will have stripped our prefix off already, so the path will
  // be in the form:
  // some\PATH.foo
  auto* resolved = root_entry_->ResolvePath(path);
  if (resolved) {
    return resolved;
  }

  // Fallback to a lazy case-insensitive host lookup when an entry is missing
  // from the in-memory tree (for example because casing differs on Linux).
  auto* current_entry = static_cast<HostPathEntry*>(root_entry_.get());
  for (const auto& part : runtime::string::utf8_split_path(path)) {
    if (part.empty()) {
      continue;
    }

    auto* child = current_entry->GetChild(part);
    if (!child) {
      // Stat the exact name first: enumerating a directory of hundreds of
      // archives costs milliseconds a walk. Only casing mismatch reaches
      // the scan below.
      const auto exact_path = current_entry->host_path() / runtime::to_path(part);
      runtime::filesystem::FileInfo exact_info;
      if (runtime::filesystem::GetInfo(exact_path, &exact_info)) {
        auto* exact_child = HostPathEntry::Create(this, current_entry, exact_path, exact_info);
        if (!exact_child) {
          return nullptr;
        }
        current_entry = AddChild(current_entry, exact_child);
        continue;
      }

      auto child_infos = runtime::filesystem::ListFiles(current_entry->host_path());
      auto match = std::find_if(child_infos.begin(), child_infos.end(), [&](const auto& info) {
        return runtime::string::utf8_equal_case(runtime::path_to_utf8(info.name), part);
      });
      if (match == child_infos.end()) {
        return nullptr;
      }

      auto new_child = HostPathEntry::Create(this, current_entry,
                                             current_entry->host_path() / match->name, *match);
      if (!new_child) {
        return nullptr;
      }
      child = AddChild(current_entry, new_child);
    }

    current_entry = static_cast<HostPathEntry*>(child);
  }

  return current_entry;
}

// Takes child, unless another thread has found the same file meanwhile: returns the one that is in the tree.
HostPathEntry* HostPathDevice::AddChild(HostPathEntry* parent_entry, HostPathEntry* child) {
  std::unique_ptr<Entry> owned(child);
  auto global_lock = global_critical_region_.Acquire();
  if (Entry* existing = parent_entry->GetChild(child->name())) {
    return static_cast<HostPathEntry*>(existing);
  }
  parent_entry->Adopt(std::move(owned));
  return child;
}

void HostPathDevice::PopulateEntry(HostPathEntry* parent_entry, bool in_link) {
  auto child_infos = runtime::filesystem::ListFiles(parent_entry->host_path());
  for (auto& child_info : child_infos) {
    auto child = HostPathEntry::Create(this, parent_entry,
                                       parent_entry->host_path() / child_info.name, child_info);
    parent_entry->Adopt(std::unique_ptr<Entry>(child));

    if (child_info.type == runtime::filesystem::FileInfo::Type::kDirectory) {
      // Links to a parent, or directories that link to each other, would be walked without end: such a link stays listed, its content is
      // found on demand (ResolvePath).
      std::error_code ec;
      const bool link = std::filesystem::is_symlink(child->host_path(), ec);
      if (link) {
        if (in_link) {
          continue;
        }
        const auto target = std::filesystem::canonical(child->host_path(), ec);
        const auto parent = std::filesystem::canonical(parent_entry->host_path(), ec);
        if (ec || std::mismatch(target.begin(), target.end(), parent.begin(), parent.end()).first == target.end()) {
          continue;
        }
      }
      PopulateEntry(child, in_link || link);
    }
  }
}

}  // namespace runtime::filesystem
