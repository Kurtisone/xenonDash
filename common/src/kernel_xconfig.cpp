// xenondash common - réglages de console (XConfig) complémentaires pour XAM recompilé (palier N4).
//
// Le runtime n'implémente que quelques réglages (ExGetXConfigSetting : langue, fuseau, région AV...) et laisse ExSetXConfigSetting en
// stub. XAM recompilé lit et écrit d'autres réglages pendant la création d'un profil et la connexion : compteur de XUID
// (catégorie 1), adresse MAC (2), profil par défaut / contrôle parental (3), console (7)... Ici :
//   - ExSetXConfigSetting et le RMW rangent la valeur en mémoire ; les réglages de l'utilisateur et de la console (catégories 3 à 7)
//     sont en plus écrits dans <game_data_root>/xconfig.toml et relus au lancement suivant (voir « Persistance » plus bas) ;
//   - ExGetXConfigSetting rend d'abord la valeur rangée, puis celle du runtime, puis, pour un réglage de l'utilisateur (catégorie 3)
//     ou de la console (7) que le runtime ignore, des zéros de la taille demandée (console neuve : aucun réglage posé).
// Les catégories 1 (statistiques) et 2 (sécurisées : MAC, clés) restent en échec quand le runtime les ignore : XAM génère alors un XUID
// local aléatoire ; aucun identifiant ni secret de console n'est fabriqué.

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <cstdint>
#include <cstring>
#include <map>
#include <set>
#include <mutex>
#include <optional>
#include <vector>

#include <fmt/format.h>
#include <toml++/toml.hpp>

#include <runtime/cvar.h>
#include <runtime/rt_app.h>
#include <runtime/ui/flags.h>
#include "dash_launch.h"
#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xex_module.h>

#include "dash_file.h"
#include "host_timezone.h"
#include "kernel_runtime_fn.h"
#include "timezone_table.h"
#include "dash_xam_runtime.h"

RTCVAR_DECLARE(std::string, game_data_root);
RTCVAR_DECLARE(uint32_t, user_language);
RTCVAR_DECLARE(uint32_t, user_country);

