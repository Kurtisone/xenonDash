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

#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xnotifylistener.h>
#include <runtime/system/xtypes.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

uint32_t xeXamNotifyCreateListener(uint64_t mask, uint32_t is_system, uint32_t max_version) {
  assert_true(max_version < 11);

  if (max_version > 10) {
    max_version = 10;
  }

  auto listener = object_ref<XNotifyListener>(new XNotifyListener(RT_KERNEL_STATE()));
  listener->Initialize(mask, max_version);

  // Handle ref is incremented, so return that.
  uint32_t handle = listener->handle();

  RTKRNL_DEBUG(
      "XamNotifyCreateListener(mask={:#018x}, is_system={}, max_version={}) -> handle={:08X}", mask,
      is_system, max_version, handle);

  return handle;
}

u32 XamNotifyCreateListener_entry(u64 mask, u32 max_version) {
  return xeXamNotifyCreateListener(mask, 0, max_version);
}

u32 XamNotifyCreateListenerInternal_entry(u64 mask, u32 is_system, u32 max_version) {
  return xeXamNotifyCreateListener(mask, is_system, max_version);
}

// https://github.com/CodeAsm/ffplay360/blob/master/Common/AtgSignIn.cpp
u32 XNotifyGetNext_entry(u32 handle, u32 match_id, mapped_u32 id_ptr, mapped_u32 param_ptr) {
  if (param_ptr) {
    *param_ptr = 0;
  }

  if (!id_ptr) {
    return 0;
  }
  *id_ptr = 0;

  // Grab listener.
  auto listener = RT_KERNEL_OBJECTS()->LookupObject<XNotifyListener>(handle);
  if (!listener) {
    return 0;
  }

  bool dequeued = false;
  uint32_t id = 0;
  uint32_t param = 0;
  if (match_id) {
    // Asking for a specific notification
    id = match_id;
    dequeued = listener->DequeueNotification(match_id, &param);
  } else {
    // Just get next.
    dequeued = listener->DequeueNotification(&id, &param);
  }

  *id_ptr = dequeued ? id : 0;
  // param_ptr may be null - 555307F0 Demo explicitly passes nullptr in the
  // code.
  // https://github.com/xenia-project/xenia/pull/1577
  if (param_ptr) {
    *param_ptr = dequeued ? param : 0;
  }

  if (dequeued) {
    RTKRNL_NOISY_DEBUG("XNotifyGetNext({:08X}, {:08X}) -> id={:#x}, param={}", uint32_t(handle),
                        uint32_t(match_id), id, param);
  }
  return dequeued ? 1 : 0;
}

u32 XNotifyDelayUI_entry(u32 delay_ms) {
  // Ignored.
  return 0;
}

void XNotifyPositionUI_entry(u32 position) {
  // Ignored.
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamNotifyCreateListener, runtime::kernel::xam::XamNotifyCreateListener_entry)
RT_EXPORT(__imp__XamNotifyCreateListenerInternal,
           runtime::kernel::xam::XamNotifyCreateListenerInternal_entry)
RT_EXPORT(__imp__XNotifyGetNext, runtime::kernel::xam::XNotifyGetNext_entry)
RT_EXPORT(__imp__XNotifyDelayUI, runtime::kernel::xam::XNotifyDelayUI_entry)
RT_EXPORT(__imp__XNotifyPositionUI, runtime::kernel::xam::XNotifyPositionUI_entry)

RT_EXPORT_STUB(__imp__XNotifyBroadcast);
RT_EXPORT_STUB(__imp__XNotifyQueueUI);
RT_EXPORT_STUB(__imp__XNotifyQueueUIEx);
RT_EXPORT_STUB(__imp__XNotifyRegisterArea);
RT_EXPORT_STUB(__imp__XNotifyUIGetOptions);
RT_EXPORT_STUB(__imp__XNotifyUISetOptions);
RT_EXPORT_STUB(__imp__XamNotifyCreateListenerRangeInternal);
RT_EXPORT_STUB(__imp__XamNotifyDelayUIInternal);
