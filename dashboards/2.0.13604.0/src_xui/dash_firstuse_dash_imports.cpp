// Imports `dash.xex` de dash.firstuse.xex recompilé : 44 fonctions du Dashboard, par ordinal.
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

NUI_DASH_IMPORT(9B775F7C, 10016)
NUI_DASH_IMPORT(9B775F4C, 10018)
NUI_DASH_IMPORT(9B775EDC, 10019)
NUI_DASH_IMPORT(9B775EEC, 10029)
NUI_DASH_IMPORT(9B775F6C, 10031)
NUI_DASH_IMPORT(9B775EBC, 10033)
NUI_DASH_IMPORT(9B775ECC, 10036)
NUI_DASH_IMPORT(9B775FBC, 10038)
NUI_DASH_IMPORT(9B775FCC, 10039)
NUI_DASH_IMPORT(9B775F9C, 10051)
NUI_DASH_IMPORT(9B775F8C, 10053)
NUI_DASH_IMPORT(9B7760EC, 10157)
NUI_DASH_IMPORT(9B7760BC, 10158)
NUI_DASH_IMPORT(9B7760AC, 10160)
NUI_DASH_IMPORT(9B775FDC, 10176)
NUI_DASH_IMPORT(9B775EAC, 10177)
NUI_DASH_IMPORT(9B775FEC, 10190)
NUI_DASH_IMPORT(9B775FFC, 10192)
NUI_DASH_IMPORT(9B77600C, 10193)
NUI_DASH_IMPORT(9B775EFC, 10254)
NUI_DASH_IMPORT(9B775FAC, 10453)
NUI_DASH_IMPORT(9B775E9C, 10457)
NUI_DASH_IMPORT(9B77609C, 10479)
NUI_DASH_IMPORT(9B77608C, 10482)
NUI_DASH_IMPORT(9B77604C, 10484)
NUI_DASH_IMPORT(9B77605C, 10491)
NUI_DASH_IMPORT(9B77607C, 10492)
NUI_DASH_IMPORT(9B775E8C, 10557)
NUI_DASH_IMPORT(9B77602C, 10566)
NUI_DASH_IMPORT(9B77603C, 10618)
NUI_DASH_IMPORT(9B7760FC, 10621)
NUI_DASH_IMPORT(9B77610C, 10622)
NUI_DASH_IMPORT(9B775F2C, 10661)
NUI_DASH_IMPORT(9B775F3C, 10664)
NUI_DASH_IMPORT(9B7760CC, 10852)
NUI_DASH_IMPORT(9B77606C, 10924)
NUI_DASH_IMPORT(9B7760DC, 10925)
NUI_DASH_IMPORT(9B77601C, 11055)
NUI_DASH_IMPORT(9B775E5C, 11145)
NUI_DASH_IMPORT(9B775F5C, 11146)
NUI_DASH_IMPORT(9B775E6C, 11230)
NUI_DASH_IMPORT(9B775E7C, 11231)
NUI_DASH_IMPORT(9B775F1C, 11505)
NUI_DASH_IMPORT(9B775F0C, 11532)