namespace {

std::mutex g_mutex;
std::map<uint32_t, std::vector<uint8_t>> g_values;  // (catégorie << 16 | réglage) -> octets (ordre de l'appelant)

uint32_t Key(uint32_t category, uint32_t setting) { return (category & 0xFFFF) << 16 | (setting & 0xFFFF); }

// Persistance. Sur console, les réglages de System Settings (langue, région, affichage, horloge, démarrage, contrôle parental...) sont des
// XConfig écrits en flash ; ici ExSetXConfigSetting et ExReadModifyWriteXConfigSettingUlong ne gardaient que la mémoire du processus
// (réglage perdu au lancement suivant, mesure du 2026-11-28 : langue 3/0x0009, RETAIL_FLAGS 3/0x000C pour Chaîne de Bienvenue,
// format de l'heure et effets sonores, niveaux de référence 3/0x0029, arrêt automatique 7/0x0002). Fichier
// <game_data_root>/xconfig.toml, table [xconfig], clé `<catégorie>_<réglage hexa>` (ex. `3_0009`), valeur = octets en hexa, dans l'ordre
// de l'invité. Seules les catégories 3 à 7 (utilisateur et console) sont gardées : les catégories 0 à 2 (statistiques, sécurisées : MAC,
// clés) ne le sont jamais. Une écriture qui ne change pas la valeur lue (valeur du runtime, fuseau de l'hôte, zéros) n'est pas gardée : les
// réglages par défaut restent ceux du programme, et un réglage jamais touché par l'utilisateur ne fige rien. Absent, illisible ou mal
// formé : ignoré. Avant chaque écriture le fichier est relu et fusionné (l'éditeur d'avatar est un autre processus sur le même dossier).
// Ancien format : `console_000C = <entier>` (7/0x000C seul), toujours lu.
bool Persistable(uint32_t category) { return category >= 3 && category <= 7; }

std::filesystem::path PersistPath() { return dash::xamrt::DataRoot() / "xconfig.toml"; }

std::string ToHex(const std::vector<uint8_t>& b) {
  std::string s;
  for (uint8_t c : b) s += fmt::format("{:02X}", c);
  return s;
}

bool FromHex(std::string_view s, std::vector<uint8_t>& out) {
  if (s.empty() || s.size() % 2 || s.size() > 2 * 512) return false;
  out.clear();
  for (size_t i = 0; i < s.size(); i += 2) {
    auto nib = [](char c) -> int { return c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10 : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    const int hi = nib(s[i]), lo = nib(s[i + 1]);
    if (hi < 0 || lo < 0) return false;
    out.push_back(uint8_t(hi << 4 | lo));
  }
  return true;
}

// Lit le fichier : clé interne -> octets. Vide si absent ou illisible.
std::map<uint32_t, std::vector<uint8_t>> ReadFile() {
  std::map<uint32_t, std::vector<uint8_t>> out;
  const auto path = PersistPath();
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec)) return out;
  try {
    auto tbl = toml::parse_file(path.string());
    if (auto* t = tbl["xconfig"].as_table()) {
      for (auto&& [k, v] : *t) {
        const std::string key(k.str());
        auto sv = v.value<std::string>();
        unsigned cat = 0, set = 0;
        std::vector<uint8_t> bytes;
        if (!sv || sscanf(key.c_str(), "%u_%x", &cat, &set) != 2 || !Persistable(cat) || set > 0xFFFF || !FromHex(*sv, bytes)) {
          RTLOG_WARN("[xconfig] {} : entrée « {} » ignorée", path.string(), key);
          continue;
        }
        out[Key(cat, set)] = bytes;
      }
    }
    if (auto v = tbl["console_000C"].value<int64_t>(); v && *v >= 0 && *v <= 0xFFFFFFFFll && !out.count(Key(7, 0x000C))) {
      const uint32_t val = static_cast<uint32_t>(*v);
      out[Key(7, 0x000C)] = {uint8_t(val >> 24), uint8_t(val >> 16), uint8_t(val >> 8), uint8_t(val)};
    }
  } catch (const std::exception& e) {
    RTLOG_WARN("[xconfig] {} illisible ou mal formé, ignoré : {}", path.string(), e.what());
    out.clear();
  }
  return out;
}

// Clés écrites par ce processus et à garder dans le fichier.
std::set<uint32_t> g_dirty;

// Effets de bord d'un réglage chargé ou écrit : langue et pays de l'utilisateur lus ailleurs dans le runtime par leurs variables.
void ApplySideEffects(uint32_t key, const std::vector<uint8_t>& v) {
  if (key == Key(3, 0x0009) && v.size() == 4) {
    const uint32_t lang = uint32_t(v[0]) << 24 | uint32_t(v[1]) << 16 | uint32_t(v[2]) << 8 | v[3];
    if (lang >= 1 && lang <= 12) RTCVAR_SET(user_language, lang);
  } else if (key == Key(3, 0x000E) && v.size() == 1) {
    RTCVAR_SET(user_country, uint32_t(v[0]));
  } else if (key == Key(3, 0x0013) && v.size() == 4) {
    // Mode choisi dans « Screen Resolution » (prise DVI/HDMI : largeur << 16 | hauteur) : forme de l'image de la fenêtre.
    const uint32_t w = uint32_t(v[0]) << 8 | v[1], h = uint32_t(v[2]) << 8 | v[3];
    const bool valid = w >= 640 && w <= 7680 && h >= 480 && h <= 4320;
    RTCVAR_SET(present_mode_size, valid ? int32_t(w << 16 | h) : 0);
  }
}

// À appeler avec g_mutex tenu, avant toute lecture/écriture du magasin.
void LoadPersistedLocked() {
  static bool loaded = false;
  if (loaded) return;
  loaded = true;
  const auto file = ReadFile();
  for (const auto& [key, bytes] : file) {
    g_values[key] = bytes;
    ApplySideEffects(key, bytes);
    RTLOG_INFO("[xconfig] {}/0x{:04X} = {} relu depuis {}", key >> 16, key & 0xFFFF, ToHex(bytes), PersistPath().string());
  }
}

