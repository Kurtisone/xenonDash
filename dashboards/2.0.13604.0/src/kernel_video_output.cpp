// Sortie vidéo de la console (Dashboard Kinect 13604, variante -xam) : prise AV, découverte de l'affichage, mode réel.
//
// Le runtime laisse HalGetCurrentAVPack, VdGetDisplayDiscoveryData et VdQueryRealVideoMode en stubs : r3 inchangé, aucune
// sortie écrite. La liste des résolutions des Paramètres du Dashboard en dépend :
//  - XGetAVPack de XAM (sub_818CAD20) n'est qu'un saut vers HalGetCurrentAVPack : il renvoyait le r3 laissé par son
//    appelant. sub_9225E410 et sub_9225D640 (dash.xex) choisissent la liste selon la prise : 3/4/6/8 ont une liste de
//    modes, et 4/6/8 la liste construite d'après la découverte de l'affichage (tête 0x92953B48) ;
//  - sub_9225D778 passe 35 octets (+0 = taille) à VdGetDisplayDiscoveryData ; si r3 est non nul, il lit le type de liaison
//    (u32 en +29) et des indicateurs (+4) : 1 -> type 4, les 10 modes PC (table 0x9201D330) ; 2 ou 3 -> types 0/2, les
//    4 modes HDTV (table 0x9201D2D4) si +4 & 0x100, sinon types 1/3 sans liste ; toute autre valeur garde le type
//    précédent (5 au départ : aucune liste) ;
//  - sub_9225D640 cherche le mode réel (VdQueryRealVideoMode : X_VIDEO_MODE, largeur +0, hauteur +4, entrelacé +8) dans la
//    liste pour désigner l'entrée courante.
// Avec les stubs, ces choix lisaient des résidus de registres et de pile invités : la liste apparaissait ou non selon les
// appels précédents (elle a disparu quand les fibres de XAM ont reçu leur propre pile hôte). Ici, des sorties déterministes,
// cohérentes avec le XGetAVPack du runtime (6 = VGA) : prise VGA, liaison VGA (+29 = 1, aucun indicateur, taille physique de
// l'écran inconnue : +21/+22 = 0, que les appelants ignorent), mode réel = mode configuré (VdQueryVideoMode).
// VdReadEEDIDBlock et VdEnumerateVideoModes gardent leur stub : le Dashboard remet son tampon EDID à zéro avant l'appel
// (bloc 0 : r3 = 0, échec), et avec la liaison VGA (type 4) le rappel d'énumération (sub_9225CB30) renvoie 0 d'emblée
// sans rien ajouter : ne pas l'appeler revient au même.
// DASH_VIDEO_DISCOVERY=0 rétablit les stubs du runtime (comparaison).
//
// Détection de l'écran hôte (Deck 18/12 : liste PC fixe de 10 modes, « Screen Format » grisé). Les modes viennent maintenant de
// l'écran réel (HostModes : /sys/class/drm/*/modes des sorties connectées, `DASH_VIDEO_MODES=1280x720,1920x1080` pour forcer) :
//  - prise numérique (XGetAVPack 8), liaison 2 : liste construite par VdEnumerateVideoModes, et « Screen Format » activé
//    (mesuré banc 18/12 : grisé en VGA/liaison 1) ;
//  - indicateur 0x100 en +4 = écran HDMI : les réglages affichent « HDMI » au lieu de « DVI » (sub_9225C9B0) et la liste des
//    résolutions passe sous « HDTV Settings » (480p, 720p, 1080i, 1080p, puis les modes hôte). La liaison 3 ajouterait « HDMI
//    Color Space » (sub_9225DDA8), sans effet sur le rendu natif : non annoncée ;
//  - VdEnumerateVideoModes(rappel 0x9225CB30, contexte) appelle le rappel du Dashboard pour chaque mode hôte (struct invitée :
//    +2 largeur u16, +4 hauteur u16, +8 fréquence f32 = 60 exigée ±1, +12 indicateurs : bit 2 = progressif ; sub_9225CB30 ajoute
//    à la liste 0x92979580, compteur 0x92953B4C, 20 au plus). Le rappel n'accepte que les modes de la table 0x9201D330 (10 entrées
//    de 8 octets : largeur u16, hauteur u16, 0x02C8, indicateurs u16, 1080 = hauteur négative) : cette table est réécrite avec les
//    modes hôte (au plus 10 : l'écran natif, 1280x720, 1920x1080 si l'écran le permet, puis les plus grands) ;
//  - mode « réel » (VdQueryRealVideoMode) = mode configuré, ramené à la liste si absent.
// DASH_AVPACK / DASH_VIDEO_LINK / DASH_VIDEO_FLAGS remplacent la prise, la liaison et les indicateurs (mesure) ;
// DASH_VIDEO_LINK=1 rétablit la liste PC fixe VGA, DASH_VIDEO_FLAGS=0 l'écran « DVI ».
//
// Changement de résolution (Paramètres > Console Settings > Display > Screen Resolution, mesure du 2026-11-27) : le Dashboard
// (sub_9225EC80) appelle VdSetDisplayModeOverride(f1 = fréquence, r3 = largeur, r4 = hauteur) ; un retour nul signifie « mode refusé » et
// il remet aussitôt les réglages (XConfig 3/0x15 et 3/0x0A, vus dans le journal) sans afficher la confirmation : choisir 1080 « ne faisait
// rien » (le runtime renvoie 0). Sur la console le noyau applique le mode au contrôleur d'affichage (retour non nul), le Dashboard écrit alors
// XConfig 3/0x15, pose la question « voyez-vous l'image ? » (10 s) et garde le mode si on répond Oui ; Non ou le délai : il appelle
// VdSetDisplayModeOverride(0, 0, 0) et remet les réglages précédents. Ici : le mode annoncé (VdQueryVideoMode, VdQueryRealVideoMode,
// VdQueryVideoFlags, donc XGetVideoMode de XAM et la ligne « Current Setting » du Dashboard) devient celui demandé, retour non nul ;
// (0, 0) revient au mode configuré du runtime. Le rendu natif ne change pas : le Dashboard dessine toujours dans son tampon de 1280x720
// (le matériel le met à l'échelle) et la fenêtre hôte reste telle quelle.
//
// Variantes de synchronisation (mesure gdb du 2026-12-26) : sub_9225EC80 passe en r7 une structure { u32 taille = 16 ; …, u8 variante
// en +12 } et, prise 4, 6 ou 8, réessaie après Non ou le délai avec la variante suivante, jusqu'à ce que le noyau réponde 0. Accepter
// toutes les variantes rouvrait la question sans fin. Une seule synchronisation existe ici : variante > 0 refusée.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>
#include <runtime/ui/flags.h>

