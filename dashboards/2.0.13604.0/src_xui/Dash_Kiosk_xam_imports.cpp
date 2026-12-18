// Imports `xam.xex` de Dash_Kiosk.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (12 imports) : ne pas éditer.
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
MODULE_XAM_IMPORT(XamContentAggregateCreateEnumerator, 633)
MODULE_XAM_IMPORT(XamContentClose, 602)
MODULE_XAM_IMPORT(XamContentCopyInternal, 620)
MODULE_XAM_IMPORT(XamContentCreateDeviceEnumerator, 605)
MODULE_XAM_IMPORT(XamContentCreateEnumerator, 604)
MODULE_XAM_IMPORT(XamContentCreateEx, 601)
MODULE_XAM_IMPORT(XamContentGetDeviceData, 606)
MODULE_XAM_IMPORT(XamContentQueryLicenseInternal, 1552)
MODULE_XAM_IMPORT(XamContentResolveInternal, 630)
MODULE_XAM_IMPORT(XamEnableInactivityProcessing, 416)
MODULE_XAM_IMPORT(XamEnumerate, 592)