// Écrit le fichier : contenu actuel fusionné avec les clés de g_dirty (valeur de g_values). Avec g_mutex tenu.
void PersistLocked() {
  auto merged = ReadFile();
  for (uint32_t key : g_dirty) {
    auto it = g_values.find(key);
    if (it != g_values.end()) merged[key] = it->second;
  }
  const auto path = PersistPath();
  std::string text = "# Réglages de console (XConfig) écrits par le Dashboard : System Settings. Clé <catégorie>_<réglage hexa>, valeur = octets hexa.\n"
                     "# Supprimer une ligne ou le fichier rend le réglage par défaut.\n"
                     "[xconfig]\n";
  for (const auto& [key, bytes] : merged) text += fmt::format("{}_{:04X} = \"{}\"\n", key >> 16, key & 0xFFFF, ToHex(bytes));
  if (!dash::WriteFileAtomic(path, text)) {
    RTLOG_WARN("[xconfig] écriture de {} impossible", path.string());
    return;
  }
  RTLOG_INFO("[xconfig] {} réglage(s) persisté(s) dans {}", merged.size(), path.string());
}

std::string_view Name4(const char (&name)[4]) { return {name, strnlen(name, 4)}; }

// Image chargée du Dashboard (module exécutable), en adresses invitées [lo, hi). Faux tant qu'elle n'est pas chargée.
bool DashboardImage(uint32_t& lo, uint32_t& hi) {
  runtime::system::KernelState* ks = runtime::system::kernel_state();
  if (!ks) return false;
  auto module = ks->GetExecutableModule();
  if (!module || !module->xex_module()) return false;
  const runtime::exec::XexModule* xex = module->xex_module();
  lo = xex->base_address();
  hi = lo + xex->image_size();
  return lo != 0 && hi > lo;
}

// Fuseau horaire rendu par les réglages 1 à 7 de la catégorie 3 : celui de l'hôte (host_timezone.h). Le runtime rend des zéros (UTC) :
// l'horloge du Guide affichait l'heure UTC (18:33 pour 19:33 à Paris, mesure du 2026-11-25). Les noms ne peuvent pas être ceux de
// l'hôte : au démarrage, le Dashboard 13604 cherche le fuseau courant dans sa table, par biais puis par nom, et à défaut écrit
// par-dessus son entrée par défaut (GMT, Londres : l'horloge retombait à l'heure UTC, mesure du 2026-11-25). D'où l'entrée de la
// table du Dashboard qui a les règles de l'hôte, table trouvée dans l'image chargée du Dashboard (timezone_table.h : 2.0.4532 à
// 2.0.17559, deux formats) ; sans table ou sans entrée de ces règles, des noms vides (le Dashboard ne vérifie pas un fuseau sans
// nom ; XAM n'utilise que les biais et les dates), de même pour le format de 17559 (voir plus bas). Le résultat n'est gardé
// qu'une fois l'image du Dashboard chargée.
dash::tz::Zone ConsoleZone(const uint8_t* base) {
  static std::mutex m;
  static std::optional<dash::tz::Zone> cached;
  static const dash::tz::Zone host = [] {
    const dash::tz::Zone h = dash::tz::HostZone();
    RTLOG_INFO("[xconfig] fuseau de l'hôte « {} » : biais {} min, heure d'été {} min, du {:02X}{:02X}{:02X}{:02X} au {:02X}{:02X}{:02X}{:02X}",
                h.source, h.bias, h.dlt_bias, h.dlt_date.month, h.dlt_date.week, h.dlt_date.day_of_week, h.dlt_date.hour,
                h.std_date.month, h.std_date.week, h.std_date.day_of_week, h.std_date.hour);
    return h;
  }();
  std::lock_guard lock(m);
  if (cached) return *cached;
  dash::tz::Zone z = host;
  std::memset(z.std_name, 0, 4);
  std::memset(z.dlt_name, 0, 4);
  uint32_t lo = 0, hi = 0;
  if (!DashboardImage(lo, hi)) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) RTLOG_INFO("[xconfig] fuseau lu avant le chargement du Dashboard : noms vides pour l'instant");
    return z;
  }
  const dash::tz::Table table = dash::tz::FindTable(base, lo, hi);
  if (!table.count) {
    RTLOG_INFO("[xconfig] aucune table des fuseaux dans l'image du Dashboard ({:08X}-{:08X}) : noms vides", lo, hi);
  } else {
    RTLOG_INFO("[xconfig] table des fuseaux du Dashboard : {:08X}, {} {}", table.address, table.count,
                dash::tz::FormatName(table.format));
    dash::tz::Zone entry;
    uint32_t index = 0;
    if (table.format == dash::tz::TableFormat::kInline244) {
      // 2.0.17559 (Metro) : noms vides, comme avant la recherche de la table. Avec les noms de l'entrée retenue, Metro plante
      // dès que la sélection passe sur Clock (Console Settings) : un de ses fils, lancé au démarrage (entrée 0x92392848), se
      // termine avec un X_KTHREAD entièrement à zéro et XThread::RundownAPCs lit une liste d'APC nulle (mesure du 2026-11-26 sous
      // gdb, `banc.py start --gdb` ; cause de la remise à zéro non trouvée, voir docs/REPRISE.md).
      RTLOG_INFO("[xconfig] fuseau de la console : noms vides pour ce format (plantage de Clock en 2.0.17559)");
    } else if (dash::tz::MatchZone(base, lo, hi, table, host, entry, index)) {
      RTLOG_INFO("[xconfig] fuseau de la console : entrée {} de la table du Dashboard ({}/{}), mêmes biais et dates", index,
                  Name4(entry.std_name), Name4(entry.dlt_name));
      entry.source = host.source;
      z = entry;
    } else {
      RTLOG_INFO("[xconfig] fuseau de la console : aucune entrée de la table du Dashboard n'a ces règles, noms vides");
    }
  }
  cached = z;
  return z;
}

