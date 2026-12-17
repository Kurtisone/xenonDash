/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

// Disable warnings about unused parameters for kernel functions
#pragma GCC diagnostic ignored "-Wunused-parameter"

#include <rex/kernel/xboxkrnl/private.h>
#include <rex/logging.h>
#include <rex/hook.h>
#include <rex/types.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xtypes.h>

namespace rex::kernel::xboxkrnl {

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
  // Not supported in rexglue - return unsuccessful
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
  // Reads mouse input changes - not supported in rexglue
  return X_STATUS_UNSUCCESSFUL;
}

}  // namespace rex::kernel::xboxkrnl

REX_EXPORT(__imp__HidReadKeys, rex::kernel::xboxkrnl::HidReadKeys_entry)
REX_EXPORT(__imp__HidGetCapabilities, rex::kernel::xboxkrnl::HidGetCapabilities_entry)
REX_EXPORT(__imp__HidGetLastInputTime, rex::kernel::xboxkrnl::HidGetLastInputTime_entry)
REX_EXPORT(__imp__HidReadMouseChanges, rex::kernel::xboxkrnl::HidReadMouseChanges_entry)

// XInputd stubs
REX_EXPORT_STUB(__imp__XInputdGetCapabilities);
REX_EXPORT_STUB(__imp__XInputdReadState);
REX_EXPORT_STUB(__imp__XInputdWriteState);
REX_EXPORT_STUB(__imp__XInputdNotify);
REX_EXPORT_STUB(__imp__XInputdRawState);
REX_EXPORT_STUB(__imp__XInputdGetDeviceStats);
REX_EXPORT_STUB(__imp__XInputdResetDevice);
// Anneau lumineux : aucune manette physique ; retour ignoré par les 3 appelants de sub_818AD358 (XAM).
REX_EXPORT_NOEFFECT(__imp__XInputdSetRingOfLight, 0);
REX_EXPORT_STUB(__imp__XInputdSetRFPowerMode);
REX_EXPORT_STUB(__imp__XInputdSetRadioFrequency);
REX_EXPORT_STUB(__imp__XInputdPassThroughRFCommand);
REX_EXPORT_STUB(__imp__XInputdPowerDownDevice);
REX_EXPORT_STUB(__imp__XInputdReadTextKeystroke);
REX_EXPORT_STUB(__imp__XInputdSendStayAliveRequest);
REX_EXPORT_STUB(__imp__XInputdFFGetDeviceInfo);
REX_EXPORT_STUB(__imp__XInputdFFSetEffect);
REX_EXPORT_STUB(__imp__XInputdFFUpdateEffect);
REX_EXPORT_STUB(__imp__XInputdFFEffectOperation);
REX_EXPORT_NOEFFECT(__imp__XInputdFFDeviceControl, 0);
REX_EXPORT_STUB(__imp__XInputdFFSetDeviceGain);
REX_EXPORT_STUB(__imp__XInputdFFCancelIo);
REX_EXPORT_STUB(__imp__XInputdFFSetRumble);
REX_EXPORT_STUB(__imp__XInputdGetLastTextInputTime);
REX_EXPORT_STUB(__imp__XInputdSetTextMessengerIndicator);
REX_EXPORT_STUB(__imp__XInputdSetTextDeviceKeyLocks);
REX_EXPORT_STUB(__imp__XInputdGetTextDeviceKeyLocks);
REX_EXPORT_STUB(__imp__XInputdControl);
REX_EXPORT_STUB(__imp__XInputdSetWifiChannel);
REX_EXPORT_STUB(__imp__XInputdGetDevicePid);
REX_EXPORT_STUB(__imp__XInputdGetFailedConnectionOrBind);
REX_EXPORT_STUB(__imp__XInputdSetFailedConnectionOrBindCallback);
REX_EXPORT_STUB(__imp__XInputdSetMinMaxAuthDelay);

// Drv stubs
// ⚠ Drv*Callback : NE PAS convertir en STUB_RETURN(…, 0). Ces stubs laissent r3 = 1er argument (pointeur de rappel, non nul) que
// XAM lit comme « échec » et saute l'enregistrement ; un retour 0 le fait s'engager : au banc, `signin`/`signed_in` ne s'ouvrent
// plus et le fil principal tourne à 91 % (mesuré 6/12 par dichotomie sur les stubs convertis ; Hal/XAudio/Vd/Ani/Etx sans effet).
// Convertis au palier B en conservant EXACTEMENT l'effet du stub : r3 = 1er argument (le rappel), jamais 0 (valeur du noyau réel non décodée ;
// sub_818C3058 rend r3 de DrvSetSysReqCallback(0) à ses appelants). Le rappel n'est jamais appelé (aucun pilote de manette).
REX_EXPORT_NOEFFECT(__imp__DrvSetSysReqCallback, ctx.r3.u64);
REX_EXPORT_NOEFFECT(__imp__DrvSetUserBindingCallback, ctx.r3.u64);
REX_EXPORT_NOEFFECT(__imp__DrvSetContentStorageCallback, ctx.r3.u64);
REX_EXPORT_STUB(__imp__DrvSetAutobind);
REX_EXPORT_STUB(__imp__DrvGetContentStorageNotification);
REX_EXPORT_STUB(__imp__DrvXenonButtonPressed);
REX_EXPORT_STUB(__imp__DrvBindToUser);
REX_EXPORT_NOEFFECT(__imp__DrvSetDeviceConfigChangeCallback, ctx.r3.u64);
REX_EXPORT_STUB(__imp__DrvDeviceConfigChange);
REX_EXPORT_NOEFFECT(__imp__DrvSetMicArrayStartCallback, ctx.r3.u64);
REX_EXPORT_NOEFFECT(__imp__DrvSetAudioLatencyCallback, ctx.r3.u64);
