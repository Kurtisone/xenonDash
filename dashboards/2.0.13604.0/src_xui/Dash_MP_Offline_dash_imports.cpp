// Imports `dash.xex` de Dash.MP.Offline.lex recompilé : 41 fonctions du Dashboard, par ordinal.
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

NUI_DASH_IMPORT(9C675EF0, 10566)
NUI_DASH_IMPORT(9C675ED0, 10618)
NUI_DASH_IMPORT(9C675EC0, 11232)
NUI_DASH_IMPORT(9C676230, 11261)
NUI_DASH_IMPORT(9C676160, 11286)
NUI_DASH_IMPORT(9C676200, 11293)
NUI_DASH_IMPORT(9C6761D0, 11299)
NUI_DASH_IMPORT(9C676260, 11304)
NUI_DASH_IMPORT(9C676250, 11311)
NUI_DASH_IMPORT(9C676140, 11313)
NUI_DASH_IMPORT(9C6762E0, 11314)
NUI_DASH_IMPORT(9C676280, 11319)
NUI_DASH_IMPORT(9C675EB0, 11320)
NUI_DASH_IMPORT(9C6761F0, 11321)
NUI_DASH_IMPORT(9C676240, 11327)
NUI_DASH_IMPORT(9C6761E0, 11329)
NUI_DASH_IMPORT(9C6761C0, 11331)
NUI_DASH_IMPORT(9C6762F0, 11335)
NUI_DASH_IMPORT(9C676220, 11339)
NUI_DASH_IMPORT(9C6762B0, 11345)
NUI_DASH_IMPORT(9C675F00, 11346)
NUI_DASH_IMPORT(9C676210, 11349)
NUI_DASH_IMPORT(9C6761A0, 11350)
NUI_DASH_IMPORT(9C676190, 11366)
NUI_DASH_IMPORT(9C6761B0, 11370)
NUI_DASH_IMPORT(9C6762A0, 11380)
NUI_DASH_IMPORT(9C6762D0, 11381)
NUI_DASH_IMPORT(9C676180, 11382)
NUI_DASH_IMPORT(9C675EE0, 11389)
NUI_DASH_IMPORT(9C675EA0, 11392)
NUI_DASH_IMPORT(9C676270, 11393)
NUI_DASH_IMPORT(9C675E90, 11396)
NUI_DASH_IMPORT(9C676290, 11399)
NUI_DASH_IMPORT(9C676150, 11400)
NUI_DASH_IMPORT(9C6762C0, 11403)
NUI_DASH_IMPORT(9C676170, 11404)
NUI_DASH_IMPORT(9C675E70, 11436)
NUI_DASH_IMPORT(9C675E60, 11438)
NUI_DASH_IMPORT(9C675E80, 11471)
NUI_DASH_IMPORT(9C676120, 11491)
NUI_DASH_IMPORT(9C676130, 11493)