// Réglage 1 à 7 de la catégorie 3 (4 octets, ordre de la console). Faux pour un autre réglage.
bool TimeZoneSetting(const uint8_t* base, uint32_t setting, uint8_t (&out)[4]) {
  const dash::tz::Zone zone = ConsoleZone(base);
  auto put32 = [&](int32_t v) {
    const uint32_t u = static_cast<uint32_t>(v);
    out[0] = uint8_t(u >> 24);
    out[1] = uint8_t(u >> 16);
    out[2] = uint8_t(u >> 8);
    out[3] = uint8_t(u);
  };
  auto put_date = [&](const dash::tz::Date& d) {
    out[0] = d.month;
    out[1] = d.week;
    out[2] = d.day_of_week;
    out[3] = d.hour;
  };
  switch (setting) {
    case 0x0001: put32(zone.bias); return true;                         // TIME_ZONE_BIAS
    case 0x0002: std::memcpy(out, zone.std_name, 4); return true;        // TIME_ZONE_STD_NAME
    case 0x0003: std::memcpy(out, zone.dlt_name, 4); return true;        // TIME_ZONE_DLT_NAME
    case 0x0004: put_date(zone.std_date); return true;                   // TIME_ZONE_STD_DATE
    case 0x0005: put_date(zone.dlt_date); return true;                   // TIME_ZONE_DLT_DATE
    case 0x0006: put32(zone.std_bias); return true;                      // TIME_ZONE_STD_BIAS
    case 0x0007: put32(zone.dlt_bias); return true;                      // TIME_ZONE_DLT_BIAS
    default: return false;
  }
}