#include "kernel_runtime_fn.h"

static void QueryMode(PPCContext& __restrict ctx, uint8_t* base);

namespace dash::xconfig {
uint32_t ScreenSize();  // kernel_xconfig.cpp
}  // namespace dash::xconfig

namespace {
// Mode demandé par VdSetDisplayModeOverride ; width == 0 : aucun (mode configuré du runtime).
struct ModeOverride {
  std::atomic<uint32_t> width{0}, height{0};
  std::atomic<float> refresh{0.f};
};
ModeOverride g_override;

// DASH_VIDEO_START=WxH : mode annoncé dès le démarrage (mesure : « Screen Format » selon le mode courant).
void InitOverrideFromEnv() {
  static const bool once = [] {
    unsigned w = 0, h = 0;
    if (const char* e = std::getenv("DASH_VIDEO_START"); e && std::sscanf(e, "%ux%u", &w, &h) == 2 && w && h) {
      g_override.height.store(h);
      g_override.refresh.store(60.f);
      g_override.width.store(w);
      RTCVAR_SET(present_mode_size, int32_t(w << 16 | h));
    }
    return true;
  }();
  (void)once;
}

constexpr uint32_t kAvPackVga = 6;          // valeur du XGetAVPack du runtime (variante sans XAM)
constexpr uint32_t kAvPackDvi = 8;          // prise numérique : « HDMI » ou « DVI » dans les réglages selon l'indicateur 0x100
constexpr uint32_t kPcTable = 0x9201D330;   // table des modes acceptés par le rappel d'énumération (10 x 8 octets)
constexpr uint32_t kModeCount = 0x92953B4C; // compteur de la liste construite (tête 0x92953B48 + 4)
constexpr int kTableEntries = 10;
constexpr int kListEntries = 20;            // liste construite par sub_9225CB30 (92979580, refuse au-delà de 20 : compteur 0x13)
constexpr uint32_t kDiscoverySize = 35;     // taille passée par tous les appelants (dash.xex et XAM)
constexpr uint32_t kFlagsOffset = 4;        // u32 grand-boutiste : indicateurs de l'écran
constexpr uint32_t kFlagHdmi = 0x100;
constexpr uint32_t kLinkOffset = 29;        // u32 grand-boutiste non aligné : type de liaison
constexpr uint32_t kTimingSize = 16;        // VdSetDisplayModeOverride, r7 : taille annoncée de la structure
constexpr uint32_t kTimingVariant = 12;     // u8 : variante de synchronisation demandée
constexpr uint32_t kLinkVga = 1;
constexpr uint32_t kLinkDvi = 2;

uint32_t EnvU32(const char* name, uint32_t def) {
  const char* e = std::getenv(name);
  return (e && *e) ? static_cast<uint32_t>(std::strtoul(e, nullptr, 0)) : def;
}
uint32_t LinkType() { return EnvU32("DASH_VIDEO_LINK", kLinkDvi); }

// Écran large = au moins 3:2 (16:10, 16:9, 5:3) ; 4:3 et 5:4 = normal.
bool IsWide(uint32_t w, uint32_t h) { return w * 10 >= h * 15; }

bool Enabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_VIDEO_DISCOVERY");
    return !(e && *e == '0');
  }();
  return on;
}
struct Mode {
  uint32_t w, h;
};

