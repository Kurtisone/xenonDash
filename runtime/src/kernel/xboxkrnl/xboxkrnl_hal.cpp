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

#include <runtime/kernel/xboxkrnl/private.h>
#include <runtime/logging.h>
#include <runtime/hook.h>
#include <runtime/types.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

namespace runtime::kernel::xboxkrnl {

void HalReturnToFirmware_entry(u32 routine) {
  // void
  // IN FIRMWARE_REENTRY  Routine

  // Routine must be 1 'HalRebootRoutine'
  assert_true(routine == 1);

  // TODO(benvank): diediedie much more gracefully
  // Not sure how to blast back up the stack in LLVM without exceptions, though.
  RTKRNL_ERROR("Game requested shutdown via HalReturnToFirmware");
  exit(0);
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__HalReturnToFirmware, runtime::kernel::xboxkrnl::HalReturnToFirmware_entry)

RT_EXPORT_STUB(__imp__HalGetCurrentAVPack);
RT_EXPORT_STUB(__imp__HalGpioControl);
RT_EXPORT_STUB(__imp__HalReadWritePCISpace);
RT_EXPORT_STUB(__imp__HalRegisterPowerDownNotification);
// Palier B : enregistrements sans effet (aucun SMC, aucune extinction, aucun lecteur HD DVD). Retours décodés aux sites de XAM : ignorés
// (HalRegisterXamPowerDownCallback, HalRegisterHdDvdRomNotification, HalRegisterSMCNotification, HalRegisterBackgroundModeTransitionCallback),
// HalFinalizePowerLossRecovery lu par `cmplwi r3,0` (sub_81872438) : 0 = pas de reprise après coupure.
// Tuile « Open Tray » : lecteur vide et silencieux, aucun plateau à bouger ; retour non lu par les 3 sites de dash/hud.
RT_EXPORT_NOEFFECT(__imp__HalOpenCloseODDTray, 0);
RT_EXPORT_NOEFFECT(__imp__HalRegisterSMCNotification, 0);
RT_EXPORT_STUB_RETURN(__imp__HalSendSMCMessage, 0);
RT_EXPORT_STUB(__imp__HalSetAudioEnable);
RT_EXPORT_STUB(__imp__HalIsExecutingPowerDownDpc);
RT_EXPORT_STUB(__imp__HalGetPowerUpCause);
// Pas d'extinction matérielle à notifier.
RT_EXPORT_NOEFFECT(__imp__HalRegisterPowerDownCallback, 0);
RT_EXPORT_NOEFFECT(__imp__HalRegisterBackgroundModeTransitionCallback, 0);
RT_EXPORT_STUB(__imp__HalClampUnclampOutputDACs);
RT_EXPORT_STUB(__imp__HalPowerDownToBackgroundMode);
RT_EXPORT_STUB(__imp__HalNotifyAddRemoveBackgroundTask);
RT_EXPORT_STUB(__imp__HalCallBackgroundModeNotificationRoutines);
RT_EXPORT_STUB(__imp__HalGetMemoryInformation);
RT_EXPORT_STUB(__imp__HalNotifyBackgroundModeTransitionComplete);
RT_EXPORT_NOEFFECT(__imp__HalFinalizePowerLossRecovery, 0);
RT_EXPORT_STUB(__imp__HalSetPowerLossRecovery);
RT_EXPORT_NOEFFECT(__imp__HalRegisterXamPowerDownCallback, 0);
RT_EXPORT_NOEFFECT(__imp__HalRegisterHdDvdRomNotification, 0);
RT_EXPORT_STUB(__imp__HalGetNotedArgonErrors);
RT_EXPORT_STUB(__imp__HalReadArgonEeprom);
RT_EXPORT_STUB(__imp__HalWriteArgonEeprom);
RT_EXPORT_STUB(__imp__HalConfigureVeDevice);
