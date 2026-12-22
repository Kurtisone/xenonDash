/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2015 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include <runtime/filesystem/entry.h>
#include <runtime/system/xtypes.h>

namespace runtime::filesystem {

class File {
 public:
  // The entry outlives the file, even deleted meanwhile (Entry::OpenState), as long as its device does.
  File(uint32_t file_access, Entry* entry)
      : file_access_(file_access), entry_(entry), open_state_(entry ? entry->AddHandle() : nullptr) {}
  virtual ~File() {  // the host file is closed: may delete the entry
    if (open_state_) {
      Entry::RemoveHandle(open_state_, delete_on_close_);
    }
  }
  File(const File&) = delete;
  File& operator=(const File&) = delete;

  virtual void Destroy() = 0;

  virtual X_STATUS ReadSync(std::span<uint8_t> buffer, size_t byte_offset,
                            size_t* out_bytes_read) = 0;
  virtual X_STATUS WriteSync(std::span<const uint8_t> buffer, size_t byte_offset,
                             size_t* out_bytes_written) = 0;

  // TODO: Parameters
  virtual X_STATUS ReadAsync(std::span<uint8_t> buffer, size_t byte_offset,
                             size_t* out_bytes_read) {
    (void)buffer;
    (void)byte_offset;
    (void)out_bytes_read;

    return X_STATUS_NOT_IMPLEMENTED;
  }

  // TODO: Parameters
  virtual X_STATUS WriteAsync(std::span<const uint8_t> buffer, size_t byte_offset,
                              size_t* out_bytes_written) {
    (void)buffer;
    (void)byte_offset;
    (void)out_bytes_written;

    return X_STATUS_NOT_IMPLEMENTED;
  }

  virtual X_STATUS SetLength(size_t length) {
    (void)length;
    return X_STATUS_NOT_IMPLEMENTED;
  }

  // runtime::filesystem::FileAccess
  uint32_t file_access() const { return file_access_; }
  const Entry* entry() const { return entry_; }
  Entry* entry() { return entry_; }

  // FILE_DELETE_ON_CLOSE: the entry is marked for deletion when this file closes.
  void set_delete_on_close() { delete_on_close_ = true; }

  // Did not exist before this file opened it (VirtualFileSystem::OpenFile).
  bool created() const { return created_; }
  void set_created() { created_ = true; }

 protected:
  // runtime::filesystem::FileAccess
  uint32_t file_access_ = 0;
  Entry* entry_ = nullptr;

 private:
  std::shared_ptr<Entry::OpenState> open_state_;
  bool delete_on_close_ = false;
  bool created_ = false;
};

}  // namespace runtime::filesystem
