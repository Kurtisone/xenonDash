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

#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {

u32 XUsbcamCreate_entry(u32 buffer,
                        u32 buffer_size,  // 0x4B000 640x480?
                        mapped_void unk3_ptr) {
  // This function should return success.
  // It looks like it only allocates space for usbcam support.
  // returning error code might cause games to initialize incorrectly.
  // "Carcassonne" initalization function checks for result from this
  // function. If value is different than 0 instead of loading
  // rest of the game it returns from initalization function and tries
  // to run game normally which causes crash, due to uninitialized data.
  return X_STATUS_SUCCESS;
}

u32 XUsbcamGetState_entry() {
  // 0 = not connected.
  return 0;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__XUsbcamCreate, runtime::kernel::xboxkrnl::XUsbcamCreate_entry)
RT_EXPORT(__imp__XUsbcamGetState, runtime::kernel::xboxkrnl::XUsbcamGetState_entry)

RT_EXPORT_STUB(__imp__XUsbcamSetCaptureMode);
RT_EXPORT_STUB(__imp__XUsbcamGetConfig);
RT_EXPORT_STUB(__imp__XUsbcamSetConfig);
RT_EXPORT_STUB(__imp__XUsbcamReadFrame);
RT_EXPORT_STUB(__imp__XUsbcamSnapshot);
RT_EXPORT_STUB(__imp__XUsbcamSetView);
RT_EXPORT_STUB(__imp__XUsbcamGetView);
RT_EXPORT_NOEFFECT(__imp__XUsbcamDestroy, 0);
RT_EXPORT_STUB(__imp__XUsbcamReset);
