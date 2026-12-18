#pragma once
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

#include <memory>
#include <unordered_map>

#include <runtime/system/xobject.h>
#include <runtime/system/xtypes.h>
#include <runtime/thread.h>
#include <runtime/thread/mutex.h>

namespace runtime::system {

class XSymbolicLink : public XObject {
 public:
  static const XObject::Type kObjectType = XObject::Type::SymbolicLink;

  explicit XSymbolicLink(KernelState* kernel_state);
  ~XSymbolicLink() override;

  void Initialize(const std::string_view path, const std::string_view target);

  bool Save(stream::ByteStream* stream) override;
  static object_ref<XSymbolicLink> Restore(KernelState* kernel_state, stream::ByteStream* stream);

  const std::string& path() const { return path_; }
  const std::string& target() const { return target_; }

 private:
  XSymbolicLink();

  std::string path_;
  std::string target_;
};

}  // namespace runtime::system
