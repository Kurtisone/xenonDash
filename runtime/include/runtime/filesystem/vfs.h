/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <runtime/filesystem/device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/filesystem/file.h>
#include <runtime/cvar.h>
#include <runtime/thread/mutex.h>

RTCVAR_DECLARE(bool, allow_game_relative_writes);

namespace runtime::filesystem {

class VirtualFileSystem {
 public:
  VirtualFileSystem();
  ~VirtualFileSystem();

  bool RegisterDevice(std::unique_ptr<Device> device);
  bool UnregisterDevice(const std::string_view path);
  // Same, but hands the device back (null if absent). Open files keep raw Entry pointers into it: a caller that cannot
  // rule them out (USB stick pulled out) keeps it alive instead of destroying it.
  std::unique_ptr<Device> DetachDevice(const std::string_view path);

  bool RegisterSymbolicLink(const std::string_view path, const std::string_view target);
  bool UnregisterSymbolicLink(const std::string_view path);
  bool FindSymbolicLink(const std::string_view path, std::string& target);

  Entry* ResolvePath(const std::string_view path);

  // Diagnostic : journalise les peripheriques et liens symboliques enregistres.
  void DumpState();

  Entry* CreatePath(const std::string_view path, uint32_t attributes);
  bool DeletePath(const std::string_view path);
  // FileRenameInformation: path is absolute, or relative to root_entry when there is one.
  X_STATUS RenameEntry(Entry* entry, Entry* root_entry, const std::string_view path, bool replace_existing);

  X_STATUS OpenFile(Entry* root_entry, const std::string_view path,
                    FileDisposition creation_disposition, uint32_t desired_access,
                    bool is_directory, bool is_non_directory, File** out_file,
                    FileAction* out_action);

 private:
  runtime::thread::global_critical_region global_critical_region_;
  std::vector<std::unique_ptr<Device>> devices_;
  std::unordered_map<std::string, std::string> symlinks_;

  bool ResolveSymbolicLink(const std::string_view path, std::string& result);
};

}  // namespace runtime::filesystem