// Valeur du runtime (ExGetXConfigSetting d'origine) d'un réglage que le magasin ne contient pas, sur `size` octets (16 au plus). Le tampon
// invité est pris sous le pointeur de pile de l'appelant (zone libre : la fonction du runtime est native et n'utilise pas la pile
// invitée) ; r3-r7 de l'appelant sont restaurés. Faux si le runtime ne connaît pas le réglage ou si sa taille n'est pas `size`.
bool ReadRuntimeBytes(PPCContext& ctx, uint8_t* base, uint32_t category, uint32_t setting, uint32_t size, std::vector<uint8_t>& out) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__ExGetXConfigSetting");
  if (!rt || size == 0 || size > 16) return false;
  const uint64_t r3 = ctx.r3.u64, r4 = ctx.r4.u64, r5 = ctx.r5.u64, r6 = ctx.r6.u64, r7 = ctx.r7.u64;
  const uint32_t scratch = (ctx.r1.u32 - 0x200) & ~0xFu;
  std::memset(base + scratch, 0, 32);
  ctx.r3.u64 = category;
  ctx.r4.u64 = setting;
  ctx.r5.u64 = scratch;
  ctx.r6.u64 = size;
  ctx.r7.u64 = scratch + 24;
  rt(ctx, base);
  const bool ok = ctx.r3.u32 == 0 && __builtin_bswap16(*reinterpret_cast<const uint16_t*>(base + scratch + 24)) == size;
  if (ok) out.assign(base + scratch, base + scratch + size);
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r7.u64 = r7;
  return ok;
}

bool ReadRuntimeUlong(PPCContext& ctx, uint8_t* base, uint32_t category, uint32_t setting, uint32_t& out) {
  std::vector<uint8_t> v;
  if (!ReadRuntimeBytes(ctx, base, category, setting, 4, v)) return false;
  out = uint32_t(v[0]) << 24 | uint32_t(v[1]) << 16 | uint32_t(v[2]) << 8 | v[3];
  return true;
}

// Console (7) / 0x000C, lu par dash.xex (sub_92170720) : bits 1 = capteur configuré, 2 = voix, 4 = visite du Dashboard ; un bit absent
// lance dash.firstuse.xex, qui le pose lui-même. Sans valeur rangée : console neuve (0), ou déjà configurée (7) avec DASH_FIRSTUSE=0.
// Zéros de la taille demandée (console neuve), sauf DASH_FIRSTUSE=0 pour le réglage ci-dessus.
std::vector<uint8_t> AbsentValue(uint32_t category, uint32_t setting, uint32_t size) {
  std::vector<uint8_t> v(size, 0);
  if (category == 7 && setting == 0x000C && size == 4 && dash::xamrt::FirstUseSkipped()) v[3] = 7;
  return v;
}

// Valeur que lirait ExGetXConfigSetting pour un réglage absent du magasin : fuseau de l'hôte, runtime, zéros de la taille demandée pour les
// réglages que le runtime ignore (catégories 3 et 7), sinon rien. Sert à ne pas garder une écriture qui ne change rien.
std::optional<std::vector<uint8_t>> DefaultValue(PPCContext& ctx, uint8_t* base, uint32_t category, uint32_t setting, uint32_t size) {
  if (uint8_t tz[4]; category == 3 && size == 4 && TimeZoneSetting(base, setting, tz)) return std::vector<uint8_t>(tz, tz + 4);
  if (std::vector<uint8_t> v; ReadRuntimeBytes(ctx, base, category, setting, size, v)) return v;
  if ((category == 3 || category == 7) && size <= 512) return AbsentValue(category, setting, size);  // comme ExGetXConfigSetting
  return std::nullopt;
}

// Range la valeur d'un réglage (g_mutex tenu) et, si elle change ce que lirait le Dashboard, la persiste.
void StoreLocked(PPCContext& ctx, uint8_t* base, uint32_t category, uint32_t setting, std::vector<uint8_t> bytes) {
  const uint32_t key = Key(category, setting);
  const auto cur = g_values.find(key);
  // Fuseau horaire (3/1..7, écrits ensemble par le Dashboard) : gardé en bloc dès qu'un des sept diffère de celui de l'hôte, sinon un
  // changement d'hôte mélangerait les valeurs choisies et celles de l'hôte.
  const bool tz = category == 3 && setting >= 1 && setting <= 7;
  auto tz_dirty = [] { for (uint32_t i = 1; i <= 7; ++i) if (g_dirty.count(Key(3, i))) return true; return false; };
  const bool changed = (cur != g_values.end() ? cur->second != bytes : DefaultValue(ctx, base, category, setting, uint32_t(bytes.size())) != bytes) ||
                       (tz && tz_dirty());
  g_values[key] = bytes;
  ApplySideEffects(key, bytes);
  if (!changed || !Persistable(category)) return;  // valeur par défaut réécrite telle quelle : rien à garder
  g_dirty.insert(key);
  if (tz) for (uint32_t i = 1; i <= 7; ++i) if (g_values.count(Key(3, i))) g_dirty.insert(Key(3, i));
  PersistLocked();
}

}  // namespace

