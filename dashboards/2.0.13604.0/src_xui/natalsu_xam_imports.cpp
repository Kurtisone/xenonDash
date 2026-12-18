// Imports `xam.xex` de natalsu.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (13 imports) : ne pas éditer.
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

MODULE_XAM_IMPORT(GetTickCount, 1045)
MODULE_XAM_IMPORT(Sleep, 1078)
MODULE_XAM_IMPORT(XamAlloc, 490)
MODULE_XAM_IMPORT(XamContentClose, 602)
MODULE_XAM_IMPORT(XamContentOpenFile, 617)
MODULE_XAM_IMPORT(XamFree, 492)
MODULE_XAM_IMPORT(XamNuiNatalCameraUpdateComplete, 2183)
MODULE_XAM_IMPORT(XamNuiNatalCameraUpdateStarting, 2182)
MODULE_XAM_IMPORT(XamPackageManagerFindPackageContainingIndexedXEX, 1600)
MODULE_XAM_IMPORT(XamTaskCloseHandle, 433)
MODULE_XAM_IMPORT(XamTaskGetStatus, 450)
MODULE_XAM_IMPORT(XamTaskSchedule, 431)
MODULE_XAM_IMPORT(XamUpdateGetCurrentSystemVersion, 679)
