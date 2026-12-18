// Imports `xam.xex` de Dash_FieldCalibration.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (16 imports) : ne pas éditer.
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

MODULE_XAM_IMPORT(XMsgStartIORequest, 503)
MODULE_XAM_IMPORT(XamBuildResourceLocator, 795)
MODULE_XAM_IMPORT(XamCacheFetchFile, 691)
MODULE_XAM_IMPORT(XamCacheStoreFile, 690)
MODULE_XAM_IMPORT(XamFormatDateString, 488)
MODULE_XAM_IMPORT(XamFormatTimeString, 487)
MODULE_XAM_IMPORT(XamGetCachedTitleName, 694)
MODULE_XAM_IMPORT(XamGetCurrentTitleId, 463)
MODULE_XAM_IMPORT(XamLoaderGetCurrentTitleD3DVersion, 1100)
MODULE_XAM_IMPORT(XamNuiCameraElevationGetAngle, 2177)
MODULE_XAM_IMPORT(XamNuiCameraGetTiltControllerType, 2159)
MODULE_XAM_IMPORT(XamNuiGetCameraIntrinsics, 2272)
MODULE_XAM_IMPORT(XamNuiGetLoadedDepthCalibration, 2270)
MODULE_XAM_IMPORT(XamNuiHudGetVersions, 2184)
MODULE_XAM_IMPORT(XamNuiIdentityGetQualityFlagsMessage, 2156)
MODULE_XAM_IMPORT(XamNuiStoreDepthCalibration, 2145)
