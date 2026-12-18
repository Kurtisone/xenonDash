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
#include <runtime/hook.h>
#include <runtime/runtime.h>
#include <runtime/system/flags.h>
#include <runtime/system/kernel_state.h>

namespace runtime {
namespace kernel {
namespace xam {

extern std::atomic<int> xam_dialogs_shown_;

struct X_NUI_DEVICE_STATUS {
  runtime::be<uint32_t> unk0;
  runtime::be<uint32_t> unk1;
  runtime::be<uint32_t> unk2;
  runtime::be<uint32_t> status;
  runtime::be<uint32_t> unk4;
  runtime::be<uint32_t> unk5;
};
static_assert(sizeof(X_NUI_DEVICE_STATUS) == 24, "Size matters");

void XamNuiGetDeviceStatus_entry(ppc_ptr_t<X_NUI_DEVICE_STATUS> status_ptr) {
  status_ptr.Zero();
  status_ptr->status = 0;  // Not connected.
}

u32 XamShowNuiTroubleshooterUI_entry(u32 unk1, u32 unk2, u32 unk3) {
  // unk1 is 0xFF - possibly user index?
  // unk2, unk3 appear to always be zero.

  if (RTCVAR_GET(headless)) {
    return 0;
  }
  // TODO(tomc): Implement imgui stuff
  // const Runtime* emulator = RT_KERNEL_STATE()->emulator();
  // ui::Window* display_window = emulator->display_window();
  // ui::ImGuiDrawer* imgui_drawer = emulator->imgui_drawer();
  // if (display_window && imgui_drawer) {
  //  runtime::thread::Fence fence;
  //  if (display_window->app_context().CallInUIThreadSynchronous([&]() {
  //        runtime::ui::ImGuiDialog::ShowMessageBox(
  //            imgui_drawer, "NUI Troubleshooter",
  //            "The game has indicated there is a problem with NUI (Kinect).")
  //            ->Then(&fence);
  //      })) {
  //    ++xam_dialogs_shown_;
  //    fence.Wait();
  //    --xam_dialogs_shown_;
  //  }
  //}

  return 0;
}

}  // namespace xam
}  // namespace kernel
}  // namespace runtime

RT_EXPORT(__imp__XamNuiGetDeviceStatus, runtime::kernel::xam::XamNuiGetDeviceStatus_entry)
RT_EXPORT(__imp__XamShowNuiTroubleshooterUI, runtime::kernel::xam::XamShowNuiTroubleshooterUI_entry)

RT_EXPORT_STUB(__imp__XamEnableNatalPlayback);
RT_EXPORT_STUB(__imp__XamEnableNuiAutomation);
RT_EXPORT_STUB(__imp__XamKinectGetHardwareType);
RT_EXPORT_STUB(__imp__XamNatalDeviceAudioCalibrate);
RT_EXPORT_STUB(__imp__XamNuiCameraAdjustTilt);
RT_EXPORT_STUB(__imp__XamNuiCameraElevationAutoTilt);
RT_EXPORT_STUB(__imp__XamNuiCameraElevationGetAngle);
RT_EXPORT_STUB(__imp__XamNuiCameraElevationReverseAutoTilt);
RT_EXPORT_STUB(__imp__XamNuiCameraElevationSetAngle);
RT_EXPORT_STUB(__imp__XamNuiCameraElevationSetCallback);
RT_EXPORT_STUB(__imp__XamNuiCameraElevationStopMovement);
RT_EXPORT_STUB(__imp__XamNuiCameraGetTiltControllerType);
RT_EXPORT_STUB(__imp__XamNuiCameraRememberFloor);
RT_EXPORT_STUB(__imp__XamNuiCameraSetFlags);
RT_EXPORT_STUB(__imp__XamNuiCameraTiltGetStatus);
RT_EXPORT_STUB(__imp__XamNuiCameraTiltReportStatus);
RT_EXPORT_STUB(__imp__XamNuiCameraTiltSetCallback);
RT_EXPORT_STUB(__imp__XamNuiEnableChatMic);
RT_EXPORT_STUB(__imp__XamNuiGetCameraIntrinsics);
RT_EXPORT_STUB(__imp__XamNuiGetDepthCalibration);
RT_EXPORT_STUB(__imp__XamNuiGetDeviceSerialNumber);
RT_EXPORT_STUB(__imp__XamNuiGetFanRate);
RT_EXPORT_STUB(__imp__XamNuiGetLoadedDepthCalibration);
RT_EXPORT_STUB(__imp__XamNuiGetSupportString);
RT_EXPORT_STUB(__imp__XamNuiGetSystemGestureControl);
RT_EXPORT_STUB(__imp__XamNuiGetTrueColorInfo);
RT_EXPORT_STUB(__imp__XamNuiHudEnableInputFilter);
RT_EXPORT_STUB(__imp__XamNuiHudGetEngagedEnrollmentIndex);
RT_EXPORT_STUB(__imp__XamNuiHudGetEngagedTrackingID);
RT_EXPORT_STUB(__imp__XamNuiHudGetInitializeFlags);
RT_EXPORT_STUB(__imp__XamNuiHudGetVersions);
RT_EXPORT_STUB(__imp__XamNuiHudInterpretFrame);
RT_EXPORT_STUB(__imp__XamNuiHudIsEnabled);
RT_EXPORT_STUB(__imp__XamNuiHudSetEngagedTrackingID);
RT_EXPORT_STUB(__imp__XamNuiIdentityAbort);
RT_EXPORT_STUB(__imp__XamNuiIdentityEnrollForSignIn);
RT_EXPORT_STUB(__imp__XamNuiIdentityGetColorTexture);
RT_EXPORT_STUB(__imp__XamNuiIdentityGetEnrollmentInfo);
RT_EXPORT_STUB(__imp__XamNuiIdentityGetQualityFlags);
RT_EXPORT_STUB(__imp__XamNuiIdentityGetQualityFlagsMessage);
RT_EXPORT_STUB(__imp__XamNuiIdentityGetSessionId);
RT_EXPORT_STUB(__imp__XamNuiIdentityIdentifyWithBiometric);
RT_EXPORT_STUB(__imp__XamNuiIdentityUnenroll);
RT_EXPORT_STUB(__imp__XamNuiIsChatMicEnabled);
RT_EXPORT_STUB(__imp__XamNuiIsDeviceReady);
RT_EXPORT_STUB(__imp__XamNuiNatalCameraUpdateComplete);
RT_EXPORT_STUB(__imp__XamNuiNatalCameraUpdateStarting);
RT_EXPORT_STUB(__imp__XamNuiPlayerEngagementUpdate);
RT_EXPORT_STUB(__imp__XamNuiSetForceDeviceOff);
RT_EXPORT_STUB(__imp__XamNuiSkeletonGetBestSkeletonIndex);
RT_EXPORT_STUB(__imp__XamNuiSkeletonScoreUpdate);
RT_EXPORT_STUB(__imp__XamNuiStoreDepthCalibration);
