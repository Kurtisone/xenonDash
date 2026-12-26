// Légende X « Options » de la page d'un jeu (Game Library : « Play Game » / « Delete Game »), dessinée par le Dashboard.
//
// La scène (Arcade::CTitleActionPanel, TitleActionsPanel.xur) a déjà un bouton `legend_x`, « Rate » : montré seulement si la
// note Xbox LIVE du titre est disponible, donc jamais ici. L'hôte le reprend quand le Dashboard le laisse caché, pour les jeux
// construits ici : mêmes options qu'en lançant avec X tenu (dash_game_options.cpp).
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>

#include <runtime/hook.h>
#include <runtime/logging.h>

#include "dash_game_options.h"
#include "dash_i18n.h"
#include "dash_launch.h"

extern "C" void __imp__sub_9229B728(PPCContext& __restrict, uint8_t*);  // liste et légende de la page
extern "C" void __imp__sub_9229C030(PPCContext& __restrict, uint8_t*);  // entrée de la page actionnée
extern "C" void sub_92266D08(PPCContext& __restrict, uint8_t*);         // texte d'un contrôle
extern "C" void sub_9216E3F0(PPCContext& __restrict, uint8_t*);         // montrer ou cacher
extern "C" void sub_922DC328(PPCContext& __restrict, uint8_t*);         // activer ou désactiver

namespace {

// Champs de la page (CTitleActionPanel).
constexpr uint32_t kLegendX = 3220;  // bouton legend_x
constexpr uint32_t kTitle = 3256;    // fiche du titre ; +40 : liste chaînée de ses exemplaires installés
constexpr uint32_t kRate = 3296;     // le Dashboard montre lui-même legend_x (« Rate »)

uint32_t Word(const uint8_t* base, uint32_t a) { return a ? __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + a)) : 0; }

// Jeu construit ici dont c'est la page : un de ses exemplaires est un paquet de l'hôte, « xdlib_<titre> » (dash_library.cpp).
std::optional<dash::launch::Game> PageGame(const uint8_t* base, uint32_t page) {
  if (Word(base, page + kRate) || !dash::options::BoxesAvailable()) return std::nullopt;
  uint32_t node = Word(base, Word(base, page + kTitle) ? Word(base, page + kTitle) + 40 : 0);
  for (int i = 0; node && i < 8; ++i, node = Word(base, node + 4)) {
    const uint32_t copy = Word(base, node);
    if (!copy) continue;
    const char* file = reinterpret_cast<const char*>(base + copy + 264);  // nom de fichier du contenu
    if (std::strncmp(file, "xdlib_", 6) != 0) continue;
    auto g = dash::launch::Find(uint32_t(std::strtoul(std::string(file + 6, 8).c_str(), nullptr, 16)));
    if (g && !g->recipe.empty()) return g;
  }
  return std::nullopt;
}

}  // namespace

// Le Dashboard recache legend_x à chaque passage quand il n'a pas de « Rate » : rien ne reste sur une autre page.
RT_HOOK_RAW(sub_9229B728) {
  const uint32_t page = ctx.r3.u32;
  __imp__sub_9229B728(ctx, base);
  const uint32_t button = Word(base, page + kLegendX);
  if (!button || !PageGame(base, page)) return;
  const std::u16string label = [] {
    std::u16string s;
    for (const char* p = dash::i18n::Text(dash::i18n::Msg::kOptionsKey); *p; ++p) {
      const uint8_t c = uint8_t(*p);
      if (c < 0x80) s.push_back(c);
      else if ((c & 0xE0) == 0xC0 && p[1]) s.push_back(char16_t(((c & 0x1F) << 6) | (uint8_t(*++p) & 0x3F)));
    }
    return s;
  }();
  PPCContext c = ctx;
  const uint32_t text = (ctx.r1.u32 - 0x200) & ~15u;  // sur la pile invitée, sous le cadre de l'appelant
  for (size_t i = 0; i <= label.size(); ++i) {
    const char16_t u = i < label.size() ? label[i] : u'\0';
    base[text + 2 * i] = uint8_t(u >> 8), base[text + 2 * i + 1] = uint8_t(u);
  }
  c.r1.u64 = text - 0x100;
  c.r3.u64 = button;
  c.r4.u64 = text;
  sub_92266D08(c, base);
  // Le Dashboard désactive et cache le bouton ensemble (« Rate » absent) : les deux à rétablir.
  for (auto* set : {sub_922DC328, sub_9216E3F0}) {
    c.r3.u64 = button;
    c.r4.u64 = 1;
    set(c, base);
  }
}

// r4 = contrôle actionné, r5 = « traité ».
RT_HOOK_RAW(sub_9229C030) {
  const uint32_t page = ctx.r3.u32, control = ctx.r4.u32, handled = ctx.r5.u32;
  if (control && control == Word(base, page + kLegendX)) {
    if (auto g = PageGame(base, page)) {
      RTLOG_INFO("[dash] {} : X sur la page du jeu, options", g->name);
      if (handled) *reinterpret_cast<uint32_t*>(base + handled) = __builtin_bswap32(1u);
      ctx.r3.u64 = 0;
      // La mise à jour en attente se lit par un outil externe : hors du fil de l'interface.
      std::thread([game = *g] { dash::options::ShowMenu(game); }).detach();
      return;
    }
  }
  __imp__sub_9229C030(ctx, base);
}
