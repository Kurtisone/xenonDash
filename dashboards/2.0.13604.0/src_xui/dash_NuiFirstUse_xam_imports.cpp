// Imports `xam.xex` de dash_NuiFirstUse.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (26 imports) : ne pas éditer.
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

MODULE_XAM_IMPORT(XMsgCancelIORequest, 504)
MODULE_XAM_IMPORT(XNotifyGetNext, 651)
MODULE_XAM_IMPORT(XamAvatarSetManifest, 1508)
MODULE_XAM_IMPORT(XamContentCreateDeviceEnumerator, 605)
MODULE_XAM_IMPORT(XamEnumerate, 592)
MODULE_XAM_IMPORT(XamIsUIActive, 748)
MODULE_XAM_IMPORT(XamLoaderGetDvdTrayState, 426)
MODULE_XAM_IMPORT(XamLoaderGetMediaInfo, 419)
MODULE_XAM_IMPORT(XamLoaderLaunchTitleForReason, 2107)
MODULE_XAM_IMPORT(XamNotifyCreateListenerInternal, 657)
MODULE_XAM_IMPORT(XamNuiCameraElevationAutoTilt, 2178)
MODULE_XAM_IMPORT(XamNuiCameraElevationGetAngle, 2177)
MODULE_XAM_IMPORT(XamNuiCameraElevationReverseAutoTilt, 2188)
MODULE_XAM_IMPORT(XamNuiCameraElevationSetCallback, 2180)
MODULE_XAM_IMPORT(XamNuiGetDeviceStatus, 2181)
MODULE_XAM_IMPORT(XamNuiPlayerEngagementUpdate, 2194)
MODULE_XAM_IMPORT(XamProfileCreate, 560)
MODULE_XAM_IMPORT(XamProfileCreateEnumerator, 561)
MODULE_XAM_IMPORT(XamProfileEnumerate, 562)
MODULE_XAM_IMPORT(XamProfileGetCreationStatus, 564)
MODULE_XAM_IMPORT(XamShowNuiHardwareRequiredUI, 1149)
MODULE_XAM_IMPORT(XamShowNuiTroubleshooterUI, 1131)
MODULE_XAM_IMPORT(XamUserGetXUID, 522)
MODULE_XAM_IMPORT(XamUserLogon, 523)
MODULE_XAM_IMPORT(XamUserReadProfileSettings, 537)
MODULE_XAM_IMPORT(XamWriteGamerTile, 752)