// ExReadModifyWriteXConfigSettingUlong(catégorie, réglage, masque ET, valeur OU) : nouvelle = (ancienne & r5) | r6 (sémantique déduite).
// L'ancienne valeur est celle que lirait ExGetXConfigSetting : la valeur rangée, sinon celle du runtime, sinon 0. Partir de 0 quand le
// runtime connaît le réglage effaçait ses bits : mesure du 2026-11-25, Getting Started fait RMW(3, 0x000C = RETAIL_FLAGS, |0x08000000) ;
// la valeur du runtime (0x40, « console configurée ») était perdue, le hub lisait ensuite 0x08000000 et lançait l'OOBE au lancement
// suivant (Video Library) : déconnexion de tous les profils (sub_9231E518 -> sub_92320920) et écran « manette, appuyez sur A ».
RT_HOOK_RAW(__imp__ExReadModifyWriteXConfigSettingUlong) {
  const uint32_t category = ctx.r3.u32 & 0xFFFF, setting = ctx.r4.u32 & 0xFFFF, andMask = ctx.r5.u32, orMask = ctx.r6.u32;
  std::lock_guard lock(g_mutex);
  LoadPersistedLocked();
  const bool stored = g_values.count(Key(category, setting)) != 0;
  uint32_t old = 0;
  if (!stored && ReadRuntimeUlong(ctx, base, category, setting, old))
    RTLOG_INFO("[xconfig] RMW({}, 0x{:04X}) : valeur de départ du runtime 0x{:08X}", category, setting, old);
  if (auto it = g_values.find(Key(category, setting)); it != g_values.end() && it->second.size() == 4)
    old = uint32_t(it->second[0]) << 24 | uint32_t(it->second[1]) << 16 | uint32_t(it->second[2]) << 8 | it->second[3];
  const uint32_t val = (old & andMask) | orMask;
  RTLOG_INFO("[xconfig] RMW({}, 0x{:04X}) : 0x{:08X} -> 0x{:08X}", category, setting, old, val);
  StoreLocked(ctx, base, category, setting, {uint8_t(val >> 24), uint8_t(val >> 16), uint8_t(val >> 8), uint8_t(val)});
  ctx.r3.u64 = 0;
}

// Mode de fenêtre de l'hôte dans la ligne « Reference Levels » de Console Settings > Display (Dashboard : XConfig 3/0x0029, un champ de
// 2 bits par prise AV, décalage 2 x prise, prise 8 = 4 ; sub_9225CF38 écrit, sub_92265508 relit : champ 1 = « Expanded », 2 =
// « Intermediate », 0 ou 3 = « Standard »). Les libellés sont remplacés par Plein écran / Sans bordures / Fenêtré (consoles.xzp
// modifié, dash_flash_patch.cpp). Ce réglage n'est jamais rangé : il vient des cvars `fullscreen*` (F11 compris) et y retourne.
constexpr uint32_t kWindowModeSetting = 0x0029;
uint32_t WindowModeEncoded() {
  static constexpr uint32_t kLevel[3] = {3, 2, 1};  // fenêtré = Standard, sans bordures = Intermediate, plein écran = Expanded
  const uint32_t level = kLevel[runtime::RuntimeApp::WindowMode()];
  uint32_t v = 0;
  for (int shift = 0; shift < 16; shift += 2) v |= level << shift;
  return v;
}

