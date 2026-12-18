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

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <runtime/kernel/xam/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

namespace runtime {
namespace kernel {
namespace xam {

u32 XamVoiceIsActiveProcess_entry() {
  // Returning 0 here will short-circuit a bunch of voice stuff.
  return 0;
}

u32 XamVoiceCreate_entry(u32 unk1,  // 0
                         u32 unk2,  // 0xF
                         mapped_u32 out_voice_ptr) {
  // Null out the ptr.
  out_voice_ptr.Zero();
  return X_ERROR_ACCESS_DENIED;
}

u32 XamVoiceClose_entry(mapped_void voice_ptr) {
  return 0;
}

u32 XamVoiceHeadsetPresent_entry(mapped_void voice_ptr) {
  return 0;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamVoiceIsActiveProcess, runtime::kernel::xam::XamVoiceIsActiveProcess_entry)
RT_EXPORT(__imp__XamVoiceCreate, runtime::kernel::xam::XamVoiceCreate_entry)
RT_EXPORT(__imp__XamVoiceClose, runtime::kernel::xam::XamVoiceClose_entry)
RT_EXPORT(__imp__XamVoiceHeadsetPresent, runtime::kernel::xam::XamVoiceHeadsetPresent_entry)

RT_EXPORT_STUB(__imp__XamMuteSound);
RT_EXPORT_STUB(__imp__XamVoiceDisableMicArray);
RT_EXPORT_STUB(__imp__XamVoiceGetBatteryStatus);
RT_EXPORT_STUB(__imp__XamVoiceGetDirectionalData);
RT_EXPORT_STUB(__imp__XamVoiceGetMicArrayAudio);
RT_EXPORT_STUB(__imp__XamVoiceGetMicArrayAudioEx);
RT_EXPORT_STUB(__imp__XamVoiceGetMicArrayFilenameDesc);
RT_EXPORT_STUB(__imp__XamVoiceGetMicArrayStatus);
RT_EXPORT_STUB(__imp__XamVoiceGetMicArrayUnderrunStatus);
RT_EXPORT_STUB(__imp__XamVoiceMuteMicArray);
RT_EXPORT_STUB(__imp__XamVoiceRecordUserPrivileges);
RT_EXPORT_STUB(__imp__XamVoiceSetAudioCaptureRoutine);
RT_EXPORT_STUB(__imp__XamVoiceSetMicArrayBeamAngle);
RT_EXPORT_STUB(__imp__XamVoiceSetMicArrayIdleUsers);
RT_EXPORT_STUB(__imp__XamVoiceSubmitPacket);
