// Police de XAM recompilé : glyphe Gamerscore U+E00A (« <score> G » du Guide et des listes de succès, écrit par XAM avec %u %lc).
//
// XAM n'a qu'une police, choisie par sub_8189C918 (chemin L"file://media:/Xenon{JK,C,SC}Latin.xtt" rendu dans r3) : hors région 258,
// XenonJKLatin, qui ne contient pas U+E00A dans les polices de la 13604 ; XenonSCLatin le contient. Même remplacement que pour
// dash.xex (../src/dash_font_patch.cpp). sub_8189C980 rend le chemin du correctif .xttp1/.xttp2 de cette police (0 = aucun) : celui de
// JKLatin ne s'applique pas à SCLatin, et port_dashboard.py n'importe pas de correctif SCLatin → celui de SCLatin s'il existe, sinon
// aucun. Seulement si media:\XenonSCLatin.xtt existe (une police introuvable efface tout le texte). DASH_FONT_PATCH=0 désactive.

#include <cstdint>
#include <cstdlib>

#include <runtime/filesystem.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/func.h>
#include <runtime/system/kernel_state.h>

extern "C" void __imp__sub_8189C918(PPCContext& __restrict, uint8_t*);
extern "C" void __imp__sub_8189C980(PPCContext& __restrict, uint8_t*);

namespace {

bool UseScLatin() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_FONT_PATCH");
    if (e && e[0] == '0') return false;
    if (!RT_KERNEL_FS()->ResolvePath("media:\\XenonSCLatin.xtt")) {
      RTLOG_WARN("[xam] police media:\\XenonSCLatin.xtt absente : XenonJKLatin reste la police de XAM (pas d'icône Gamerscore)");
      return false;
    }
    RTLOG_INFO("[xam] police de XAM : XenonSCLatin (icône Gamerscore)");
    return true;
  }();
  return on;
}

}  // namespace

extern "C" void sub_8189C918(PPCContext& __restrict ctx, uint8_t* base) {
  constexpr uint32_t kJkLatin = 0x817E5D78, kScLatin = 0x817E5DF4;
  __imp__sub_8189C918(ctx, base);
  if (ctx.r3.u32 == kJkLatin && UseScLatin()) ctx.r3.u64 = kScLatin;
}

extern "C" void sub_8189C980(PPCContext& __restrict ctx, uint8_t* base) {
  constexpr uint32_t kJkPatch1 = 0x817E5F08, kScPatch1 = 0x817E5F90, kJkPatch2 = 0x817E5E38, kScPatch2 = 0x817E5EC0;
  __imp__sub_8189C980(ctx, base);
  const bool first = ctx.r3.u32 == kJkPatch1;
  if ((!first && ctx.r3.u32 != kJkPatch2) || !UseScLatin()) return;
  const bool present = RT_KERNEL_FS()->ResolvePath(first ? "media:\\XenonSCLatin.xttp1" : "media:\\XenonSCLatin.xttp2") != nullptr;
  ctx.r3.u64 = present ? (first ? kScPatch1 : kScPatch2) : 0;
}
