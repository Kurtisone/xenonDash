// Imports `xam.xex` de dashnui.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (48 imports) : ne pas éditer.
//
// Chaque `__imp__<Nom>` est masqué : dans la DLL du module, l'appel se lie à cette définition (pas à celle de
// l'exécutable ni du runtime) et passe par dash::xamredir::CallModuleImport, qui exécute l'export de XAM recompilé de même
// ordinal.

#include <cstdint>

#include <runtime/ppc/context.h>

#include "dash_xam_redirect.h"

#define MODULE_XAM_IMPORT(name, ordinal)                                                       \
  extern "C" __attribute__((visibility("hidden"))) void __imp__##name(PPCContext& ctx, uint8_t* base) { \
    static dash::xamredir::ModuleImport imp{#name, ordinal};                                    \
    dash::xamredir::CallModuleImport(imp, ctx, base);                                          \
  }

MODULE_XAM_IMPORT(XGetVideoMode, 977)
MODULE_XAM_IMPORT(XMsgInProcessCall, 500)
MODULE_XAM_IMPORT(XMsgStartIORequest, 503)
MODULE_XAM_IMPORT(XMsgSystemProcessCall, 502)
MODULE_XAM_IMPORT(XNotifyGetNext, 651)
MODULE_XAM_IMPORT(XamCacheCloseFile, 693)
MODULE_XAM_IMPORT(XamCacheOpenFile, 692)
MODULE_XAM_IMPORT(XamCacheReset, 695)
MODULE_XAM_IMPORT(XamContentClose, 602)
MODULE_XAM_IMPORT(XamContentCreateDeviceEnumerator, 605)
MODULE_XAM_IMPORT(XamContentCreateInternal, 625)
MODULE_XAM_IMPORT(XamContentDeleteInternal, 624)
MODULE_XAM_IMPORT(XamContentOpenFile, 617)
MODULE_XAM_IMPORT(XamEnumerate, 592)
MODULE_XAM_IMPORT(XamGetActiveDashAppInfo, 2017)
MODULE_XAM_IMPORT(XamGetCurrentTitleId, 463)
MODULE_XAM_IMPORT(XamIsUIActive, 748)
MODULE_XAM_IMPORT(XamNotifyCreateListener, 650)
MODULE_XAM_IMPORT(XamNuiCameraElevationGetAngle, 2177)
MODULE_XAM_IMPORT(XamNuiCameraElevationSetAngle, 2176)
MODULE_XAM_IMPORT(XamNuiCameraElevationStopMovement, 2179)
MODULE_XAM_IMPORT(XamNuiCameraRememberFloor, 2149)
MODULE_XAM_IMPORT(XamNuiCameraTiltGetStatus, 2160)
MODULE_XAM_IMPORT(XamNuiCameraTiltReportStatus, 2197)
MODULE_XAM_IMPORT(XamNuiCameraTiltSetCallback, 2157)
MODULE_XAM_IMPORT(XamNuiGetDeviceSerialNumber, 2269)
MODULE_XAM_IMPORT(XamNuiGetDeviceStatus, 2181)
MODULE_XAM_IMPORT(XamNuiIdentityGetSessionId, 2163)
MODULE_XAM_IMPORT(XamProfileCreateEnumerator, 561)
MODULE_XAM_IMPORT(XamProfileEnumerate, 562)
MODULE_XAM_IMPORT(XamReadBiometricData, 2121)
MODULE_XAM_IMPORT(XamUserGetCachedUserFlags, 546)
MODULE_XAM_IMPORT(XamUserGetIndexFromXUID, 529)
MODULE_XAM_IMPORT(XamUserGetSigninState, 528)
MODULE_XAM_IMPORT(XamUserGetXUID, 522)
MODULE_XAM_IMPORT(XamUserNuiEnableBiometric, 2147)
MODULE_XAM_IMPORT(XamUserNuiGetEnrollmentIndex, 2154)
MODULE_XAM_IMPORT(XamUserNuiGetUserIndex, 2153)
MODULE_XAM_IMPORT(XamUserReadProfileSettings, 537)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayAudioEx, 1168)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayStatus, 792)
MODULE_XAM_IMPORT(XamVoiceGetMicArrayUnderrunStatus, 1166)
MODULE_XAM_IMPORT(XamWriteBiometricData, 2122)
MODULE_XAM_IMPORT(XamXStudioRequest, 1670)
MODULE_XAM_IMPORT(XamXlfsInitializeUploadQueue, 1154)
MODULE_XAM_IMPORT(XamXlfsMountUploadQueueInstance, 1156)
MODULE_XAM_IMPORT(XamXlfsUninitializeUploadQueue, 1155)
MODULE_XAM_IMPORT(XamXlfsUnmountUploadQueueInstance, 1157)