// ExSetXConfigSetting(catégorie, réglage, tampon, taille)
RT_HOOK_RAW(__imp__ExSetXConfigSetting) {
  const uint32_t category = ctx.r3.u32 & 0xFFFF, setting = ctx.r4.u32 & 0xFFFF, buf = ctx.r5.u32, size = ctx.r6.u32 & 0xFFFF;
  if (!buf || !size) {
    ctx.r3.u64 = 0xC000000Du;  // STATUS_INVALID_PARAMETER
    return;
  }
  if (category == 3 && setting == kWindowModeSetting && size == 4) {
    const uint32_t now = WindowModeEncoded();
    const uint32_t v = uint32_t(base[buf]) << 24 | uint32_t(base[buf + 1]) << 16 | uint32_t(base[buf + 2]) << 8 | base[buf + 3];
    for (int shift = 0; shift < 16; shift += 2) {
      const uint32_t level = v >> shift & 3;
      if (level == (now >> shift & 3)) continue;
      const int mode = level == 1 ? 2 : (level == 2 ? 1 : 0);
      RTLOG_INFO("[xconfig] niveaux de référence {:08X} (champ {} = {}) -> mode de fenêtre {} (lr {:08X})", v, shift / 2, level, mode,
                  static_cast<uint32_t>(ctx.lr));
      runtime::RuntimeApp::SetWindowMode(mode);
      break;
    }
    ctx.r3.u64 = 0;
    return;
  }
  bool language_changed = false;
  {
    std::lock_guard lock(g_mutex);
    LoadPersistedLocked();
    std::vector<uint8_t> bytes(base + buf, base + buf + size);
    if (category == 3 && setting == 0x0009 && size == 4) {
      // Rien de rangé (installation neuve) : comparer à la langue par défaut que le Dashboard a lue au démarrage.
      const auto cur = g_values.find(Key(3, 0x0009));
      const auto old = cur != g_values.end() ? std::optional(cur->second) : DefaultValue(ctx, base, 3, 0x0009, 4);
      language_changed = old && *old != bytes;
    }
    StoreLocked(ctx, base, category, setting, std::move(bytes));
  }
  if (language_changed) {
    // Le Dashboard ne relit la langue qu'au démarrage (menu principal et Guide gardaient l'ancienne : Deck 19/12) ; sur console le
    // changement relance le Dashboard. Délai : fin du réglage en cours (valeur déjà rangée sur disque par StoreLocked).
    RTLOG_INFO("[xconfig] langue changée : relance du Dashboard pour l'appliquer");
    dash::launch::RestartDashboardLater("langue", 800);
  }
  std::string hex;
  for (uint32_t i = 0; i < size && i < 8; ++i) hex += fmt::format("{:02X}", base[buf + i]);
  RTLOG_INFO("[xconfig] ExSetXConfigSetting({}, 0x{:04X}, {} octets) = {}{} (lr {:08X})", category, setting, size, hex,
              size > 8 ? "..." : "", static_cast<uint32_t>(ctx.lr));
  ctx.r3.u64 = 0;
}

