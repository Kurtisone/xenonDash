// Boîtes de message de l'hôte : texte remplacé pendant l'affichage (sub_819A53C0, en bas) et légende X, à côté de « A » et « B »
// (docs/xam_services.md). La scène de la boîte (skin de
// XAM) a déjà un bouton `btnX`, jamais mis en page par XAM : libellé, place à la suite de « B » (calcul de sub_8186DB90, qui
// place « B » après « A ») puis visuel rattaché — celui posé à la création ne dessine que la lettre.
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>

#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/func.h>

#include "../../../common/src/dash_xam_redirect.h"

extern "C" void __imp__sub_8186E320(PPCContext& __restrict, uint8_t*);  // création de la boîte, r5 = titre
extern "C" void sub_81989140(PPCContext& __restrict, uint8_t*);         // XuiElementGetChildById
extern "C" void sub_818F7F18(PPCContext& __restrict, uint8_t*);         // texte d'un contrôle
extern "C" void sub_81870580(PPCContext& __restrict, uint8_t*);         // montrer ou cacher
extern "C" void sub_81988BD0(PPCContext& __restrict, uint8_t*);         // XuiElementGetPosition
extern "C" void sub_81988C40(PPCContext& __restrict, uint8_t*);         // XuiElementSetPosition
extern "C" void sub_81988B68(PPCContext& __restrict, uint8_t*);         // XuiElementSetBounds
extern "C" void sub_8198B748(PPCContext& __restrict, uint8_t*);         // XuiControlGetVisual
extern "C" void sub_8198B850(PPCContext& __restrict, uint8_t*);         // XuiControlAttachVisual
extern "C" void sub_8187F198(PPCContext& __restrict, uint8_t*);         // texte d'un bouton
extern "C" void sub_8198BF30(PPCContext& __restrict, uint8_t*);         // encombrement d'un texte dans un présentateur
extern "C" void __imp__sub_819A53C0(PPCContext& __restrict, uint8_t*);  // XuiTimersRun

namespace {

constexpr uint32_t kBoxElement = 0x81BF9174;  // élément « MessageBox » de la dernière boîte (sub_8186D9C0)
constexpr uint32_t kLegendGap = 0x817E29C4;   // flottant : écart entre deux entrées de la légende

struct Xui {
  const PPCContext& caller;
  uint8_t* base;
  uint32_t mem;  // zone de travail sur la pile invitée, sous le cadre de l'appelant

  uint32_t Call(void (*fn)(PPCContext& __restrict, uint8_t*), uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0) {
    PPCContext c = caller;
    c.r1.u64 = mem - 0x100;
    c.r3.u64 = r3;
    c.r4.u64 = r4;
    c.r5.u64 = r5;
    c.f1.f64 = 160.0;  // largeur et hauteur d'une entrée (XuiElementSetBounds), comme « A » et « B »
    c.f2.f64 = 22.0;
    fn(c, base);
    return c.r3.u32;
  }
  uint32_t Word(uint32_t a) { return __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + a)); }
  void SetWord(uint32_t a, uint32_t v) { *reinterpret_cast<uint32_t*>(base + a) = __builtin_bswap32(v); }
  float Float(uint32_t a) { return __builtin_bit_cast(float, Word(a)); }
  void SetFloat(uint32_t a, float v) { SetWord(a, __builtin_bit_cast(uint32_t, v)); }
  uint32_t Str(uint32_t a, const std::u16string& s) {
    for (size_t i = 0; i <= s.size(); ++i) {
      const char16_t c = i < s.size() ? s[i] : u'\0';
      base[a + 2 * i] = uint8_t(c >> 8), base[a + 2 * i + 1] = uint8_t(c);
    }
    return a;
  }
  uint32_t Child(uint32_t element, const char16_t* id) {
    SetWord(mem + 0x80, 0);
    Call(sub_81989140, element, Str(mem, id), mem + 0x80);
    return Word(mem + 0x80);
  }
};

}  // namespace

extern "C" void sub_8186E320(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t title = ctx.r5.u32;
  __imp__sub_8186E320(ctx, base);
  if (ctx.r3.s32 < 0 || !title) return;
  std::u16string label = dash::xamredir::TakeBoxXLabel(base + title);
  if (label.empty()) return;
  label.resize(std::min<size_t>(label.size(), 31));

  Xui xui{ctx, base, (ctx.r1.u32 - 0x400) & ~15u};
  const uint32_t mem = xui.mem, box = xui.Word(kBoxElement);
  const uint32_t b = xui.Child(box, u"btnB"), x = xui.Child(box, u"btnX");
  if (!b || !x) return;
  // « X » après « B » : place de B + début de son texte + largeur de ce texte + écart.
  xui.SetWord(mem + 0x80, 0);
  xui.Call(sub_8198B748, b, mem + 0x80);
  const uint32_t visual = xui.Word(mem + 0x80);
  const uint32_t presenter = visual ? xui.Child(visual, u"XuiTextPresenter1") : 0;
  xui.Call(sub_81988BD0, b, mem + 0xA0);
  float left = xui.Float(mem + 0xA0) + 90.f;  // sans présentateur (autre skin) : pas fixe
  if (presenter) {
    xui.Call(sub_81988BD0, presenter, mem + 0xC0);
    xui.Call(sub_8198BF30, presenter, xui.Call(sub_8187F198, b), mem + 0xE0);
    left = xui.Float(mem + 0xA0) + xui.Float(mem + 0xC0) + xui.Float(mem + 0xE8) - xui.Float(mem + 0xE0) + xui.Float(kLegendGap);
  }
  xui.SetFloat(mem + 0xA0, left);
  xui.Call(sub_818F7F18, x, xui.Str(mem + 0x100, label));
  xui.Call(sub_81870580, x, 1);
  xui.Call(sub_81988C40, x, mem + 0xA0);
  xui.Call(sub_81988B68, x);
  xui.Call(sub_8198B850, x);
}

// Texte de la boîte affichée : contrôle « MessageText », frère de « btnA », rempli comme à la création (sub_81999A90 : message par
// sub_818F7F18 ; XuiTextElementSetText le refuse, 0x80300016 : ce n'est pas un élément de texte). Posé avant
// XuiTimersRun, appelée par la seule fonction d'image du HUD (818A1368, déjà prise par src_xam_d3d) juste avant la mise en page.
// Boîte en cours de fermeture : poignée refusée par XUI, sans suite.
extern "C" void sub_819A53C0(PPCContext& __restrict ctx, uint8_t* base) {
  if (std::u16string text; dash::xamredir::TakeBoxText(text)) {
    text.resize(std::min<size_t>(text.size(), 1023));
    Xui xui{ctx, base, (ctx.r1.u32 - 0xC00) & ~15u};
    const uint32_t element = xui.Child(xui.Word(kBoxElement), u"MessageText");
    const uint32_t hr = element ? xui.Call(sub_818F7F18, element, xui.Str(xui.mem + 0x100, text)) : 0x80300016u;
    static bool failed = false;
    if (static_cast<int32_t>(hr) < 0 && !std::exchange(failed, true)) {
      RTLOG_WARN("[xamredir] boîte de message : texte non remplacé, élément {:08X}, r3=0x{:08X}", element, hr);
    }
  }
  __imp__sub_819A53C0(ctx, base);
}
