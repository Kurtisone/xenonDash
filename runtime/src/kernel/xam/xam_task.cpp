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
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xthread.h>
#include <runtime/system/xtypes.h>

#if RT_PLATFORM_WIN32
#include <runtime/platform.h>
#endif

#include <fmt/format.h>

namespace runtime {
namespace kernel {
namespace xam {
using namespace runtime::system;
using namespace runtime::system::xam;

struct XTASK_MESSAGE {
  be<uint32_t> unknown_00;
  be<uint32_t> unknown_04;
  be<uint32_t> unknown_08;
  be<uint32_t> callback_arg_ptr;
  be<uint32_t> event_handle;
  be<uint32_t> unknown_14;
  be<uint32_t> task_handle;
};
static_assert_size(XTASK_MESSAGE, 0x1C);

u32 XamTaskSchedule_entry(mapped_void callback, ppc_ptr_t<XTASK_MESSAGE> message,
                          mapped_u32 unknown, mapped_u32 handle_ptr) {
  // TODO(gibbed): figure out what this is for
  *handle_ptr = 12345;

  uint32_t stack_size = RT_KERNEL_STATE()->GetExecutableModule()->stack_size();

  // Stack must be aligned to 16kb pages
  stack_size = std::max((uint32_t)0x4000, ((stack_size + 0xFFF) & 0xFFFFF000));

  auto thread =
      object_ref<XThread>(new XThread(RT_KERNEL_STATE(), stack_size, 0, callback.guest_address(),
                                      message.guest_address(), 0, true));

  X_STATUS result = thread->Create();

  if (XFAILED(result)) {
    // Failed!
    RTKRNL_ERROR("XAM task creation failed: {:08X}", result);
    return result;
  }

  RTKRNL_DEBUG("XAM task ({:08X}) scheduled asynchronously", callback.guest_address());

  return X_STATUS_SUCCESS;
}

u32 XamTaskShouldExit_entry(u32 r3) {
  return 0;
}

u32 XamTaskCloseHandle_entry(u32 handle) {
  RTKRNL_DEBUG("XamTaskCloseHandle({:#x}) - stub", (uint32_t)handle);
  return X_STATUS_SUCCESS;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamTaskSchedule, runtime::kernel::xam::XamTaskSchedule_entry)
RT_EXPORT(__imp__XamTaskShouldExit, runtime::kernel::xam::XamTaskShouldExit_entry)
RT_EXPORT(__imp__XamTaskCloseHandle, runtime::kernel::xam::XamTaskCloseHandle_entry)

RT_EXPORT_STUB(__imp__XamTaskCancel);
RT_EXPORT_STUB(__imp__XamTaskCancelWaitAndCloseWaitTask);
RT_EXPORT_STUB(__imp__XamTaskCreateQueue);
RT_EXPORT_STUB(__imp__XamTaskCreateQueueEx);
RT_EXPORT_STUB(__imp__XamTaskGetAttributes);
RT_EXPORT_STUB(__imp__XamTaskGetCompletionStatus);
RT_EXPORT_STUB(__imp__XamTaskGetCurrentTask);
RT_EXPORT_STUB(__imp__XamTaskGetStatus);
RT_EXPORT_STUB(__imp__XamTaskModify);
RT_EXPORT_STUB(__imp__XamTaskQueryProperty);
RT_EXPORT_STUB(__imp__XamTaskReschedule);
RT_EXPORT_STUB(__imp__XamTaskSetCancelSubTasks);
RT_EXPORT_STUB(__imp__XamTaskWaitOnCompletion);
