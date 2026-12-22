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

#pragma once

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include <runtime/filesystem.h>
#include <runtime/filesystem/wildcard.h>
#include <runtime/memory/mapped_memory.h>
#include <runtime/string/buffer.h>
#include <runtime/system/xtypes.h>
#include <runtime/thread/mutex.h>

namespace runtime::system {
class KernelState;
class XFile;
}  // namespace runtime::system

namespace runtime::filesystem {

class Device;
class File;

// Matches https://source.winehq.org/source/include/winternl.h#1591.
enum class FileAction {
  kSuperseded = 0,
  kOpened = 1,
  kCreated = 2,
  kOverwritten = 3,
  kExists = 4,
  kDoesNotExist = 5,
};

enum class FileDisposition {
  // If exist replace, else create.
  kSuperscede = 0,
  // If exist open, else error.
  kOpen = 1,
  // If exist error, else create.
  kCreate = 2,
  // If exist open, else create.
  kOpenIf = 3,
  // If exist open and overwrite, else error.
  kOverwrite = 4,
  // If exist open and overwrite, else create.
  kOverwriteIf = 5,
};

// Reuse runtime::filesystem definition.
using FileAccess = runtime::filesystem::FileAccess;

enum FileAttributeFlags : uint32_t {
  kFileAttributeNone = 0x0000,
  kFileAttributeReadOnly = 0x0001,
  kFileAttributeHidden = 0x0002,
  kFileAttributeSystem = 0x0004,
  kFileAttributeDirectory = 0x0010,
  kFileAttributeArchive = 0x0020,
  kFileAttributeDevice = 0x0040,
  kFileAttributeNormal = 0x0080,
  kFileAttributeTemporary = 0x0100,
  kFileAttributeCompressed = 0x0800,
  kFileAttributeEncrypted = 0x4000,
};

class Entry {
 public:
  virtual ~Entry();

  void Dump(runtime::string::StringBuffer* string_buffer, int indent);

  Device* device() const { return device_; }
  Entry* parent() const { return parent_; }
  const std::string& path() const { return path_; }
  const std::string& absolute_path() const { return absolute_path_; }
  const std::string& name() const { return name_; }
  uint32_t attributes() const { return attributes_; }
  size_t size() const { return size_; }
  size_t allocation_size() const { return allocation_size_; }
  uint64_t create_timestamp() const { return create_timestamp_; }
  uint64_t access_timestamp() const { return access_timestamp_; }
  uint64_t write_timestamp() const { return write_timestamp_; }
  bool delete_on_close() const { return delete_on_close_; }

  virtual bool SetAttributes([[maybe_unused]] uint64_t attributes) { return false; }
  virtual bool SetCreateTimestamp([[maybe_unused]] uint64_t timestamp) { return false; }
  virtual bool SetAccessTimestamp([[maybe_unused]] uint64_t timestamp) { return false; }
  virtual bool SetWriteTimestamp([[maybe_unused]] uint64_t timestamp) { return false; }

  // What the open files of an entry keep of it: they may outlive its device. Guarded by the global critical region.
  struct OpenState {
    Entry* entry;  // null once the entry is destroyed
    uint32_t handles;
    std::unique_ptr<Entry> removed;  // an entry deleted by its path while open: out of the tree, destroyed with its last file
  };
  // One call each per open file (File). The entry marked by SetForDeletion is deleted when its last file closes.
  std::shared_ptr<OpenState> AddHandle();
  static void RemoveHandle(const std::shared_ptr<OpenState>& state, bool delete_on_close);
  // Told the absolute path of each file the guest deletes (not of those the host removed). Called with or without the global critical
  // region held: must take no lock that is held while asking for it.
  using DeletedListener = void (*)(const std::string& absolute_path);
  static void set_deleted_listener(DeletedListener listener);
  static void NotifyDeleted(const std::string& absolute_path);
  // FileDispositionInformation: refused on a read-only device, a device root and a directory that is not empty.
  X_STATUS SetForDeletion(bool delete_on_close);

  bool is_read_only() const;

  Entry* GetChild(const std::string_view name);
  /// Walks @p path component-by-component starting from this entry.
  /// Returns this entry when @p path is empty (i.e. zero path components),
  /// nullptr if any intermediate component does not exist.
  Entry* ResolvePath(const std::string_view path);

  const std::vector<std::unique_ptr<Entry>>& children() const { return children_; }
  size_t child_count() const { return children_.size(); }
  // Next child after *cursor (0: from the start). Children deleted or added between two calls neither hide nor repeat others.
  Entry* IterateChildren(const runtime::filesystem::WildcardEngine& engine, size_t* cursor);

  Entry* CreateEntry(const std::string_view name, uint32_t attributes);
  bool Delete(Entry* entry);
  bool Delete();
  virtual bool Truncate() { return false; }
  // Moves the entry under new_parent (same device) as name. An existing file is replaced only if asked and not open.
  X_STATUS MoveTo(Entry* new_parent, const std::string_view name, bool replace_existing);
  void Touch();

  // If successful, out_file points to a new file. When finished, call
  // file->Destroy()
  virtual X_STATUS Open(uint32_t desired_access, File** out_file) = 0;

  virtual bool can_map() const { return false; }
  virtual std::unique_ptr<memory::MappedMemory> OpenMapped(memory::MappedMemory::Mode mode,
                                                           size_t offset = 0, size_t length = 0) {
    (void)mode;
    (void)offset;
    (void)length;
    return nullptr;
  }
  virtual void update() { return; }

 protected:
  Entry(Device* device, Entry* parent, const std::string_view path);

  // The only way into children_: numbers the child for IterateChildren.
  Entry* Adopt(std::unique_ptr<Entry> child);

  virtual std::unique_ptr<Entry> CreateEntryInternal(const std::string_view name,
                                                     uint32_t attributes) {
    (void)name;
    (void)attributes;
    return nullptr;
  }
  virtual bool DeleteEntryInternal(Entry* entry) {
    (void)entry;
    return false;
  }
  // Directories: nothing inside, as far as the device knows.
  virtual bool IsEmpty() const { return children_.empty(); }
  // After a move, name_ and parent_ being up to date.
  virtual void OnMoved() {}
  virtual X_STATUS RenameEntryInternal(const std::vector<std::string_view>& path_parts) {
    (void)path_parts;
    return X_STATUS_NOT_SUPPORTED;
  }

  runtime::thread::global_critical_region global_critical_region_;
  Device* device_;
  Entry* parent_;
  std::string path_;
  std::string absolute_path_;
  std::string name_;
  uint32_t attributes_;  // FileAttributeFlags
  size_t size_;
  size_t allocation_size_;
  uint64_t create_timestamp_;
  uint64_t access_timestamp_;
  uint64_t write_timestamp_;
  std::vector<std::unique_ptr<Entry>> children_;
  bool delete_on_close_ = false;

 private:
  void UpdatePath();
  // Destroys an entry taken out of the tree, or leaves it to its open files.
  static void Discard(std::unique_ptr<Entry> entry);

  size_t order_ = 0;             // among the children of the parent, always increasing
  size_t last_child_order_ = 0;
  std::shared_ptr<OpenState> open_state_;  // created by the first AddHandle
};

}  // namespace runtime::filesystem