// Modes de l'écran hôte : sorties DRM connectées, ou DASH_VIDEO_MODES. Écran en portrait (Deck : 800x1280) : largeur et hauteur échangées.
std::vector<Mode> ParseModes(const std::string& text, char sep) {
  std::vector<Mode> out;
  std::stringstream ss(text);
  std::string tok;
  while (std::getline(ss, tok, sep)) {
    unsigned w = 0, h = 0;
    if (std::sscanf(tok.c_str(), "%ux%u", &w, &h) == 2 && w >= 320 && h >= 200) {
      if (w < h) std::swap(w, h);
      out.push_back({w, h});
    }
  }
  return out;
}

// Modes « de forme » : la forme de l'image affichée est celle du mode choisi (VdQueryVideoMode → rapport d'aspect du presenter),
// d'où le choix du format 4:3, 16:10, 16:9, 21:9, 32:9 par la liste des résolutions (ajoutés s'ils tiennent dans l'écran natif).
const std::vector<Mode> kShapeModes = {{640, 480},   {1024, 768},  {1600, 1200}, {1280, 800},  {1920, 1200}, {1280, 720},
                                       {1920, 1080}, {2560, 1080}, {3440, 1440}, {3840, 1080}, {5120, 1440}};

std::vector<Mode> DetectHostModes() {
  std::vector<Mode> raw;
  Mode native{0, 0};  // mode préféré = premier mode listé par le noyau (5120x1440 : plus petit en surface que 3840x2160)
  if (const char* e = std::getenv("DASH_VIDEO_MODES"); e && *e) {
    raw = ParseModes(e, ',');
  } else {
    std::error_code ec;
    for (const auto& d : std::filesystem::directory_iterator("/sys/class/drm", ec)) {
      std::ifstream st(d.path() / "status");
      std::string state;
      if (!st || !std::getline(st, state) || state != "connected") continue;
      std::ifstream md(d.path() / "modes");
      std::string line;
      while (md && std::getline(md, line)) {
        auto m = ParseModes(line, '\n');
        if (!native.w && !m.empty()) native = m[0];
        raw.insert(raw.end(), m.begin(), m.end());
      }
    }
  }
  // Sans écran identifiable (banc Xvfb, session sans DRM) : les modes classiques de la liste PC, jusqu'au 1080p.
  if (raw.empty()) raw = {{640, 480}, {848, 480}, {1024, 768}, {1280, 720}, {1280, 768}, {1280, 1024}, {1360, 768}, {1440, 900}, {1680, 1050}, {1920, 1080}};
  if (!native.w) native = raw[0];
  const uint32_t nw = native.w, nh = native.h;
  // Modes de la table du Dashboard utilisables en plus des modes hôte : classiques tenant dans l'écran natif.
  std::vector<Mode> all = raw;
  const bool forced = std::getenv("DASH_VIDEO_MODES") && *std::getenv("DASH_VIDEO_MODES");  // liste figée (banc) : rien d'ajouté
  if (!forced)
    for (const Mode& c : kShapeModes)
      if (c.w <= nw && c.h <= nh) all.push_back(c);
  std::vector<Mode> uniq;
  for (const auto& m : all) {
    if (m.w < 640 || m.h < 480 || m.w > 7680 || m.h > 4320) continue;
    if (std::none_of(uniq.begin(), uniq.end(), [&](const Mode& u) { return u.w == m.w && u.h == m.h; })) uniq.push_back(m);
  }
  if (uniq.empty()) uniq.push_back({1280, 720});
  auto area = [](const Mode& m) { return static_cast<uint64_t>(m.w) * m.h; };
  auto is_shape = [](const Mode& m) {
    return std::any_of(kShapeModes.begin(), kShapeModes.end(), [&](const Mode& c) { return c.w == m.w && c.h == m.h; });
  };
  auto rank = [&](const Mode& m) -> uint64_t {  // plus petit = gardé en premier
    if (m.w == nw && m.h == nh) return 0;
    if (m.w == 1280 && m.h == 720) return 1;
    if (m.w == 1920 && m.h == 1080) return 2;
    if (m.w == 640 && m.h == 480) return 3;
    if (is_shape(m)) return 4;
    return 5 + (UINT64_C(1) << 40) / std::max<uint64_t>(area(m), 1);  // les plus grands d'abord
  };
  std::stable_sort(uniq.begin(), uniq.end(), [&](const Mode& a, const Mode& b) { return rank(a) < rank(b); });
  if (uniq.size() > static_cast<size_t>(kListEntries)) uniq.resize(kListEntries);
  std::sort(uniq.begin(), uniq.end(), [](const Mode& a, const Mode& b) { return a.w < b.w || (a.w == b.w && a.h < b.h); });
  return uniq;
}

