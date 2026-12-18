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

u32 HidReadKeys_entry(u32 unk1, u32 unk2, u32 unk3) {
  /* TODO(gibbed):
   * Games check for the following errors:
   *   0xC000009D - translated to 0x48F  - ERROR_DEVICE_NOT_CONNECTED
   *   0x103      - translated to 0x10D2 - ERROR_EMPTY
   * Other errors appear to be ignored?
   *
   * unk1 is 0
   * unk2 is a pointer to &unk3[2], possibly a 6-byte buffer
   * unk3 is a pointer to a 20-byte buffer
   */
  return 0xC000009D;
}

u32 HidGetCapabilities_entry(u32 unk1, u32 caps_ptr) {
  // HidGetCapabilities - ordinal 0x01EA
  // Returns capabilities for HID device (keyboard/mouse)
  // Not supported in runtime - return unsuccessful
  return X_STATUS_UNSUCCESSFUL;
}

u32 HidGetLastInputTime_entry(mapped_u32 time_ptr) {
  // HidGetLastInputTime - ordinal 0x01F1
  // Returns the last time any HID input was received
  if (time_ptr) {
    *time_ptr = 0;
  }
  return X_STATUS_SUCCESS;
}

u32 HidReadMouseChanges_entry(u32 unk1, u32 unk2) {
  // HidReadMouseChanges - ordinal 0x0273
  // Reads mouse input changes - not supported in runtime
  return X_STATUS_UNSUCCESSFUL;
}

}  // namespace runtime::kernel::xboxkrnl

RT_EXPORT(__imp__HidReadKeys, runtime::kernel::xboxkrnl::HidReadKeys_entry)
RT_EXPORT(__imp__HidGetCapabilities, runtime::kernel::xboxkrnl::HidGetCapabilities_entry)
RT_EXPORT(__imp__HidGetLastInputTime, runtime::kernel::xboxkrnl::HidGetLastInputTime_entry)
RT_EXPORT(__imp__HidReadMouseChanges, runtime::kernel::xboxkrnl::HidReadMouseChanges_entry)

// XInputd stubs
RT_EXPORT_STUB(__imp__XInputdGetCapabilities);
RT_EXPORT_STUB(__imp__XInputdReadState);
RT_EXPORT_STUB(__imp__XInputdWriteState);
RT_EXPORT_STUB(__imp__XInputdNotify);
RT_EXPORT_STUB(__imp__XInputdRawState);
RT_EXPORT_STUB(__imp__XInputdGetDeviceStats);
RT_EXPORT_STUB(__imp__XInputdResetDevice);
// Anneau lumineux : aucune manette physique ; retour ignoré par les 3 appelants de sub_818AD358 (XAM).
RT_EXPORT_NOEFFECT(__imp__XInputdSetRingOfLight, 0);
RT_EXPORT_STUB(__imp__XInputdSetRFPowerMode);
RT_EXPORT_STUB(__imp__XInputdSetRadioFrequency);
RT_EXPORT_STUB(__imp__XInputdPassThroughRFCommand);
RT_EXPORT_STUB(__imp__XInputdPowerDownDevice);
RT_EXPORT_STUB(__imp__XInputdReadTextKeystroke);
RT_EXPORT_STUB(__imp__XInputdSendStayAliveRequest);
RT_EXPORT_STUB(__imp__XInputdFFGetDeviceInfo);
RT_EXPORT_STUB(__imp__XInputdFFSetEffect);
RT_EXPORT_STUB(__imp__XInputdFFUpdateEffect);
RT_EXPORT_STUB(__imp__XInputdFFEffectOperation);
RT_EXPORT_NOEFFECT(__imp__XInputdFFDeviceControl, 0);
RT_EXPORT_STUB(__imp__XInputdFFSetDeviceGain);
RT_EXPORT_STUB(__imp__XInputdFFCancelIo);
RT_EXPORT_STUB(__imp__XInputdFFSetRumble);
RT_EXPORT_STUB(__imp__XInputdGetLastTextInputTime);
RT_EXPORT_STUB(__imp__XInputdSetTextMessengerIndicator);
RT_EXPORT_STUB(__imp__XInputdSetTextDeviceKeyLocks);
RT_EXPORT_STUB(__imp__XInputdGetTextDeviceKeyLocks);
RT_EXPORT_STUB(__imp__XInputdControl);
RT_EXPORT_STUB(__imp__XInputdSetWifiChannel);
RT_EXPORT_STUB(__imp__XInputdGetDevicePid);
RT_EXPORT_STUB(__imp__XInputdGetFailedConnectionOrBind);
RT_EXPORT_STUB(__imp__XInputdSetFailedConnectionOrBindCallback);
RT_EXPORT_STUB(__imp__XInputdSetMinMaxAuthDelay);

// Drv stubs
// ⚠ Drv*Callback : NE PAS convertir en STUB_RETURN(…, 0). Ces stubs laissent r3 = 1er argument (pointeur de rappel, non nul) que
// XAM lit comme « échec » et saute l'enregistrement ; un retour 0 le fait s'engager : au banc, `signin`/`signed_in` ne s'ouvrent
// plus et le fil principal tourne à 91 % (mesuré 6/12 par dichotomie sur les stubs convertis ; Hal/XAudio/Vd/Ani/Etx sans effet).
// Convertis au palier B en conservant EXACTEMENT l'effet du stub : r3 = 1er argument (le rappel), jamais 0 (valeur du noyau réel non décodée ;
// sub_818C3058 rend r3 de DrvSetSysReqCallback(0) à ses appelants). Le rappel n'est jamais appelé (aucun pilote de manette).
RT_EXPORT_NOEFFECT(__imp__DrvSetSysReqCallback, ctx.r3.u64);
RT_EXPORT_NOEFFECT(__imp__DrvSetUserBindingCallback, ctx.r3.u64);
RT_EXPORT_NOEFFECT(__imp__DrvSetContentStorageCallback, ctx.r3.u64);
RT_EXPORT_STUB(__imp__DrvSetAutobind);
RT_EXPORT_STUB(__imp__DrvGetContentStorageNotification);
RT_EXPORT_STUB(__imp__DrvXenonButtonPressed);
RT_EXPORT_STUB(__imp__DrvBindToUser);
RT_EXPORT_NOEFFECT(__imp__DrvSetDeviceConfigChangeCallback, ctx.r3.u64);
RT_EXPORT_STUB(__imp__DrvDeviceConfigChange);
RT_EXPORT_NOEFFECT(__imp__DrvSetMicArrayStartCallback, ctx.r3.u64);
RT_EXPORT_NOEFFECT(__imp__DrvSetAudioLatencyCallback, ctx.r3.u64);
