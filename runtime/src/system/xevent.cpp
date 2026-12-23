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

#include <runtime/logging.h>
#include <runtime/stream.h>
#include <runtime/system/xevent.h>

namespace runtime::system {

XEvent::XEvent(KernelState* kernel_state) : XObject(kernel_state, kObjectType) {}

XEvent::~XEvent() = default;

void XEvent::Initialize(bool manual_reset, bool initial_state) {
  assert_false(event_);

  auto* native = this->CreateNative<X_KEVENT>();

  manual_reset_ = manual_reset;
  if (manual_reset) {
    event_ = runtime::thread::Event::CreateManualResetEvent(initial_state);
  } else {
    event_ = runtime::thread::Event::CreateAutoResetEvent(initial_state);
  }
  assert_not_null(event_);
  if (native) {
    native->header.type = manual_reset ? 0x00 : 0x01;
    ShareSignal(&native->header);
  }
}

// Guest code reads and clears SignalState in place (KeReadStateEvent, KeResetEvent inlined by the XDK).
void XEvent::ShareSignal(X_DISPATCH_HEADER* header) {
  event_->ShareGuestSignal(reinterpret_cast<std::atomic<uint32_t>*>(&header->signal_state));
}

void XEvent::InitializeNative(void* native_ptr, X_DISPATCH_HEADER* header) {
  assert_false(event_);

  switch (header->type) {
    case 0x00:  // EventNotificationObject (manual reset)
      manual_reset_ = true;
      break;
    case 0x01:  // EventSynchronizationObject (auto reset)
      manual_reset_ = false;
      break;
    default:
      assert_always();
      return;
  }

  bool initial_state = header->signal_state ? true : false;
  if (manual_reset_) {
    event_ = runtime::thread::Event::CreateManualResetEvent(initial_state);
  } else {
    event_ = runtime::thread::Event::CreateAutoResetEvent(initial_state);
  }
  assert_not_null(event_);
  ShareSignal(header);
}

void XEvent::Query(uint32_t* out_type, uint32_t* out_state) {
  if (out_type) {
    *out_type = manual_reset_ ? 0x00 : 0x01;
  }
  if (out_state) {
    // Query the live host event, not the stale guest header
    auto result = runtime::thread::Wait(event_.get(), false, std::chrono::milliseconds(0));
    if (result == runtime::thread::WaitResult::kSuccess) {
      *out_state = 1;
      // Re-signal since we consumed the signal by waiting
      event_->Set();
    } else {
      *out_state = 0;
    }
  }
}

int32_t XEvent::Set(uint32_t priority_increment, bool wait) {
  return event_->Set() ? 1 : 0;
}

int32_t XEvent::Pulse(uint32_t priority_increment, bool wait) {
  return event_->Pulse() ? 1 : 0;
}

int32_t XEvent::Reset() {
  return event_->Reset() ? 1 : 0;
}

void XEvent::Clear() {
  event_->Reset();
}

bool XEvent::Save(stream::ByteStream* stream) {
  RTSYS_DEBUG("XEvent {:08X} ({})", handle(), manual_reset_ ? "manual" : "auto");
  SaveObject(stream);

  bool signaled = true;
  auto result = runtime::thread::Wait(event_.get(), false, std::chrono::milliseconds(0));
  if (result == runtime::thread::WaitResult::kSuccess) {
    signaled = true;
  } else if (result == runtime::thread::WaitResult::kTimeout) {
    signaled = false;
  } else {
    assert_always();
  }

  if (signaled) {
    // Reset the event in-case it's an auto-reset.
    event_->Set();
  }

  stream->Write<bool>(signaled);
  stream->Write<bool>(manual_reset_);

  return true;
}

object_ref<XEvent> XEvent::Restore(KernelState* kernel_state, stream::ByteStream* stream) {
  auto evt = new XEvent(nullptr);
  evt->kernel_state_ = kernel_state;

  evt->RestoreObject(stream);
  bool signaled = stream->Read<bool>();
  evt->manual_reset_ = stream->Read<bool>();

  if (evt->manual_reset_) {
    evt->event_ = runtime::thread::Event::CreateManualResetEvent(false);
  } else {
    evt->event_ = runtime::thread::Event::CreateAutoResetEvent(false);
  }
  assert_not_null(evt->event_);

  if (signaled) {
    evt->event_->Set();
  }

  return object_ref<XEvent>(evt);
}

}  // namespace runtime::system