const std::vector<Mode>& HostModes() {
  static const std::vector<Mode> modes = [] {
    auto v = DetectHostModes();
    std::string list;
    for (const auto& m : v) list += (list.empty() ? "" : " ") + std::to_string(m.w) + "x" + std::to_string(m.h);
    RTLOG_INFO("[vd] modes de l'écran hôte retenus : {}", list);
    return v;
  }();
  return modes;
}

void Put16(uint8_t* base, uint32_t addr, uint16_t v) {
  v = __builtin_bswap16(v);
  std::memcpy(base + addr, &v, 2);
}

// Réécrit la table 0x9201D330 avec les modes hôte (entrées au-delà : copie de la dernière, jamais ajoutée : le rappel n'est appelé
// que pour les modes hôte). Hauteur 1080 = négative (progressif), indicateur 0x8000 = grand écran (16:10 et plus large).
void WriteModeTable(uint8_t* base) {
  const auto& modes = HostModes();
  for (int i = 0; i < kTableEntries; ++i) {
    const Mode& m = modes[std::min<size_t>(i, modes.size() - 1)];
    const uint32_t a = kPcTable + 8 * i;
    Put16(base, a, static_cast<uint16_t>(m.w));
    Put16(base, a + 2, static_cast<uint16_t>(m.h == 1080 ? static_cast<uint16_t>(-1080) : m.h));
    Put16(base, a + 4, 0x02C8);
    Put16(base, a + 6, static_cast<uint16_t>(0x2000 | (IsWide(m.w, m.h) ? 0x8000 : 0)));
  }
}
}  // namespace

RT_HOOK_RAW(__imp__HalGetCurrentAVPack) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__HalGetCurrentAVPack");
  if (!Enabled()) {
    rt(ctx, base);
    return;
  }
  ctx.r3.u64 = EnvU32("DASH_AVPACK", LinkType() == kLinkVga ? kAvPackVga : kAvPackDvi);
}

