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

#include <runtime/kernel/xam/module.h>
#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/string.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xtypes.h>


#include <fmt/format.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

// https://github.com/LestaD/SourceEngine2007/blob/master/se2007/engine/xboxsystem.cpp#L518
uint32_t xeXamEnumerate(uint32_t handle, uint32_t flags, mapped_void buffer_ptr,
                        uint32_t buffer_size, uint32_t* items_returned, uint32_t overlapped_ptr) {
  assert_true(flags == 0);

  auto e = RT_KERNEL_OBJECTS()->LookupObject<XEnumerator>(handle);
  if (!e) {
    return X_ERROR_INVALID_HANDLE;
  }

  auto run = [e, buffer_ptr](uint32_t& extended_error, uint32_t& length) -> X_RESULT {
    X_RESULT result;
    uint32_t item_count = 0;
    if (!buffer_ptr) {
      result = X_ERROR_INVALID_PARAMETER;
    } else {
      result = e->WriteItems(buffer_ptr.guest_address(), buffer_ptr.as<uint8_t*>(), &item_count);
    }
    extended_error = X_HRESULT_FROM_WIN32(result);
    length = item_count;
    return result;
  };

  if (items_returned) {
    assert_true(!overlapped_ptr);
    uint32_t extended_error;
    uint32_t item_count;
    X_RESULT result = run(extended_error, item_count);
    *items_returned = result == X_ERROR_SUCCESS ? item_count : 0;
    return result;
  } else if (overlapped_ptr) {
    assert_true(!items_returned);
    RT_KERNEL_STATE()->CompleteOverlappedDeferredEx(run, overlapped_ptr);
    return X_ERROR_IO_PENDING;
  } else {
    assert_always();
    return X_ERROR_INVALID_PARAMETER;
  }
}

u32 XamEnumerate_entry(u32 handle, u32 flags, mapped_void buffer, u32 buffer_length,
                       mapped_u32 items_returned, ppc_ptr_t<XAM_OVERLAPPED> overlapped) {
  // Invalid handle: xeXamEnumerate returns before writing the count, and titles ignoring the error read it
  // (Crackdown's ad server thread then walks past its 10-record stack buffer).
  uint32_t dummy = 0;
  auto result =
      xeXamEnumerate(handle, flags, buffer, buffer_length,
                     !overlapped.guest_address() ? &dummy : nullptr, overlapped.guest_address());
  if (!overlapped && items_returned) {
    *items_returned = dummy;
  }
  return result;
}

// Largest private block accepted; titles' wrappers ask for a few KB.
constexpr uint32_t kMaxEnumeratorPrivateSize = 1 << 20;

// Lists served by a system app (marketplace, music player...). No such app exists here, so the list is
// empty and XamEnumerate answers "no more files". Failing the creation instead leaves a title that
// waits for the answer stuck. The zeroed private block after X_KENUMERATOR belongs to the title: it
// gets it from XamGetPrivateEnumStructureFromHandle and writes its request there.
u32 XamCreateEnumeratorHandle_entry(u32 user_index, u32 app_id, u32 open_message, u32 close_message,
                                    u32 private_size, u32 items_per_enumerate, u32 flags,
                                    mapped_u32 out_handle) {
  if (!out_handle || private_size > kMaxEnumeratorPrivateSize) {
    return X_ERROR_INVALID_PARAMETER;
  }
  *out_handle = 0;

  auto e = make_object<XStaticUntypedEnumerator>(RT_KERNEL_STATE(), items_per_enumerate, 0);
  auto result = e->Initialize(user_index, app_id, open_message, close_message, flags, private_size,
                              nullptr);
  if (XFAILED(result)) {
    e->ReleaseHandle();
    return result;
  }

  RTKRNL_DEBUG("XamCreateEnumeratorHandle: app {:02X} message {:08X}, {} private bytes: empty list",
               uint32_t(app_id), uint32_t(open_message), uint32_t(private_size));
  *out_handle = e->handle();
  return X_ERROR_SUCCESS;
}

u32 XamGetPrivateEnumStructureFromHandle_entry(u32 handle, mapped_u32 out_object_ptr) {
  auto e = RT_KERNEL_OBJECTS()->LookupObject<XEnumerator>(handle);
  if (!e) {
    return X_STATUS_INVALID_HANDLE;
  }

  // Caller takes the reference.
  // It's released in ObDereferenceObject.
  e->RetainHandle();

  if (out_object_ptr.guest_address()) {
    *out_object_ptr = e->guest_object();
  }

  return X_STATUS_SUCCESS;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamEnumerate, runtime::kernel::xam::XamEnumerate_entry)
RT_EXPORT(__imp__XamCreateEnumeratorHandle, runtime::kernel::xam::XamCreateEnumeratorHandle_entry)
RT_EXPORT(__imp__XamGetPrivateEnumStructureFromHandle,
           runtime::kernel::xam::XamGetPrivateEnumStructureFromHandle_entry)
