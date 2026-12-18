// Imports `xam.xex` de dash_nuihub.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (22 imports) : ne pas éditer.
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

MODULE_XAM_IMPORT(XGetGameRegion, 972)
MODULE_XAM_IMPORT(XGetVideoMode, 977)
MODULE_XAM_IMPORT(XMsgSystemProcessCall, 502)
MODULE_XAM_IMPORT(XamAppUnloadStack, 582)
MODULE_XAM_IMPORT(XamGetCurrentTitleId, 463)
MODULE_XAM_IMPORT(XamGetDashContext, 461)
MODULE_XAM_IMPORT(XamGetLanguage, 978)
MODULE_XAM_IMPORT(XamGetLastActiveUserData, 2015)
MODULE_XAM_IMPORT(XamGetStagingMode, 1903)
MODULE_XAM_IMPORT(XamIsChildAccountSignedIn, 557)
MODULE_XAM_IMPORT(XamIsNuiUIActive, 1036)
MODULE_XAM_IMPORT(XamIsUIActive, 748)
MODULE_XAM_IMPORT(XamLoaderGetDvdTrayState, 426)
MODULE_XAM_IMPORT(XamLoaderGetMediaInfo, 419)
MODULE_XAM_IMPORT(XamNuiGetDeviceStatus, 2181)
MODULE_XAM_IMPORT(XamNuiIsDeviceReady, 2192)
MODULE_XAM_IMPORT(XamSetDashContext, 460)
MODULE_XAM_IMPORT(XamSetLastActiveUserData, 2014)
MODULE_XAM_IMPORT(XamShowNuiTroubleshooterUI, 1131)
MODULE_XAM_IMPORT(XamUserGetSigninState, 528)
MODULE_XAM_IMPORT(XamUserNuiGetUserIndex, 2153)
MODULE_XAM_IMPORT(XamVerifyXSignerSignature, 2890)
