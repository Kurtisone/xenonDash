// Imports `dash.xex` de dash.ExtraAVCodecs.xex recompilé : 31 fonctions du Dashboard, par ordinal.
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

NUI_DASH_IMPORT(9C1D5EFC, 10499)
NUI_DASH_IMPORT(9C1D5E2C, 10760)
NUI_DASH_IMPORT(9C1D5E3C, 10761)
NUI_DASH_IMPORT(9C1D5DEC, 10762)
NUI_DASH_IMPORT(9C1D5E0C, 10763)
NUI_DASH_IMPORT(9C1D5E1C, 10764)
NUI_DASH_IMPORT(9C1D5D9C, 10771)
NUI_DASH_IMPORT(9C1D5E5C, 10772)
NUI_DASH_IMPORT(9C1D5EBC, 10773)
NUI_DASH_IMPORT(9C1D5DFC, 10779)
NUI_DASH_IMPORT(9C1D5D8C, 10780)
NUI_DASH_IMPORT(9C1D5D5C, 10781)
NUI_DASH_IMPORT(9C1D5DBC, 10782)
NUI_DASH_IMPORT(9C1D5F0C, 10783)
NUI_DASH_IMPORT(9C1D5F1C, 10784)
NUI_DASH_IMPORT(9C1D5D7C, 10792)
NUI_DASH_IMPORT(9C1D5ECC, 10793)
NUI_DASH_IMPORT(9C1D5E4C, 10794)
NUI_DASH_IMPORT(9C1D5F3C, 10795)
NUI_DASH_IMPORT(9C1D5E6C, 10800)
NUI_DASH_IMPORT(9C1D5EAC, 10802)
NUI_DASH_IMPORT(9C1D5DCC, 10803)
NUI_DASH_IMPORT(9C1D5DDC, 10804)
NUI_DASH_IMPORT(9C1D5EDC, 10805)
NUI_DASH_IMPORT(9C1D5E7C, 10806)
NUI_DASH_IMPORT(9C1D5E8C, 10807)
NUI_DASH_IMPORT(9C1D5E9C, 10808)
NUI_DASH_IMPORT(9C1D5EEC, 10809)
NUI_DASH_IMPORT(9C1D5F2C, 11220)
NUI_DASH_IMPORT(9C1D5DAC, 11553)
NUI_DASH_IMPORT(9C1D5D6C, 11554)