RT_HOOK_RAW(__imp__VdGetDisplayDiscoveryData) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdGetDisplayDiscoveryData");
  if (!Enabled()) {
    rt(ctx, base);
    return;
  }
  const uint32_t p = ctx.r3.u32;
  uint32_t size = 0;
  if (p) {
    std::memcpy(&size, base + p, 4);
    size = __builtin_bswap32(size);
  }
  static std::atomic<bool> logged{false};
  if (!p || size < kDiscoverySize) {  // aucun appelant connu ne le fait : échec, sans rien écrire
    RTLOG_WARN("[vd] VdGetDisplayDiscoveryData({:08X}) taille {} refusée (lr {:08X})", p, size, static_cast<uint32_t>(ctx.lr));
    ctx.r3.u64 = 0;
    return;
  }
  uint8_t* d = base + p;
  std::memset(d + 4, 0, kDiscoverySize - 4);  // jamais au-delà des 35 octets : le reste appartient à l'appelant
  const uint32_t link = __builtin_bswap32(LinkType());
  std::memcpy(d + kLinkOffset, &link, 4);
  const uint32_t flags = EnvU32("DASH_VIDEO_FLAGS", LinkType() == kLinkVga ? 0 : kFlagHdmi);
  const uint32_t flags_be = __builtin_bswap32(flags);
  std::memcpy(d + kFlagsOffset, &flags_be, 4);
  if (LinkType() != kLinkVga) WriteModeTable(base);
  if (!logged.exchange(true))
    RTLOG_INFO("[vd] découverte de l'affichage : liaison {} (+29), indicateurs 0x{:X} (+4), prise AV {} (lr {:08X})", LinkType(), flags,
                EnvU32("DASH_AVPACK", LinkType() == kLinkVga ? kAvPackVga : kAvPackDvi), static_cast<uint32_t>(ctx.lr));
  ctx.r3.u64 = 1;
}

RT_HOOK_RAW(__imp__VdQueryRealVideoMode) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdQueryRealVideoMode");
  if (!Enabled() || !ctx.r3.u32) {
    rt(ctx, base);
    return;
  }
  QueryMode(ctx, base);
}

// Mode annoncé au Dashboard : celui demandé, sinon celui gardé dans les réglages (sur console le noyau l'applique au démarrage).
static bool AnnouncedMode(uint32_t& w, uint32_t& h) {
  w = g_override.width.load();
  h = g_override.height.load();
  if (!w) {
    const uint32_t saved = dash::xconfig::ScreenSize();
    w = saved >> 16;
    h = saved & 0xFFFF;
  }
  return w && h;
}

// X_VIDEO_MODE (48 octets, grand-boutiste) : le mode configuré du runtime, remplacé par le mode annoncé s'il y en a un.
static void QueryMode(PPCContext& __restrict ctx, uint8_t* base) {
  static PPCFunc* rt_mode = dash::RuntimeFunction("__imp__VdQueryVideoMode");
  const uint32_t p = ctx.r3.u32;
  InitOverrideFromEnv();
  rt_mode(ctx, base);
  uint32_t w = 0, h = 0;
  if (!Enabled() || !p || !AnnouncedMode(w, h)) return;
  auto put32 = [&](uint32_t off, uint32_t v) {
    v = __builtin_bswap32(v);
    std::memcpy(base + p + off, &v, 4);
  };
  put32(0, w);
  put32(4, h);
  put32(8, 0);                                  // entrelacé
  put32(12, 1);                                 // écran large, 4:3 et 5:4 compris : annoncé « normal », le Dashboard ne dessine plus (écran gris)
  put32(16, (w >= 1280 || h >= 720) ? 1 : 0);   // haute définition
  float hz = g_override.refresh.load();
  if (hz <= 0.f) hz = 60.f;
  uint32_t bits;
  std::memcpy(&bits, &hz, 4);
  put32(20, bits);
}

RT_HOOK_RAW(__imp__VdQueryVideoMode) { QueryMode(ctx, base); }

RT_HOOK_RAW(__imp__VdQueryVideoFlags) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdQueryVideoFlags");
  InitOverrideFromEnv();
  uint32_t w = 0, h = 0;
  if (!Enabled() || !AnnouncedMode(w, h)) {
    rt(ctx, base);
    return;
  }
  ctx.r3.u64 = 1u | (w >= 1024 ? 2u : 0u) | (w >= 1920 ? 4u : 0u);
}

