#pragma once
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

#include <runtime/system/xobject.h>
#include <runtime/system/xtypes.h>
#include <runtime/thread.h>

namespace runtime::system {

// https://www.nirsoft.net/kernel_struct/vista/KEVENT.html
struct X_KEVENT {
  X_DISPATCH_HEADER header;
};
static_assert_size(X_KEVENT, 0x10);

class XEvent : public XObject {
 public:
  static const XObject::Type kObjectType = XObject::Type::Event;

  explicit XEvent(KernelState* kernel_state);
  ~XEvent() override;

  void Initialize(bool manual_reset, bool initial_state);
  void InitializeNative(void* native_ptr, X_DISPATCH_HEADER* header);

  void Query(uint32_t* out_type, uint32_t* out_state);

  int32_t Set(uint32_t priority_increment, bool wait);
  int32_t Pulse(uint32_t priority_increment, bool wait);
  int32_t Reset();
  void Clear();

  bool Save(stream::ByteStream* stream) override;
  static object_ref<XEvent> Restore(KernelState* kernel_state, stream::ByteStream* stream);

 protected:
  runtime::thread::WaitHandle* GetWaitHandle() override { return event_.get(); }

 private:
  void ShareSignal(X_DISPATCH_HEADER* header);

  bool manual_reset_ = false;
  std::unique_ptr<runtime::thread::Event> event_;
};

}  // namespace runtime::system
