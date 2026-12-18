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

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <set>
#include <utility>
#include <vector>

#include <runtime/logging.h>

#include <runtime/chrono/clock.h>
#include <runtime/stream.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/util/string_utils.h>  // For TranslateAnsiStringAddress
#include <runtime/system/xobject.h>
// #include <runtime/kernel/xboxkrnl/private.h>  // TODO: JIT only
#include <runtime/system/xenumerator.h>
#include <runtime/system/xevent.h>
#include <runtime/system/xfile.h>
#include <runtime/system/xmodule.h>
#include <runtime/system/xmutant.h>
#include <runtime/system/xnotifylistener.h>
#include <runtime/system/xsemaphore.h>
#include <runtime/system/xsymboliclink.h>
#include <runtime/system/xthread.h>

namespace runtime::system {

XObject::XObject(Type type) : kernel_state_(nullptr), pointer_ref_count_(1), type_(type) {
  handles_.reserve(10);
}

XObject::XObject(KernelState* kernel_state, Type type)
    : kernel_state_(kernel_state),
      type_(type),
      pointer_ref_count_(1),
      guest_object_ptr_(0),
      allocated_guest_object_(false) {
  handles_.reserve(10);

  // TODO: Assert kernel_state != nullptr in this constructor.
  if (kernel_state) {
    kernel_state->object_table()->AddHandle(this, nullptr);
  }
}

XObject::~XObject() {
  // TODO: these are being asserted true... find out why
  // assert_true(handles_.empty());
  // assert_zero(pointer_ref_count_);

  if (allocated_guest_object_) {
    uint32_t ptr = guest_object_ptr_ - sizeof(X_OBJECT_HEADER);
    auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(ptr);

    // Free the object creation info
    if (header->object_type_ptr) {
      memory()->SystemHeapFree(header->object_type_ptr);
    }

    memory()->SystemHeapFree(ptr);
  }
}

runtime::Runtime* XObject::emulator() const {
  return kernel_state_->emulator_;
}
KernelState* XObject::kernel_state() const {
  return kernel_state_;
}
runtime::memory::Memory* XObject::memory() const {
  return kernel_state_->memory();
}

XObject::Type XObject::type() const {
  return type_;
}

void XObject::RetainHandle() {
  kernel_state_->object_table()->RetainHandle(handles_[0]);
}

bool XObject::ReleaseHandle() {
  // FIXME: Return true when handle is actually released.
  return kernel_state_->object_table()->ReleaseHandle(handles_[0]) == X_STATUS_SUCCESS;
}

void XObject::Retain() {
  ++pointer_ref_count_;
}

void XObject::Release() {
  if (--pointer_ref_count_ == 0) {
    delete this;
  }
}

X_STATUS XObject::Delete() {
  if (kernel_state_ == nullptr) {
    // Fake return value for api-scanner
    return X_STATUS_SUCCESS;
  } else {
    if (!name_.empty()) {
      kernel_state_->object_table()->RemoveNameMapping(name_);
    }
    return kernel_state_->object_table()->RemoveHandle(handles_[0]);
  }
}

bool XObject::SaveObject(stream::ByteStream* stream) {
  stream->Write<uint32_t>(allocated_guest_object_);
  stream->Write<uint32_t>(guest_object_ptr_);

  stream->Write(uint32_t(handles_.size()));
  stream->Write(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  return true;
}

bool XObject::RestoreObject(stream::ByteStream* stream) {
  allocated_guest_object_ = stream->Read<uint32_t>() > 0;
  guest_object_ptr_ = stream->Read<uint32_t>();

  handles_.resize(stream->Read<uint32_t>());
  stream->Read(&handles_[0], handles_.size() * sizeof(X_HANDLE));

  // Restore our pointer to our handles in the object table.
  for (size_t i = 0; i < handles_.size(); i++) {
    kernel_state_->object_table()->RestoreHandle(handles_[i], this);
  }

  return true;
}

object_ref<XObject> XObject::Restore(KernelState* kernel_state, Type type,
                                     stream::ByteStream* stream) {
  switch (type) {
    case Type::Enumerator:
      break;
    case Type::Event:
      return XEvent::Restore(kernel_state, stream);
    case Type::File:
      return XFile::Restore(kernel_state, stream);
    case Type::IOCompletion:
      break;
    case Type::Module:
      return XModule::Restore(kernel_state, stream);
    case Type::Mutant:
      return XMutant::Restore(kernel_state, stream);
    case Type::NotifyListener:
      return XNotifyListener::Restore(kernel_state, stream);
    case Type::Semaphore:
      return XSemaphore::Restore(kernel_state, stream);
    case Type::Session:
      break;
    case Type::Socket:
      break;
    case Type::SymbolicLink:
      return XSymbolicLink::Restore(kernel_state, stream);
    case Type::Thread:
      return XThread::Restore(kernel_state, stream);
    case Type::Timer:
      break;
    case Type::Undefined:
      break;
  }

  assert_always("No restore handler exists for this object!");
  return nullptr;
}

void XObject::SetAttributes(uint32_t obj_attributes_ptr) {
  if (!obj_attributes_ptr) {
    return;
  }

  auto name = util::TranslateAnsiStringAddress(
      memory(),
      memory::load_and_swap<uint32_t>(memory()->TranslateVirtual(obj_attributes_ptr + 4)));
  if (!name.empty()) {
    name_ = std::string(name);
    kernel_state_->object_table()->AddNameMapping(name_, handles_[0]);
  }
}

uint32_t XObject::TimeoutTicksToMs(int64_t timeout_ticks) {
  if (timeout_ticks > 0) {
    // Absolute time, based on January 1, 1601.
    // TODO(benvanik): convert time to relative time.
    assert_always();
    return 0;
  } else if (timeout_ticks < 0) {
    // Relative time.
    return (uint32_t)(-timeout_ticks / 10000);  // Ticks -> MS
  } else {
    return 0;
  }
}

namespace {
// Attente découpée (XThread::WaitSlice) : l'arrêt d'un fil est vu même pendant une attente sans délai.
template <class Wait, class TimedOut>
auto SlicedWait(std::chrono::milliseconds left, Wait wait, TimedOut timed_out) {
  for (;;) {
    const auto step = XThread::WaitSlice(left);
    auto result = wait(step);
    if (!timed_out(result) || step == left) return result;
    XThread::CheckTitleTermination();
    if (left != std::chrono::milliseconds::max()) left -= step;
  }
}
}  // namespace

X_STATUS XObject::Wait(uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                       uint64_t* opt_timeout) {
  auto wait_handle = GetWaitHandle();
  if (!wait_handle) {
    // Object doesn't support waiting.
    return X_STATUS_SUCCESS;
  }

  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  XThread::CheckTitleTermination();
  // Diagnostic (RT_LOG_WAITS=1) : carte des attentes noyau. Une seule ligne par couple
  // (thread, handle), avec le delai demande et le resultat. Sert a identifier un interblocage
  // d'initialisation : XAM laisse tous ses threads invites en attente d'objets que rien ne
  // signale. Inactif par defaut, aucun effet sur le comportement.
  static const bool log_wait = std::getenv("RT_LOG_WAITS") != nullptr;
  uint64_t wait_ms = 0;
  auto result = SlicedWait(
      timeout_ms, [&](auto step) { return runtime::thread::Wait(wait_handle, alertable ? true : false, step); },
      [](auto r) { return r == runtime::thread::WaitResult::kTimeout; });
  if (log_wait) {
    static std::mutex mu;
    static std::set<std::pair<uint64_t, uint32_t>> seen;
    static long n = 0;
    const uint64_t tid = runtime::thread::current_thread_id();
    const uint32_t h = handle();
    bool first = false;
    {
      std::lock_guard<std::mutex> lock(mu);
      first = seen.insert({tid, h}).second && ++n <= 500;
    }
    if (first) {
      const char* what = "?";
      switch (type()) {
        case Type::Event: what = "Event"; break;
        case Type::Mutant: what = "Mutant"; break;
        case Type::Semaphore: what = "Semaphore"; break;
        case Type::IOCompletion: what = "IOCompletion"; break;
        case Type::NotifyListener: what = "NotifyListener"; break;
        case Type::File: what = "File"; break;
        case Type::Enumerator: what = "Enumerator"; break;
        case Type::Module: what = "Module"; break;
        case Type::Socket: what = "Socket"; break;
        default: break;
      }
      const char* res = result == runtime::thread::WaitResult::kSuccess   ? "signale"
                        : result == runtime::thread::WaitResult::kTimeout ? "delai"
                                                                     : "autre";
      if (opt_timeout) {
        wait_ms = TimeoutTicksToMs(*opt_timeout);
        RTSYS_INFO("[wait] {} handle={:08X} thread=0x{:X} delai={}ms -> {}", what, h, tid, wait_ms,
                    res);
      } else {
        RTSYS_INFO("[wait] {} handle={:08X} thread=0x{:X} sans delai -> {}", what, h, tid, res);
      }
    }
  }
  XThread::CheckTitleTermination();
  switch (result) {
    case runtime::thread::WaitResult::kSuccess:
      WaitCallback();
      return X_STATUS_SUCCESS;
    case runtime::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case runtime::thread::WaitResult::kTimeout:
      runtime::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case runtime::thread::WaitResult::kAbandoned:
    case runtime::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::SignalAndWait(XObject* signal_object, XObject* wait_object, uint32_t wait_reason,
                                uint32_t processor_mode, uint32_t alertable,
                                uint64_t* opt_timeout) {
  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  // Rien a attendre : l'attente est satisfaite d'emblee.
  if (!wait_object->GetWaitHandle()) {
    return X_STATUS_SUCCESS;
  }

  auto result =
      runtime::thread::SignalAndWait(signal_object->GetWaitHandle(), wait_object->GetWaitHandle(),
                                 alertable ? true : false, timeout_ms);
  switch (result) {
    case runtime::thread::WaitResult::kSuccess:
      wait_object->WaitCallback();
      return X_STATUS_SUCCESS;
    case runtime::thread::WaitResult::kUserCallback:
      // Or X_STATUS_ALERTED?
      return X_STATUS_USER_APC;
    case runtime::thread::WaitResult::kTimeout:
      runtime::thread::MaybeYield();
      return X_STATUS_TIMEOUT;
    default:
    case runtime::thread::WaitResult::kAbandoned:
    case runtime::thread::WaitResult::kFailed:
      return X_STATUS_ABANDONED_WAIT_0;
  }
}

X_STATUS XObject::WaitMultiple(uint32_t count, XObject** objects, uint32_t wait_type,
                               uint32_t wait_reason, uint32_t processor_mode, uint32_t alertable,
                               uint64_t* opt_timeout) {
  // Un objet sans handle d'attente (rien a attendre) est considere comme signale.
  // WaitAny : le premier tel objet satisfait l'attente ; WaitAll : il est simplement ignore.
  std::vector<runtime::thread::WaitHandle*> wait_handles;
  wait_handles.reserve(count);
  std::vector<uint32_t> wait_indices;
  wait_indices.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    auto* handle = objects[i]->GetWaitHandle();
    if (!handle) {
      if (wait_type) {
        objects[i]->WaitCallback();
        return X_STATUS(i);
      }
      continue;
    }
    wait_handles.push_back(handle);
    wait_indices.push_back(i);
  }
  if (wait_handles.empty()) {
    return X_STATUS_SUCCESS;
  }

  auto timeout_ms = opt_timeout ? std::chrono::milliseconds(chrono::Clock::ScaleGuestDurationMillis(
                                      TimeoutTicksToMs(*opt_timeout)))
                                : std::chrono::milliseconds::max();

  XThread::CheckTitleTermination();
  if (wait_type) {
    auto result = SlicedWait(
        timeout_ms, [&](auto step) { return runtime::thread::WaitAny(wait_handles, alertable ? true : false, step); },
        [](auto r) { return r.first == runtime::thread::WaitResult::kTimeout; });
    XThread::CheckTitleTermination();
    switch (result.first) {
      case runtime::thread::WaitResult::kSuccess:
        objects[wait_indices[result.second]]->WaitCallback();

        return X_STATUS(wait_indices[result.second]);
      case runtime::thread::WaitResult::kUserCallback:
        // Or X_STATUS_ALERTED?
        return X_STATUS_USER_APC;
      case runtime::thread::WaitResult::kTimeout:
        runtime::thread::MaybeYield();
        return X_STATUS_TIMEOUT;
      default:
      case runtime::thread::WaitResult::kAbandoned:
        return X_STATUS(X_STATUS_ABANDONED_WAIT_0 +
                        (result.second < wait_indices.size() ? wait_indices[result.second]
                                                             : result.second));
      case runtime::thread::WaitResult::kFailed:
        return X_STATUS_UNSUCCESSFUL;
    }
  } else {
    auto result = SlicedWait(
        timeout_ms, [&](auto step) { return runtime::thread::WaitAll(wait_handles, alertable ? true : false, step); },
        [](auto r) { return r == runtime::thread::WaitResult::kTimeout; });
    XThread::CheckTitleTermination();
    switch (result) {
      case runtime::thread::WaitResult::kSuccess:
        for (uint32_t i : wait_indices) {
          objects[i]->WaitCallback();
        }

        return X_STATUS_SUCCESS;
      case runtime::thread::WaitResult::kUserCallback:
        // Or X_STATUS_ALERTED?
        return X_STATUS_USER_APC;
      case runtime::thread::WaitResult::kTimeout:
        runtime::thread::MaybeYield();
        return X_STATUS_TIMEOUT;
      default:
      case runtime::thread::WaitResult::kAbandoned:
      case runtime::thread::WaitResult::kFailed:
        return X_STATUS_ABANDONED_WAIT_0;
    }
  }
}

uint8_t* XObject::CreateNative(uint32_t size) {
  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();

  uint32_t total_size = size + sizeof(X_OBJECT_HEADER);

  auto mem = memory()->SystemHeapAlloc(total_size);
  if (!mem) {
    // Out of memory!
    return nullptr;
  }

  allocated_guest_object_ = true;
  memory()->Zero(mem, total_size);
  SetNativePointer(mem + sizeof(X_OBJECT_HEADER), true);

  auto header = memory()->TranslateVirtual<X_OBJECT_HEADER*>(mem);

  auto object_type = memory()->SystemHeapAlloc(sizeof(X_OBJECT_TYPE));
  if (object_type) {
    // Set it up in the header.
    // Some kernel method is accessing this struct and dereferencing a member
    // @ offset 0x14
    header->object_type_ptr = object_type;
  }

  return memory()->TranslateVirtual(guest_object_ptr_);
}

void XObject::SetNativePointer(uint32_t native_ptr, bool uninitialized) {
  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();

  // If hit: We've already setup the native ptr with CreateNative!
  assert_zero(guest_object_ptr_);

  auto header = kernel_state_->memory()->TranslateVirtual<X_DISPATCH_HEADER*>(native_ptr);

  // Memory uninitialized, so don't bother with the check.
  if (!uninitialized) {
    assert_true(!(header->wait_list_blink & 0x1));
  }

  // Stash pointer in struct.
  // FIXME: This assumes the object has a dispatch header (some don't!)
  StashHandle(header, handle());

  guest_object_ptr_ = native_ptr;
}

object_ref<XObject> XObject::GetNativeObject(KernelState* kernel_state, void* native_ptr,
                                             int32_t as_type) {
  assert_not_null(native_ptr);

  // Unfortunately the XDK seems to inline some KeInitialize calls, meaning
  // we never see it and just randomly start getting passed events/timers/etc.
  // Luckily it seems like all other calls (Set/Reset/Wait/etc) are used and
  // we don't have to worry about PPC code poking the struct. Because of that,
  // we init on first use, store our handle in the struct, and dereference it
  // each time.
  // We identify this by setting wait_list_flink to a magic value. When set,
  // wait_list_blink will hold a handle to our object.

  auto global_lock = runtime::thread::global_critical_region::AcquireDirect();

  auto header = reinterpret_cast<X_DISPATCH_HEADER*>(native_ptr);

  if (as_type == -1) {
    as_type = header->type;
  }

  const uint32_t guest_ptr = kernel_state->memory()->HostToGuestVirtual(native_ptr);

  if (header->wait_list_flink == kXObjSignature) {
    // Already initialized.
    // TODO: assert if the type of the object != as_type
    uint32_t handle = header->wait_list_blink;
    auto object = kernel_state->object_table()->LookupObject<XObject>(handle);

    // A stale header (handle since reassigned) may resolve to an unrelated
    // object: reject it when that object is bound to another guest struct,
    // and treat the header as a first use (fresh object created below).
    // Objects stashed without a bound struct (guest_object() == 0, e.g. a
    // timer attached to its KTIMER by an external KeInitializeTimerEx hook)
    // cannot be checked and are trusted as before.
    if (object && (object->guest_object() == guest_ptr || object->guest_object() == 0)) {
      // TODO(benvanik): assert nothing has been changed in the struct.
      return object;
    }
  }
  {
    // First use, create new.
    // https://www.nirsoft.net/kernel_struct/vista/KOBJECTS.html
    XObject* object = nullptr;
    switch (as_type) {
      case 0:  // EventNotificationObject
      case 1:  // EventSynchronizationObject
      {
        auto ev = new XEvent(kernel_state);
        ev->InitializeNative(native_ptr, header);
        object = ev;
      } break;
      case 2:  // MutantObject
      {
        auto mutant = new XMutant(kernel_state);
        mutant->InitializeNative(native_ptr, header);
        object = mutant;
      } break;
      case 5:  // SemaphoreObject
      {
        auto sem = new XSemaphore(kernel_state);
        auto success = sem->InitializeNative(native_ptr, header);
        // Can't report failure to the guest at late initialization:
        assert_true(success);
        object = sem;
      } break;
      case 3:   // ProcessObject
      case 4:   // QueueObject
      case 6:   // ThreadObject
      case 7:   // GateObject
      case 8:   // TimerNotificationObject
      case 9:   // TimerSynchronizationObject
      case 18:  // ApcObject
      case 19:  // DpcObject
      case 20:  // DeviceQueueObject
      case 21:  // EventPairObject
      case 22:  // InterruptObject
      case 23:  // ProfileObject
      case 24:  // ThreadedDpcObject
      default:
        assert_always();
        return NULL;
    }

    // Bind the object to its guest struct (guest address) and stash the
    // handle in it, so later lookups can validate the header.
    // FIXME: This assumes the object contains a dispatch header (some don't!)
    object->SetNativePointer(guest_ptr, true);

    return object_ref<XObject>(object);
  }
}

}  // namespace runtime::system
