// Imports `xam.xex` de dash_firstuse.xex recompilé : routés vers XAM recompilé (palier G).
// FICHIER PRODUIT par tools/gen_module_xam_imports.py à partir du code généré (6 imports) : ne pas éditer.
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
MODULE_XAM_IMPORT(XMsgSystemProcessCall, 502)
MODULE_XAM_IMPORT(XNotifyDelayUI, 653)
MODULE_XAM_IMPORT(XamLoaderLaunchTitleForReason, 2107)
MODULE_XAM_IMPORT(XamSetDashContext, 460)
MODULE_XAM_IMPORT(XamShowMessageBoxUI, 714)
