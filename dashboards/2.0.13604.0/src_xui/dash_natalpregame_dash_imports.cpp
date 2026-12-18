// Imports `dash.xex` de dash.natalpregame.xex recompilé : 23 fonctions du Dashboard, par ordinal.
// FICHIER PRODUIT par tools/gen_nui_dash_imports.py à partir de l'en-tête XEX : ne pas éditer.
//
// Le codegen déclare `sub_<thunk>` sans le définir : on le définit ici (définition forte, dans la DLL). Chaque thunk appelle
// dash::nui::CallDashExport, qui exécute la fonction recompilée de dash.xex portant l'ordinal (adresse lue dans la table d'exports de dash.xex).

#include <cstdint>

#include <runtime/ppc/context.h>

namespace dash::nui {
void CallDashExport(uint16_t ordinal, uint32_t thunk, PPCContext& ctx, uint8_t* base);
void CallModuleExport(const char* module, uint16_t ordinal, uint32_t thunk, PPCContext& ctx, uint8_t* base);
}

#define NUI_DASH_IMPORT(thunk, ordinal) \
  extern "C" void sub_##thunk(PPCContext& ctx, uint8_t* base) { dash::nui::CallDashExport(ordinal, 0x##thunk, ctx, base); }
#define NUI_MODULE_IMPORT(module, thunk, ordinal) \
  extern "C" void sub_##thunk(PPCContext& ctx, uint8_t* base) { dash::nui::CallModuleExport(module, ordinal, 0x##thunk, ctx, base); }

NUI_DASH_IMPORT(9C7DAD4C, 10016)
NUI_DASH_IMPORT(9C7DACBC, 10018)
NUI_DASH_IMPORT(9C7DAC9C, 10019)
NUI_DASH_IMPORT(9C7DAD3C, 10031)
NUI_DASH_IMPORT(9C7DAD0C, 10033)
NUI_DASH_IMPORT(9C7DAD5C, 10036)
NUI_DASH_IMPORT(9C7DACCC, 10038)
NUI_DASH_IMPORT(9C7DAD2C, 10039)
NUI_DASH_IMPORT(9C7DAD7C, 10051)
NUI_DASH_IMPORT(9C7DAD6C, 10053)
NUI_DASH_IMPORT(9C7DAD9C, 10176)
NUI_DASH_IMPORT(9C7DADAC, 10177)
NUI_DASH_IMPORT(9C7DACDC, 10327)
NUI_DASH_IMPORT(9C7DAD8C, 10453)
NUI_DASH_IMPORT(9C7DACAC, 10457)
NUI_DASH_IMPORT(9C7DAC8C, 10557)
NUI_DASH_IMPORT(9C7DACEC, 10618)
NUI_DASH_IMPORT(9C7DADBC, 10621)
NUI_DASH_IMPORT(9C7DADCC, 10622)
NUI_DASH_IMPORT(9C7DACFC, 10734)
NUI_DASH_IMPORT(9C7DAD1C, 11055)
NUI_DASH_IMPORT(9C7DAC6C, 11230)
NUI_DASH_IMPORT(9C7DAC7C, 11231)