RT_HOOK_RAW(__imp__VdSetDisplayModeOverride) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdSetDisplayModeOverride");
  if (!Enabled()) {
    rt(ctx, base);
    return;
  }
  const uint32_t w = ctx.r3.u32, h = ctx.r4.u32;
  const float hz = static_cast<float>(ctx.f1.f64);
  if (w == 0 && h == 0) {
    if (g_override.width.exchange(0))
      RTLOG_INFO("[vd] VdSetDisplayModeOverride(0, 0) : retour au mode configuré (lr {:08X})", static_cast<uint32_t>(ctx.lr));
    g_override.height.store(0);
    ctx.r3.u64 = 1;
    return;
  }
  if (w < 320 || w > 7680 || h < 200 || h > 4320) {
    RTLOG_WARN("[vd] VdSetDisplayModeOverride({}x{}) refusé : hors limites", w, h);
    ctx.r3.u64 = 0;
    return;
  }
  if (const uint32_t t = ctx.r7.u32) {
    uint32_t size;
    std::memcpy(&size, base + t, 4);
    if (__builtin_bswap32(size) == kTimingSize && base[t + kTimingVariant] != 0) {
      RTLOG_INFO("[vd] VdSetDisplayModeOverride({}x{}) refusé : pas de variante {}", w, h, base[t + kTimingVariant]);
      ctx.r3.u64 = 0;
      return;
    }
  }
  g_override.height.store(h);
  g_override.refresh.store(hz);
  g_override.width.store(w);
  RTLOG_INFO("[vd] VdSetDisplayModeOverride({}x{}, {:.1f} Hz) : mode annoncé (lr {:08X})", w, h, hz, static_cast<uint32_t>(ctx.lr));
  ctx.r3.u64 = 1;
}

// VdEnumerateVideoModes(rappel, contexte) : appelé par sub_9225E1A8 juste après la découverte (liaison 2/3, indicateur 0x100 absent :
// la liste est celle que le rappel construit). Chaque mode hôte est présenté au rappel du Dashboard (struct de 16 octets sur la pile
// invitée, sous le cadre de l'appelant). Retour : 0 (succès).
RT_HOOK_RAW(__imp__VdEnumerateVideoModes) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__VdEnumerateVideoModes");
  const uint32_t cb = ctx.r3.u32, user = ctx.r4.u32;
  if (!Enabled() || LinkType() == kLinkVga || !cb) {
    rt(ctx, base);
    return;
  }
  auto* ks = RT_KERNEL_STATE();
  PPCFunc* fn = ks ? ks->function_dispatcher()->GetFunction(cb) : nullptr;
  if (!fn) {
    RTLOG_WARN("[vd] VdEnumerateVideoModes : rappel {:08X} absent", cb);
    ctx.r3.u64 = 0xC0000001u;
    return;
  }
  int n = 0;
  for (const Mode& m : HostModes()) {
    PPCContext c = ctx;
    const uint32_t sp = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
    c.r1.u64 = sp - 0x100;
    uint8_t* s = base + sp;
    std::memset(s, 0, 16);
    Put16(base, sp + 2, static_cast<uint16_t>(m.w));
    Put16(base, sp + 4, static_cast<uint16_t>(m.h));
    // Liste blanche de 10 entrées (sub_9225CB30, boucle jusqu'à 0x50) : le mode présenté y est mis en entrée 0, ce qui lève la limite
    // de 10 (reste celle de la liste construite : 20).
    Put16(base, kPcTable, static_cast<uint16_t>(m.w));
    Put16(base, kPcTable + 2, static_cast<uint16_t>(m.h));
    const float hz = 60.f;
    uint32_t bits;
    std::memcpy(&bits, &hz, 4);
    bits = __builtin_bswap32(bits);
    std::memcpy(s + 8, &bits, 4);
    // indicateurs : bit 0x4 (progressif) refusé par les types 1/3 (mesure banc 18/12) ; bit 0x2 = format 4:3 (entrée sans 0x8000)
    const uint32_t flags = __builtin_bswap32(IsWide(m.w, m.h) ? 0u : 2u);
    std::memcpy(s + 12, &flags, 4);
    c.r3.u64 = sp;
    c.r4.u64 = user;
    c.lr = ctx.lr;
    fn(c, base);
    ++n;
  }
  WriteModeTable(base);
  uint32_t count;
  std::memcpy(&count, base + kModeCount, 4);
  RTLOG_INFO("[vd] VdEnumerateVideoModes : {} modes présentés au rappel {:08X}, liste construite : {}", n, cb, __builtin_bswap32(count));
  ctx.r3.u64 = 0;
}