// ExGetXConfigSetting(catégorie, réglage, tampon, tailleTampon, &tailleRequise)
RT_HOOK_RAW(__imp__ExGetXConfigSetting) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__ExGetXConfigSetting");
  const uint32_t category = ctx.r3.u32 & 0xFFFF, setting = ctx.r4.u32 & 0xFFFF, buf = ctx.r5.u32, size = ctx.r6.u32 & 0xFFFF,
                 required = ctx.r7.u32;
  if (category == 3 && setting == kWindowModeSetting && buf && size >= 4) {
    const uint32_t v = WindowModeEncoded();
    for (int i = 0; i < 4; ++i) base[buf + i] = uint8_t(v >> (24 - 8 * i));
    if (required) *reinterpret_cast<uint16_t*>(base + required) = __builtin_bswap16(uint16_t(4));
    ctx.r3.u64 = 0;
    return;
  }
  {
    std::lock_guard lock(g_mutex);
    LoadPersistedLocked();
    auto it = g_values.find(Key(category, setting));
    if (it != g_values.end()) {
      if (required) *reinterpret_cast<uint16_t*>(base + required) = __builtin_bswap16(static_cast<uint16_t>(it->second.size()));
      if (!buf || size < it->second.size()) {
        ctx.r3.u64 = 0xC0000023u;  // STATUS_BUFFER_TOO_SMALL
        return;
      }
      std::memcpy(base + buf, it->second.data(), it->second.size());
      static std::map<uint32_t, int> read_logged;  // sous g_mutex
      if (read_logged[Key(category, setting)]++ < 3)
        RTLOG_INFO("[xconfig] ExGetXConfigSetting({}, 0x{:04X}) = {} (lr {:08X})", category, setting, ToHex(it->second),
                    static_cast<uint32_t>(ctx.lr));
      ctx.r3.u64 = 0;
      return;
    }
  }
  if (uint8_t tz[4]; category == 3 && TimeZoneSetting(base, setting, tz)) {
    if (required) *reinterpret_cast<uint16_t*>(base + required) = __builtin_bswap16(uint16_t(4));
    if (!buf || size < 4) {
      ctx.r3.u64 = 0xC0000023u;  // STATUS_BUFFER_TOO_SMALL
      return;
    }
    std::memcpy(base + buf, tz, 4);
    ctx.r3.u64 = 0;
    return;
  }
  // Réglages que le runtime ignore et que le Dashboard et XAM relisent en boucle : contrôle parental de l'utilisateur (3/0x000F,
  // PC_FLAGS, chaque seconde) et toute la catégorie console (7). Même réponse qu'après l'échec du runtime (zéros : aucun contrôle
  // parental, console neuve), mais sans son avertissement à chaque lecture (« Unimplemented XConfig ... »).
  if (((category == 3 && setting == 0x000F) || category == 7) && buf && size) {
    const auto v = AbsentValue(category, setting, size);
    std::memcpy(base + buf, v.data(), v.size());
    if (required) *reinterpret_cast<uint16_t*>(base + required) = __builtin_bswap16(static_cast<uint16_t>(size));
    static std::atomic<int> quiet_logged{0};
    if (quiet_logged.fetch_add(1) < 8)
      RTLOG_INFO("[xconfig] ExGetXConfigSetting({}, 0x{:04X}, {} octets) : réglage absent, {}", category, setting, size, ToHex(v));
    ctx.r3.u64 = 0;
    return;
  }
  rt(ctx, base);
  static std::atomic<int> logged{0};
  const uint32_t status = ctx.r3.u32;
  if (status != 0 && (category == 3 || category == 7) && buf && size) {
    std::memset(base + buf, 0, size);
    if (required) *reinterpret_cast<uint16_t*>(base + required) = __builtin_bswap16(static_cast<uint16_t>(size));
    if (logged.fetch_add(1) < 20)
      RTLOG_INFO("[xconfig] ExGetXConfigSetting({}, 0x{:04X}, {} octets) : réglage absent, zéros", category, setting, size);
    ctx.r3.u64 = 0;
  } else if (status != 0 && logged.fetch_add(1) < 20) {
    RTLOG_INFO("[xconfig] ExGetXConfigSetting({}, 0x{:04X}, {} octets) -> 0x{:08X}", category, setting, size, status);
  }
}

namespace dash::xconfig {
// Langue de la console (1 à 12, anglais par défaut) : XConfig 3/0x0009, relu du fichier au premier appel.
uint32_t Language() {
  {
    std::lock_guard lock(g_mutex);
    LoadPersistedLocked();
  }
  const uint32_t lang = RTCVAR_GET(user_language);
  return lang >= 1 && lang <= 12 ? lang : 1;
}

// Mode d'affichage choisi (largeur << 16 | hauteur, 0 : aucun) : XConfig 3/0x0013, relu du fichier au premier appel.
uint32_t ScreenSize() {
  {
    std::lock_guard lock(g_mutex);
    LoadPersistedLocked();
  }
  return uint32_t(RTCVAR_GET(present_mode_size));
}
}  // namespace dash::xconfig
