// Imports `dash.xex` de Dash.Kiosk.lex recompilé : 32 fonctions du Dashboard, par ordinal.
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

NUI_DASH_IMPORT(9B68E7BC, 10000)
NUI_DASH_IMPORT(9B68E79C, 10002)
NUI_DASH_IMPORT(9B68E68C, 10033)
NUI_DASH_IMPORT(9B68E69C, 10177)
NUI_DASH_IMPORT(9B68E7DC, 10479)
NUI_DASH_IMPORT(9B68E7CC, 10481)
NUI_DASH_IMPORT(9B68E7AC, 10484)
NUI_DASH_IMPORT(9B68E6FC, 10660)
NUI_DASH_IMPORT(9B68E67C, 10666)
NUI_DASH_IMPORT(9B68E6AC, 10681)
NUI_DASH_IMPORT(9B68E6EC, 10882)
NUI_DASH_IMPORT(9B68E71C, 11222)
NUI_DASH_IMPORT(9B68E6CC, 11364)
NUI_DASH_IMPORT(9B68E7EC, 11366)
NUI_DASH_IMPORT(9B68E80C, 11370)
NUI_DASH_IMPORT(9B68E7FC, 11375)
NUI_DASH_IMPORT(9B68E82C, 11380)
NUI_DASH_IMPORT(9B68E76C, 11382)
NUI_DASH_IMPORT(9B68E77C, 11389)
NUI_DASH_IMPORT(9B68E81C, 11393)
NUI_DASH_IMPORT(9B68E65C, 11396)
NUI_DASH_IMPORT(9B68E78C, 11399)
NUI_DASH_IMPORT(9B68E74C, 11400)
NUI_DASH_IMPORT(9B68E75C, 11404)
NUI_DASH_IMPORT(9B68E63C, 11438)
NUI_DASH_IMPORT(9B68E64C, 11471)
NUI_DASH_IMPORT(9B68E73C, 11481)
NUI_DASH_IMPORT(9B68E72C, 11483)
NUI_DASH_IMPORT(9B68E66C, 11505)
NUI_DASH_IMPORT(9B68E70C, 11506)
NUI_DASH_IMPORT(9B68E6DC, 11671)
NUI_DASH_IMPORT(9B68E6BC, 11699)
