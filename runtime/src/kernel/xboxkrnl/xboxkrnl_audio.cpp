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

#include <runtime/audio/audio_system.h>
#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {
using namespace runtime::system;

u32 XAudioGetSpeakerConfig_entry(mapped_u32 config_ptr) {
  *config_ptr = 0x00010001;
  return X_ERROR_SUCCESS;
}

u32 XAudioGetVoiceCategoryVolumeChangeMask_entry(mapped_void driver_ptr, mapped_u32 out_ptr) {
  assert_true((driver_ptr.guest_address() & 0xFFFF0000) == 0x41550000);

  runtime::thread::Sleep(std::chrono::microseconds(1));

  // Checking these bits to see if any voice volume changed.
  // I think.
  *out_ptr = 0;
  return X_ERROR_SUCCESS;
}

u32 XAudioGetVoiceCategoryVolume_entry(u32 unk, mapped_f32 out_ptr) {
  // Expects a floating point single. Volume %?
  *out_ptr = 1.0f;

  return X_ERROR_SUCCESS;
}

u32 XAudioEnableDucker_entry(u32 unk) {
  return X_ERROR_SUCCESS;
}

u32 XAudioRegisterRenderDriverClient_entry(mapped_u32 callback_ptr, mapped_u32 driver_ptr) {
  RTKRNL_DEBUG("XAudioRegisterRenderDriverClient called! callback_ptr={:08X} driver_ptr={:08X}",
                callback_ptr.guest_address(), driver_ptr.guest_address());
  if (!callback_ptr) {
    return X_E_INVALIDARG;
  }

  uint32_t callback = callback_ptr[0];

  if (!callback) {
    return X_E_INVALIDARG;
  }
  uint32_t callback_arg = callback_ptr[1];

  auto* audio_system =
      static_cast<audio::AudioSystem*>(RT_KERNEL_STATE()->emulator()->audio_system());

  size_t index;
  auto result = audio_system->RegisterClient(callback, callback_arg, &index);
  if (XFAILED(result)) {
    return result;
  }

  assert_true(!(index & ~0x0000FFFF));
  *driver_ptr = 0x41550000 | (static_cast<uint32_t>(index) & 0x0000FFFF);
  return X_ERROR_SUCCESS;
}

u32 XAudioUnregisterRenderDriverClient_entry(mapped_void driver_ptr) {
  assert_true((driver_ptr.guest_address() & 0xFFFF0000) == 0x41550000);

  auto* audio_system =
      static_cast<audio::AudioSystem*>(RT_KERNEL_STATE()->emulator()->audio_system());
  audio_system->UnregisterClient(driver_ptr.guest_address() & 0x0000FFFF);
  return X_ERROR_SUCCESS;
}

u32 XAudioSubmitRenderDriverFrame_entry(mapped_void driver_ptr, mapped_void samples_ptr) {
  assert_true((driver_ptr.guest_address() & 0xFFFF0000) == 0x41550000);

  static uint32_t submit_krnl_count = 0;
  if (submit_krnl_count < 10) {
    RTKRNL_DEBUG("XAudioSubmitRenderDriverFrame: driver={:08X} samples={:08X}",
                  driver_ptr.guest_address(), samples_ptr.guest_address());
    submit_krnl_count++;
  }

  auto* audio_system =
      static_cast<audio::AudioSystem*>(RT_KERNEL_STATE()->emulator()->audio_system());
  audio_system->SubmitFrame(driver_ptr.guest_address() & 0x0000FFFF, samples_ptr.guest_address());

  return X_ERROR_SUCCESS;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__XAudioGetSpeakerConfig, runtime::kernel::xboxkrnl::XAudioGetSpeakerConfig_entry)
RT_EXPORT(__imp__XAudioGetVoiceCategoryVolumeChangeMask,
           runtime::kernel::xboxkrnl::XAudioGetVoiceCategoryVolumeChangeMask_entry)
RT_EXPORT(__imp__XAudioGetVoiceCategoryVolume,
           runtime::kernel::xboxkrnl::XAudioGetVoiceCategoryVolume_entry)
RT_EXPORT(__imp__XAudioEnableDucker, runtime::kernel::xboxkrnl::XAudioEnableDucker_entry)
RT_EXPORT(__imp__XAudioRegisterRenderDriverClient,
           runtime::kernel::xboxkrnl::XAudioRegisterRenderDriverClient_entry)
RT_EXPORT(__imp__XAudioUnregisterRenderDriverClient,
           runtime::kernel::xboxkrnl::XAudioUnregisterRenderDriverClient_entry)
RT_EXPORT(__imp__XAudioSubmitRenderDriverFrame,
           runtime::kernel::xboxkrnl::XAudioSubmitRenderDriverFrame_entry)

RT_EXPORT_STUB(__imp__XAudioRenderDriverInitialize);
RT_EXPORT_STUB(__imp__XAudioRenderDriverLock);
RT_EXPORT_STUB(__imp__XAudioSetVoiceCategoryVolume);
RT_EXPORT_STUB_RETURN(__imp__XAudioBeginDigitalBypassMode, 0);
RT_EXPORT_STUB_RETURN(__imp__XAudioEndDigitalBypassMode, 0);
RT_EXPORT_STUB_RETURN(__imp__XAudioSubmitDigitalPacket, 0);
RT_EXPORT_STUB(__imp__XAudioQueryDriverPerformance);
RT_EXPORT_STUB(__imp__XAudioGetRenderDriverThread);
RT_EXPORT_STUB_RETURN(__imp__XAudioSetSpeakerConfig, 0);
RT_EXPORT_STUB(__imp__XAudioOverrideSpeakerConfig);
RT_EXPORT_STUB(__imp__XAudioSuspendRenderDriverClients);
RT_EXPORT_STUB(__imp__XAudioRegisterRenderDriverMECClient);
RT_EXPORT_STUB(__imp__XAudioUnregisterRenderDriverMECClient);
RT_EXPORT_STUB(__imp__XAudioCaptureRenderDriverFrame);
RT_EXPORT_STUB(__imp__XAudioGetRenderDriverTic);
RT_EXPORT_STUB(__imp__XAudioSetDuckerLevel);
RT_EXPORT_STUB(__imp__XAudioIsDuckerEnabled);
RT_EXPORT_STUB(__imp__XAudioGetDuckerLevel);
RT_EXPORT_STUB(__imp__XAudioGetDuckerThreshold);
RT_EXPORT_STUB(__imp__XAudioSetDuckerThreshold);
RT_EXPORT_STUB(__imp__XAudioGetDuckerAttackTime);
RT_EXPORT_STUB(__imp__XAudioSetDuckerAttackTime);
RT_EXPORT_STUB(__imp__XAudioGetDuckerReleaseTime);
RT_EXPORT_STUB(__imp__XAudioSetDuckerReleaseTime);
RT_EXPORT_STUB(__imp__XAudioGetDuckerHoldTime);
RT_EXPORT_STUB(__imp__XAudioSetDuckerHoldTime);
RT_EXPORT_STUB(__imp__XAudioGetUnderrunCount);
RT_EXPORT_STUB(__imp__XAudioSetProcessFrameCallback);
