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

#include <algorithm>
#include <atomic>

#include <runtime/filesystem.h>
#include <runtime/filesystem/device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/logging.h>
#include <runtime/string.h>

namespace runtime::filesystem {

Entry::Entry(Device* device, Entry* parent, const std::string_view path)
    : device_(device),
      parent_(parent),
      path_(path),
      attributes_(0),
      size_(0),
      allocation_size_(0),
      create_timestamp_(0),
      access_timestamp_(0),
      write_timestamp_(0) {
  assert_not_null(device);
  absolute_path_ = runtime::string::utf8_join_guest_paths(device->mount_path(), path);
  name_ = runtime::string::utf8_find_name_from_guest_path(path);
}

Entry::~Entry() {
  if (open_state_) {
    auto global_lock = global_critical_region_.Acquire();
    open_state_->entry = nullptr;
  }
}

std::shared_ptr<Entry::OpenState> Entry::AddHandle() {
  auto global_lock = global_critical_region_.Acquire();
  if (!open_state_) {
    open_state_ = std::make_shared<OpenState>(OpenState{this, 0});
  }
  ++open_state_->handles;
  return open_state_;
}

void Entry::RemoveHandle(const std::shared_ptr<OpenState>& state, bool delete_on_close) {
  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();
  Entry* entry = state->entry;
  if (delete_on_close && entry) {
    entry->SetForDeletion(true);
  }
  if (--state->handles) {
    return;
  }
  if (state->removed) {
    state->removed.reset();
    return;
  }
  if (!entry || !entry->delete_on_close_ || !entry->parent_) {
    return;
  }
  entry->delete_on_close_ = false;  // an entry that stays can be opened again
  // Files may have been created in a directory since it was marked: they are not swept away with it.
  if ((entry->attributes_ & kFileAttributeDirectory) && !entry->IsEmpty()) {
    RTFS_WARN("'{}' marked for deletion but not empty: kept", entry->absolute_path_);
    return;
  }
  const std::string path = entry->absolute_path_;
  if (entry->Delete()) {
    RTFS_INFO("'{}' deleted on close", path);
    NotifyDeleted(path);
  } else {
    RTFS_WARN("'{}' marked for deletion could not be deleted", path);
  }
}

namespace {
std::atomic<Entry::DeletedListener> deleted_listener{nullptr};
}

void Entry::set_deleted_listener(DeletedListener listener) {
  deleted_listener = listener;
}

void Entry::NotifyDeleted(const std::string& absolute_path) {
  if (const auto listener = deleted_listener.load()) {
    listener(absolute_path);
  }
}

void Entry::Discard(std::unique_ptr<Entry> entry) {
  for (auto& child : entry->children_) {
    Discard(std::move(child));
  }
  entry->children_.clear();
  entry->parent_ = nullptr;
  if (const auto state = entry->open_state_; state && state->handles) {
    state->removed = std::move(entry);
  }
}

X_STATUS Entry::SetForDeletion(bool delete_on_close) {
  auto global_lock = global_critical_region_.Acquire();
  if (delete_on_close) {
    if (is_read_only() || !parent_) {
      return X_STATUS_ACCESS_DENIED;
    }
    if ((attributes_ & kFileAttributeDirectory) && !IsEmpty()) {
      return X_STATUS_DIRECTORY_NOT_EMPTY;
    }
  }
  delete_on_close_ = delete_on_close;
  return X_STATUS_SUCCESS;
}

void Entry::Dump(runtime::string::StringBuffer* string_buffer, int indent) {
  for (int i = 0; i < indent; ++i) {
    string_buffer->Append(' ');
  }
  string_buffer->Append(name());
  string_buffer->Append('\n');
  for (auto& child : children_) {
    child->Dump(string_buffer, indent + 2);
  }
}

bool Entry::is_read_only() const {
  return device_->is_read_only();
}

Entry* Entry::GetChild(const std::string_view name) {
  auto global_lock = global_critical_region_.Acquire();
  // The size test is exact, not just a hint: the fold is ASCII-only, so any two
  // names it calls equal hold the same bytes per codepoint. It skips the UTF-8
  // decode for nearly every child, and a game directory can hold thousands.
  auto it = std::find_if(children_.cbegin(), children_.cend(), [&](const auto& child) {
    return child->name().size() == name.size() && runtime::string::utf8_equal_case(child->name(), name);
  });
  if (it == children_.cend()) {
    return nullptr;
  }
  return (*it).get();
}

Entry* Entry::ResolvePath(const std::string_view path) {
  // Walk the path, one separator at a time.
  Entry* entry = this;
  for (auto& part : runtime::string::utf8_split_path(path)) {
    entry = entry->GetChild(part);
    if (!entry) {
      // Not found.
      return nullptr;
    }
  }
  return entry;
}

Entry* Entry::IterateChildren(const runtime::filesystem::WildcardEngine& engine, size_t* cursor) {
  auto global_lock = global_critical_region_.Acquire();
  auto it = std::upper_bound(children_.cbegin(), children_.cend(), *cursor,
                             [](size_t order, const auto& child) { return order < child->order_; });
  for (; it != children_.cend(); ++it) {
    *cursor = (*it)->order_;
    if (engine.Match((*it)->name())) {
      return it->get();
    }
  }
  return nullptr;
}

Entry* Entry::Adopt(std::unique_ptr<Entry> child) {
  child->order_ = ++last_child_order_;
  children_.push_back(std::move(child));
  return children_.back().get();
}

Entry* Entry::CreateEntry(const std::string_view name, uint32_t attributes) {
  auto global_lock = global_critical_region_.Acquire();
  if (is_read_only()) {
    return nullptr;
  }
  if (GetChild(name)) {
    // Already exists.
    return nullptr;
  }
  auto entry = CreateEntryInternal(name, attributes);
  if (!entry) {
    return nullptr;
  }
  Entry* child = Adopt(std::move(entry));
  Touch();
  return child;
}

bool Entry::Delete(Entry* entry) {
  auto global_lock = global_critical_region_.Acquire();
  if (is_read_only()) {
    return false;
  }
  if (entry->parent() != this) {
    return false;
  }
  if (!DeleteEntryInternal(entry)) {
    return false;
  }
  for (auto it = children_.begin(); it != children_.end(); ++it) {
    if (it->get() == entry) {
      auto owned = std::move(*it);
      children_.erase(it);
      Discard(std::move(owned));
      break;
    }
  }
  Touch();
  return true;
}

bool Entry::Delete() {
  assert_not_null(parent_);
  return parent_->Delete(this);
}

X_STATUS Entry::MoveTo(Entry* new_parent, const std::string_view name, bool replace_existing) {
  auto global_lock = global_critical_region_.Acquire();
  if (!parent_ || is_read_only()) {
    return X_STATUS_ACCESS_DENIED;
  }
  if (new_parent->device_ != device_) {
    return X_STATUS_NOT_SAME_DEVICE;
  }
  if (!(new_parent->attributes_ & kFileAttributeDirectory)) {
    return X_STATUS_OBJECT_PATH_NOT_FOUND;
  }
  for (const Entry* p = new_parent; p; p = p->parent_) {
    if (p == this) {
      return X_STATUS_ACCESS_DENIED;  // a directory cannot move into itself
    }
  }

  Entry* existing = new_parent->GetChild(name);
  if (existing == this) {
    existing = nullptr;  // only the case of the name changes
  }
  if (existing) {
    if (!replace_existing) {
      return X_STATUS_OBJECT_NAME_COLLISION;
    }
    if ((existing->attributes_ & kFileAttributeDirectory) ||
        (existing->open_state_ && existing->open_state_->handles)) {
      return X_STATUS_ACCESS_DENIED;
    }
  }

  // Kept alive for the views of path_parts.
  const std::string new_path = runtime::string::utf8_join_guest_paths(new_parent->path_, name);
  const X_STATUS status = RenameEntryInternal(runtime::string::utf8_split_path(new_path));
  if (status != X_STATUS_SUCCESS) {
    return status;
  }

  // The host has replaced the target: only its entry goes.
  const auto take = [](Entry* parent, const Entry* child) -> std::unique_ptr<Entry> {
    auto& children = parent->children_;
    const auto it = std::find_if(children.begin(), children.end(), [&](const auto& c) { return c.get() == child; });
    if (it == children.end()) {
      return nullptr;
    }
    auto owned = std::move(*it);
    children.erase(it);
    return owned;
  };
  if (existing) {
    take(new_parent, existing);
  }
  if (new_parent != parent_) {
    if (auto self = take(parent_, this)) {
      new_parent->Adopt(std::move(self));
    }
    parent_ = new_parent;
  }
  name_ = std::string(name);
  UpdatePath();
  return X_STATUS_SUCCESS;
}

void Entry::UpdatePath() {
  path_ = runtime::string::utf8_join_guest_paths(parent_->path_, name_);
  absolute_path_ = runtime::string::utf8_join_guest_paths(device_->mount_path(), path_);
  OnMoved();
  for (auto& child : children_) {
    child->UpdatePath();
  }
}

void Entry::Touch() {
  // TODO(benvanik): update timestamps.
}

}  // namespace runtime::filesystem
