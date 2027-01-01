// dash - lancement des jeux depuis le Dashboard (phase P5).
//
// Registre : <game_data_root>/games.toml (modèle versionné : games.example.toml) : par TitleID, un nom et
// soit `native = "commande"` (+ `cwd`) soit `xenia = "chemin XEX/ISO"` (lancé par la commande Xenia :
// `[xenia] command`, option --dash_xenia ou variable DASH_XENIA).
//
// Ce que le Dashboard appelle (6770, relevé dans le code recompilé) :
//   XamLoaderLaunchTitle(chemin, indicateurs)  : chemin NULL = « lancer le disque » (bouton de disque
//       du Dashboard, avec des données de lancement posées par XamLoaderSetLaunchData), ou un chemin XEX ;
//       les jetons internes « XLNI_DET_MEDIA » / « XLNI_DASH_ARCADE » sont des chaînes, pas des chemins.
//   XamLoaderLaunchTitleEx(r3..r6)             : lancement avec données (relance du Dashboard, Arcade...).
//   XamLoaderGetMediaInfo, XamLoaderGetPriorTitleId : journalisés.
//
// Mécanisme (le plus robuste, sans partage de GPU/audio/fenêtre entre le Dashboard et le jeu) : le Dashboard
// ne reste pas en veille. Il lance un petit superviseur détaché (`/bin/sh`, nouvelle session) puis quitte :
//     cd <cwd> ; <commande du jeu> ; cd <répertoire initial> ; exec <le même exécutable + les mêmes arguments>
// Quand le jeu se termine (quel que soit son code de retour), le Dashboard est relancé à l'identique
// (variable DASH_RETURNED_FROM=<TitleID> dans son environnement, journalisée). LD_LIBRARY_PATH du Dashboard
// est retiré de l'environnement du jeu (il pointerait vers le runtime du Dashboard) sauf `keep_ld_library_path`.

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <csignal>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <fmt/format.h>
#include <toml++/toml.hpp>

#include <runtime/cvar.h>
#include <runtime/hook.h>
#include <runtime/input/input_system.h>
#include <runtime/logging.h>
#include <runtime/rt_app.h>
#include <runtime/runtime.h>
#include <runtime/ui/flags.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/thread_state.h>
#include <runtime/system/xthread.h>
#include "dash_title_swap.h"
#include <runtime/kernel/xam/module.h>
#include <runtime/types.h>

#include "dash_file.h"
#include "dash_game_options.h"
#include "dash_gpd.h"
#include "dash_launch.h"
#include "dash_parental.h"
#include "dash_session.h"
#include "dash_xam_hud_ui.h"
#include "dash_xam_runtime.h"
#include "dash_xam_redirect.h"

RTCVAR_DEFINE_STRING(dash_xenia, "", "Dash",
                      "Commande Xenia pour les jeux `xenia = \"...\"` de games.toml (défaut : [xenia] command, "
                      "variable DASH_XENIA, sinon xenia_canary)");
RTCVAR_DEFINE_STRING(dash_launch, "", "Dash",
                      "TitleID (hexadécimal) d'un jeu de games.toml à lancer tout de suite au démarrage (test)");
RTCVAR_DEFINE_INT32(dash_launch_delay, 5, "Dash", "Délai (s) avant le lancement demandé par --dash_launch");

RTCVAR_DEFINE_STRING(dash_library_toml, "", "Dash",
                      "games.auto.toml de la bibliothèque (défaut : $XENONDASH_LIBRARY_TOML, sinon "
                      "${XDG_DATA_HOME:-~/.local/share}/xenondash/library/games.auto.toml)");

RTCVAR_DEFINE_BOOL(dash_library_scan, false, "Dash",
                    "Crée le dossier de jeux et scanne la bibliothèque au démarrage (tools/game_library.py ; "
                    "toujours actif sous AppImage)");

// Plus aucune notion de « disque inséré » : la simulation de disque est supprimée (demande de l'utilisateur,
// 2026-11-21) — le lecteur ne réagira qu'à un véritable lecteur optique, à câbler plus tard sur \Device\CdRom0.
// Les lancements de jeux passent par LaunchGame (bibliothèque, tuiles) ; les demandes de lancement invitées
// (XamLoaderLaunchTitle*) n'aboutissent que si le chemin nomme un jeu connu (Resolve).

RTCVAR_DECLARE(std::string, game_data_root);

namespace dash::achievements {
void MarkPlayed(uint32_t title_id, uint64_t filetime);
}

namespace dash::launch {

namespace fs = std::filesystem;

namespace {

fs::path RegistryPath() { return dash::xamrt::DataRoot() / "games.toml"; }

uint32_t ParseHex(const std::string& s) { return uint32_t(std::strtoul(s.c_str(), nullptr, 16)); }

uint32_t TypeFromName(const std::string& s) {
  if (s == "game") return 0x00004000;  // jeu complet (disque), installé sur le disque dur
  if (s == "arcade") return 0x000D0000;
  if (s == "demo") return 0x00080000;
  if (s == "original" || s == "xbox") return 0x00005000;
  if (s == "xna") return 0x000E0000;
  return uint32_t(std::strtoul(s.c_str(), nullptr, 0));
}

std::string XeniaCommand(const toml::table& root) {
  std::string c = RTCVAR_GET(dash_xenia);
  if (c.empty()) {
    if (const char* e = std::getenv("DASH_XENIA")) c = e;
  }
  if (c.empty()) c = root["xenia"]["command"].value_or(std::string());
  if (c.empty()) c = "xenia_canary";
  return c;
}

// Quote une chaîne pour /bin/sh.
std::string Q(const std::string& s) {
  std::string o = "'";
  for (char c : s) {
    if (c == '\'') o += "'\\''";
    else o += c;
  }
  return o + "'";
}

}  // namespace

namespace {

// Chemin du registre automatique de la bibliothèque (tools/game_library.py scan) : --dash_library_toml, variable
// XENONDASH_LIBRARY_TOML, sinon ${XDG_DATA_HOME:-~/.local/share}/xenondash/library/games.auto.toml.
fs::path LibraryDir() {
  if (const char* e = std::getenv("XENONDASH_LIBRARY_DIR"); e && *e) return e;
  const char* x = std::getenv("XDG_DATA_HOME");
  fs::path base = (x && *x) ? fs::path(x) : fs::path(std::getenv("HOME") ? std::getenv("HOME") : ".") / ".local" / "share";
  return base / "xenondash" / "library";
}

fs::path AutoRegistryPath() {
  if (!RTCVAR_GET(dash_library_toml).empty()) return RTCVAR_GET(dash_library_toml);
  if (const char* e = std::getenv("XENONDASH_LIBRARY_TOML"); e && *e) return e;
  return LibraryDir() / "games.auto.toml";
}

// Ajoute les jeux d'un fichier de registre (les TitleID déjà présents l'emportent : games.toml manuel prioritaire).
void ParseRegistry(const fs::path& path, bool automatic, const std::string& xenia_default, std::vector<Game>& out) {
  toml::table root;
  try {
    root = toml::parse_file(path.string());
  } catch (const toml::parse_error& e) {
    if (fs::exists(path)) RTLOG_WARN("[dash] {} illisible : {}", path.string(), e.description());
    return;
  }
  std::string xenia_cmd = automatic ? xenia_default : XeniaCommand(root);
  auto* games = root["game"].as_table();
  if (!games) games = &root;  // tolère [45410813] au niveau racine
  for (auto&& [key, node] : *games) {
    auto* t = node.as_table();
    if (!t) continue;
    std::string k(key.str());
    if (k == "xenia" || k == "disc") continue;  // « disc » : clé retirée (simulation de disque supprimée) ; ignorée pour compat
    Game g;
    g.title_id = ParseHex(k);
    if (!g.title_id) continue;
    if (std::any_of(out.begin(), out.end(), [&](const Game& o) { return o.title_id == g.title_id; })) continue;
    g.name = (*t)["name"].value_or(k);
    g.cwd = (*t)["cwd"].value_or(std::string());
    g.keep_ld = (*t)["keep_ld_library_path"].value_or(false);
    if (auto n = (*t)["native"].value<std::string>()) {
      g.command = *n;
      g.kind = "native";
    } else if (!(*t)["recipe"].value_or(std::string()).empty()) {
      g.kind = "recipe";  // construit à la demande par tools/recipe_build.py (cache), puis lancé comme un jeu natif
    } else if (auto x = (*t)["xenia"].value<std::string>()) {
      g.command = xenia_cmd + " " + Q(*x);
      g.kind = "xenia";
    } else {
      RTLOG_WARN("[dash] {} : {} n'a ni `native`, `recipe` ni `xenia`", path.string(), k);
      continue;
    }
    g.recipe = (*t)["recipe"].value_or(std::string());
    g.icon = (*t)["icon"].value_or(std::string());
    g.spa = (*t)["spa"].value_or(std::string());
    g.from_library = automatic;
    if (auto ty = (*t)["type"].value<std::string>()) g.content_type = TypeFromName(*ty);
    else if (auto ti = (*t)["type"].value<int64_t>()) g.content_type = uint32_t(*ti);
    out.push_back(std::move(g));
  }
}

}  // namespace

// games.toml (manuel) puis games.auto.toml de la bibliothèque. Relus seulement si le fichier a changé (date, taille).
std::vector<Game> Games() {
  static std::mutex m;
  static std::vector<Game> cache;
  static std::string key;
  auto stamp = [](const fs::path& p) {
    std::error_code ec;
    auto t = fs::last_write_time(p, ec);
    auto sz = fs::file_size(p, ec);
    return p.string() + ":" + std::to_string(ec ? 0 : t.time_since_epoch().count()) + ":" + std::to_string(ec ? 0 : sz);
  };
  const fs::path manual = RegistryPath(), automatic = AutoRegistryPath();
  std::lock_guard lock(m);
  std::string k = stamp(manual) + "|" + stamp(automatic);
  if (k == key) return cache;
  key = k;
  cache.clear();
  std::string xenia_default = "xenia_canary";
  ParseRegistry(manual, false, xenia_default, cache);
  ParseRegistry(automatic, true, xenia_default, cache);
  return cache;
}

std::optional<Game> Find(uint32_t title_id) {
  for (auto& g : Games())
    if (g.title_id == title_id) return g;
  return std::nullopt;
}

// `library = true` à la racine de games.toml : les jeux apparaissent aussi comme contenu installé (voir docs/technique.md).
bool LibraryEnabled() {
  std::error_code ec;
  if (fs::exists(AutoRegistryPath(), ec)) return true;  // bibliothèque automatique : toujours listée
  try {
    return toml::parse_file(RegistryPath().string())["library"].value_or(false);
  } catch (...) {
    return false;
  }
}

// Titre à lancer pour un chemin de lancement du Dashboard : on cherche un TitleID (8 chiffres hexadécimaux) dans
// le chemin. Plus aucun repli « disque » : sans correspondance il n'y a rien à lancer (la simulation de disque est
// supprimée, demande utilisateur du 2026-11-21).
std::optional<Game> Resolve(const std::string& path) {
  for (size_t i = 0; i + 8 <= path.size(); i++) {
    bool hex = true;
    for (size_t j = 0; j < 8 && hex; j++) hex = std::isxdigit(static_cast<unsigned char>(path[i + j])) != 0;
    if (hex && (i == 0 || !std::isxdigit(static_cast<unsigned char>(path[i - 1]))) &&
        (i + 8 == path.size() || !std::isxdigit(static_cast<unsigned char>(path[i + 8])))) {
      if (auto g = Find(ParseHex(path.substr(i, 8)))) return g;
    }
  }
  return std::nullopt;
}

namespace {

std::atomic<bool> g_launching{false};

// Commande qui relance le Dashboard après un jeu. Sous AppImage, /proc/self/exe est dans un montage qui disparaît dès que le
// Dashboard quitte : on relance l'AppImage ($APPIMAGE), dont AppRun redonne ses propres options (celles de l'utilisateur
// ne sont pas rejouées).
std::string RelaunchCommand(const std::string& exe, const std::vector<std::string>& args) {
  if (const char* ai = std::getenv("APPIMAGE"); ai && *ai && fs::exists(ai)) return "exec " + Q(ai);
  std::string relaunch = "exec " + Q(exe);
  for (size_t i = 1; i < args.size(); i++) {
    // --dash_launch(=...) / --dash_launch_delay : lancement de test, à ne pas rejouer au retour (boucle sans fin).
    if (args[i].rfind("--dash_launch", 0) == 0) {
      if (args[i].find('=') == std::string::npos && i + 1 < args.size()) i++;
      continue;
    }
    relaunch += " " + Q(args[i]);
  }
  return relaunch;
}

std::string SelfExe() {
  char buf[4096];
  ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
  return n > 0 ? std::string(buf, size_t(n)) : std::string();
}

std::vector<std::string> SelfArgs() {
  std::vector<std::string> a;
  std::ifstream f("/proc/self/cmdline", std::ios::binary);
  std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  size_t p = 0;
  while (p < s.size()) {
    size_t e = s.find('\0', p);
    if (e == std::string::npos) e = s.size();
    a.push_back(s.substr(p, e - p));
    p = e + 1;
  }
  return a;
}

}  // namespace

// Met à jour la date « dernier joué » du jeu dans FFFE07D1.gpd des profils (entrée espace 4 « titres » : FILETIME
// au décalage 0x20) ; le jeu doit déjà y figurer (les entrées ne sont pas créées : taille fixe du fichier).
void TouchLastPlayed(uint32_t title_id) {
  std::error_code ec;
  auto profiles = dash::xamrt::DataRoot() / "profiles";
  if (!fs::is_directory(profiles, ec)) return;
  uint64_t ft = (uint64_t(std::time(nullptr)) + 11644473600ull) * 10000000ull;
  for (auto& d : fs::directory_iterator(profiles, ec)) {
    auto path = d.path() / "FFFE07D1.gpd";
    gpd::File f;
    if (!d.is_directory()) continue;
    if (!fs::exists(path, ec) || !f.Load(path)) {  // profil neuf : pas de GPD du Dashboard
      achievements::MarkPlayed(title_id, ft);
      continue;
    }
    auto loc = f.Locate(gpd::kTitle, title_id);
    if (!loc || loc->second < 0x28) {
      // Jeu jamais joué (absent du GPD du Dashboard) : date gardée à part, lue par la liste des jeux joués.
      achievements::MarkPlayed(title_id, ft);
      RTLOG_INFO("[dash] {:08X} absent de {} : dernier lancement noté dans library_played.txt", title_id, path.string());
      continue;
    }
    auto& b = f.Bytes();
    for (int i = 0; i < 8; i++) b[loc->first + 32 + i] = uint8_t(ft >> (56 - 8 * i));
    if (WriteFileAtomic(path, b.data(), b.size()))
      RTLOG_INFO("[dash] {:08X} : dernier lancement mis à jour dans {}", title_id, path.string());
    else
      RTLOG_WARN("[dash] {:08X} : dernier lancement non enregistré, écriture de {} impossible", title_id, path.string());
  }
}

// ---- Bibliothèque de jeux : init + scan au démarrage (tools/game_library.py) ------------------------------------------
// Le dossier de jeux est créé au premier lancement (`init`), puis `scan` met à jour games.auto.toml (cache incrémental : une
// fraction de seconde si rien n'a changé). Au démarrage on attend au plus quelques secondes ; au-delà le scan est repris du début en
// arrière-plan, sans limite, et le registre est relu à sa fin (Games() surveille la date du fichier). F6 relance un scan
// (dash_app_base.cpp).
namespace {

std::string JsonFieldFwd(const std::string& j, const std::string& key);
std::string ToolsRootStr();

std::mutex g_lib_mutex;
struct {  // dernier scan
  bool scanning = false;
  int count = 0;  // jeux venant de games.auto.toml
  std::string message, games_dir;
} g_lib;

// Exécute une commande sans shell ; arrête-la après timeout_s secondes (0 = pas de limite). Renvoie vrai si elle a fini
// avant le délai, code de retour dans *rc, sortie standard (tronquée) dans *out.
bool RunWithTimeout(const std::vector<std::string>& argv, int timeout_s, int* rc, std::string* out = nullptr) {
  int fds[2];
  if (pipe(fds) != 0) return false;
  pid_t pid = fork();
  if (pid < 0) return false;
  if (pid == 0) {
    setsid();
    dup2(fds[1], 1);
    int devnull = open("/dev/null", O_WRONLY);
    dup2(devnull, 2);
    close(fds[0]);
    close(fds[1]);
    std::vector<char*> a;
    for (auto& s : argv) a.push_back(const_cast<char*>(s.c_str()));
    a.push_back(nullptr);
    execvp(a[0], a.data());
    _exit(127);
  }
  close(fds[1]);
  fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
  auto t0 = std::chrono::steady_clock::now();
  std::string buf;
  int st = 0;
  bool done = false;
  for (;;) {
    char tmp[4096];
    ssize_t n;
    while ((n = read(fds[0], tmp, sizeof(tmp))) > 0) buf.append(tmp, size_t(n));
    pid_t r = waitpid(pid, &st, WNOHANG);
    if (r == pid) {
      done = true;
      while ((n = read(fds[0], tmp, sizeof(tmp))) > 0) buf.append(tmp, size_t(n));
      break;
    }
    if (timeout_s > 0 && std::chrono::steady_clock::now() - t0 > std::chrono::seconds(timeout_s)) {
      kill(-pid, SIGKILL);
      waitpid(pid, &st, 0);
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  close(fds[0]);
  if (rc) *rc = done && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  if (out) *out = buf;
  return done;
}

int CountLibraryGames() {
  int n = 0;
  for (auto& g : Games())
    if (g.from_library) n++;
  return n;
}

void ScanWorker(int timeout_s, bool init_first) {
  const std::string tool = (fs::path(ToolsRootStr()) / "tools" / "game_library.py").string();
  const std::string out_dir = AutoRegistryPath().parent_path().string();
  int rc = 0;
  std::string out;
  if (init_first) {
    RunWithTimeout({"python3", "-I", tool, "init", "--json"}, 10, &rc, &out);
    std::string dir = JsonFieldFwd(out, "games_dir");
    if (!dir.empty()) {
      std::lock_guard lock(g_lib_mutex);
      g_lib.games_dir = dir;
    }
  }
  // --content : les DLC du dossier de jeux sont copiés sur le disque dur de la console, où XAM les énumère pour leur jeu.
  const std::string content = (dash::xamrt::DataRoot() / "Content").string();
  bool done = RunWithTimeout({"python3", "-I", tool, "scan", "--out", out_dir, "--content", content}, timeout_s, &rc, &out);
  std::istringstream report(out);
  for (std::string line; std::getline(report, line);)
    if (line.starts_with("  DLC ")) RTLOG_INFO("[dash] bibliothèque : {}", line.substr(2));
  std::lock_guard lock(g_lib_mutex);
  g_lib.scanning = false;
  g_lib.count = CountLibraryGames();
  g_lib.message = !done ? "délai dépassé" : rc != 0 ? "échec du scan (code " + std::to_string(rc) + ")" : "terminé";
  RTLOG_INFO("[dash] bibliothèque : scan {} ({} jeux, dossier {})", g_lib.message, g_lib.count, g_lib.games_dir);
}

}  // namespace

void RescanLibrary(bool wait, int timeout_s) {
  {
    std::lock_guard lock(g_lib_mutex);
    if (g_lib.scanning) return;
    g_lib.scanning = true;
    g_lib.message = "scan en cours";
  }
  if (!fs::exists(fs::path(ToolsRootStr()) / "tools" / "game_library.py")) {
    std::lock_guard lock(g_lib_mutex);
    g_lib.scanning = false;
    g_lib.message = "game_library.py introuvable (XENONDASH_ROOT)";
    RTLOG_WARN("[dash] bibliothèque : {}", g_lib.message);
    return;
  }
  const bool first = g_lib.games_dir.empty();
  if (wait) {
    // Démarrage : délai court ; au-delà, un nouveau scan sans limite prend la suite en arrière-plan.
    std::thread([first, timeout_s] {
      ScanWorker(timeout_s, first);
    }).join();
    {
      std::lock_guard lock(g_lib_mutex);
      if (g_lib.message == "délai dépassé") {
        g_lib.scanning = true;
        std::thread([] { ScanWorker(0, false); }).detach();
      }
    }
  } else {
    std::thread([first] { ScanWorker(0, first); }).detach();
  }
}

// ---- Jeux à recette : construction à la demande (docs/jeux.md) ----------------------------------------------------
// `recipe = "<source>"` dans games.toml : au premier lancement, tools/recipe_build.py identifie le XEX, le recompile en natif
// (cache ~/.local/share/xenondash/games/<TitleID>/<clé>/) puis le Dashboard lance le binaire du cache comme un jeu natif.
// Le Dashboard reste vivant pendant la construction (écran de progression ImGui, journal, notify-send s'il existe) ;
// la construction est un processus détaché (elle survit à une fermeture du Dashboard) ; à sa fin le jeu est lancé.
namespace {

std::mutex g_build_mutex;
BuildStatus g_build;

std::string ToolsRoot() {
  if (const char* e = std::getenv("XENONDASH_ROOT")) return e;
#ifdef XENONDASH_ROOT_DIR
  return XENONDASH_ROOT_DIR;
#else
  return ".";
#endif
}

std::string ToolsRootStr() { return ToolsRoot(); }

std::string RecipeTool() { return (fs::path(ToolsRoot()) / "tools" / "recipe_build.py").string(); }

// Champ d'un JSON plat produit par recipe_build.py (chaîne, nombre ou booléen) ; vide s'il est absent.
std::string JsonField(const std::string& j, const std::string& key) {
  auto p = j.find("\"" + key + "\"");
  if (p == std::string::npos) return {};
  p = j.find(':', p);
  if (p == std::string::npos) return {};
  p++;
  while (p < j.size() && (j[p] == ' ' || j[p] == '\n')) p++;
  if (p < j.size() && j[p] == '"') {
    std::string v;
    for (p++; p < j.size() && j[p] != '"'; p++) {
      if (j[p] == '\\' && p + 1 < j.size()) {
        p++;
        if (j[p] == 'u' && p + 4 < j.size()) {  // \uXXXX (json.dumps de Python) -> UTF-8, paires de substitution comprises
          auto hex4 = [&](size_t at) { return static_cast<uint32_t>(std::strtoul(j.substr(at, 4).c_str(), nullptr, 16)); };
          uint32_t cp = hex4(p + 1);
          p += 4;
          if (cp >= 0xD800 && cp < 0xDC00 && p + 6 < j.size() && j[p + 1] == '\\' && j[p + 2] == 'u') {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (hex4(p + 3) - 0xDC00);
            p += 6;
          }
          if (cp < 0x80) v += static_cast<char>(cp);
          else if (cp < 0x800) { v += static_cast<char>(0xC0 | (cp >> 6)); v += static_cast<char>(0x80 | (cp & 0x3F)); }
          else if (cp < 0x10000) {
            v += static_cast<char>(0xE0 | (cp >> 12)); v += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            v += static_cast<char>(0x80 | (cp & 0x3F));
          } else {
            v += static_cast<char>(0xF0 | (cp >> 18)); v += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            v += static_cast<char>(0x80 | ((cp >> 6) & 0x3F)); v += static_cast<char>(0x80 | (cp & 0x3F));
          }
          continue;
        }
        v += j[p] == 'n' ? '\n' : j[p];
      } else {
        v += j[p];
      }
    }
    return v;
  }
  size_t e = p;
  while (e < j.size() && j[e] != ',' && j[e] != '}' && j[e] != '\n') e++;
  return j.substr(p, e - p);
}

std::string JsonFieldFwd(const std::string& j, const std::string& key) { return JsonField(j, key); }

void Notify(const std::string& title, const std::string& body) {
  RTLOG_INFO("[dash] {} : {}", title, body);
  // notify-send s'il existe (sans shell : arguments séparés) ; échec silencieux
  if (pid_t p = fork(); p == 0) {
    int devnull = open("/dev/null", O_WRONLY);
    dup2(devnull, 1);
    dup2(devnull, 2);
    execlp("notify-send", "notify-send", "-a", "XenonDash", title.c_str(), body.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  } else if (p > 0) {
    std::thread([p] { int st; waitpid(p, &st, 0); }).detach();
  }
}

// Pendant une construction (ou après un refus) le hub Kinect reste noir : il a pris l'appel de lancement pour un lancement réel (il
// n'attend pas de retour). Le Dashboard est donc relancé tout de suite ; l'état est passé à la nouvelle instance par
// <données>/current_build.json (construction en cours : pid, cache ; ou message d'échec à afficher une fois).
fs::path BuildStatePath() { return AutoRegistryPath().parent_path().parent_path() / "current_build.json"; }

std::string JsonEsc(const std::string& s) {
  std::string o;
  for (char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else o += c;
  }
  return o;
}

void SaveBuildState(const std::string& state, const Game& g, long pid, const std::string& cache, const std::string& text,
                    const std::string& log_path, const std::string& kind = "") {
  std::error_code ec;
  fs::create_directories(BuildStatePath().parent_path(), ec);
  std::ofstream f(BuildStatePath(), std::ios::trunc);
  f << "{\"state\": \"" << state << "\", \"title_id\": \"" << fmt::format("{:08X}", g.title_id) << "\", \"name\": \""
    << JsonEsc(g.name) << "\", \"recipe\": \"" << JsonEsc(g.recipe) << "\", \"cache\": \"" << JsonEsc(cache)
    << "\", \"pid\": " << pid << ", \"error\": \"" << JsonEsc(text) << "\", \"log\": \"" << JsonEsc(log_path) << "\", \"kind\": \"" << JsonEsc(kind) << "\"}\n";
}

// Le titre lancé, ou le Dashboard relancé, est un autre processus, au XAM vierge : les comptes connectés lui passent par le fichier de session
// (dash_session.h). Un fichier déjà présent vient d'être écrit par l'appelant (éditeur d'avatar, avec ses données de
// lancement) : conservé.
void HandOverSignIn() {
  std::error_code ec;
  if (fs::exists(dash::session::Path(), ec)) return;
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts) return;  // lancement hors thread invité (--dash_launch) : personne à transmettre
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
  dash::session::Session s;
  s.xuid = dash::session::SignedInXuids(ctx, RT_KERNEL_STATE()->memory()->virtual_membase());
  if (s.Any()) dash::session::Write(s);
}

// Relance le Dashboard à l'identique (superviseur détaché puis sortie), sans jeu, comptes connectés gardés.
void RestartDashboard(const char* why) {
  HandOverSignIn();
  std::string exe = SelfExe();
  auto args = SelfArgs();
  if (exe.empty() || args.empty()) return;
  std::string cwd0 = fs::current_path().string();
  std::string script = "sleep 1; cd " + Q(cwd0) + "; DASH_RETURNED_FROM=" + why + "; export DASH_RETURNED_FROM; " +
                       RelaunchCommand(exe, args);
  RTLOG_INFO("[dash] relance du Dashboard ({})", why);
  runtime::FlushLogging();
  if (fork() == 0) {
    setsid();
    long maxfd = sysconf(_SC_OPEN_MAX);
    for (int fd = 3; fd < (maxfd > 4096 ? 4096 : maxfd); fd++) close(fd);
    execl("/bin/sh", "sh", "-c", script.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  runtime::FlushLogging();
  std::_Exit(0);
}

thread_local bool tl_hub_call = false;  // vrai pendant un appel de lancement venu du hub (écran noir ensuite)

int g_fail_seq = 0;  // sous g_build_mutex : deux refus de suite donnent deux boîtes
int g_ready_seq = 0;  // sous g_build_mutex

// Refus ou échec : message à l'écran (fenêtre de progression, Échap la ferme), le Dashboard reste utilisable (les fonctions de
// lancement renvoient une erreur au Dashboard).
// kind (unsupported, unusable, toolchain, timeout, build) choisit la phrase traduite de la boîte (dash_i18n) ; msg (cause technique,
// en français) va au journal ; pour toolchain, la liste des outils absents.
void FailBuild(const Game& g, const std::string& kind, const std::string& msg, const std::string& log_path,
               bool restart = true) {
  RTLOG_WARN("[dash] {} : échec ({}) : {}", g.name, kind, msg);
  if (restart) {  // le hub est resté noir : seule la nouvelle instance affiche le message (sinon deux boîtes)
    SaveBuildState("failed", g, 0, "", msg, log_path, kind);
    RestartDashboard("build_failed");
  }
  {
    std::lock_guard<std::mutex> lock(g_build_mutex);
    g_build = BuildStatus{};
    g_build.failed = true;
    g_build.title_id = g.title_id;
    g_build.name = g.name;
    g_build.error = msg;
    g_build.kind = kind;
    g_build.log_path = log_path;
    g_build.fail_seq = ++g_fail_seq;
  }
  std::error_code ec;
  fs::remove(BuildStatePath(), ec);
}

// Outils de compilation de l'hôte absents (clang, cmake, ninja) : noms des paquets à installer.
std::string MissingToolchain() {
  auto have = [](const char* exe) {
    const char* path = std::getenv("PATH");
    std::string p = path ? path : "/usr/bin";
    size_t i = 0;
    while (i <= p.size()) {
      size_t e = p.find(':', i);
      if (e == std::string::npos) e = p.size();
      fs::path c = fs::path(p.substr(i, e - i)) / exe;
      if (access(c.c_str(), X_OK) == 0) return true;
      i = e + 1;
    }
    return false;
  };
  std::string missing;
  for (const char* t : {"clang", "cmake", "ninja"})
    if (!have(t)) missing += std::string(missing.empty() ? "" : ", ") + t;
  if (missing.empty()) return {};
  RTLOG_WARN("[dash] outils de compilation manquants : {}. Installer : Arch : pacman -S clang cmake ninja | Debian/Ubuntu : "
              "apt install clang cmake ninja-build | Fedora : dnf install clang cmake ninja-build.", missing);
  return missing;
}

// Construction toujours en cours ? Un PID relu dans current_build.json peut avoir été réattribué (machine redémarrée) : sans la ligne de
// commande de recipe_build.py, ce n'est pas la nôtre, et il ne faut ni la suivre ni l'arrêter.
bool BuildAlive(long pid) {
  if (kill(pid_t(pid), 0) != 0) return false;
  std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary);
  const std::string cmdline{std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
  return cmdline.find("recipe_build.py") != std::string::npos;
}

// Suit la construction (processus enfant de ce Dashboard, ou orphelin repris après une relance) jusqu'à sa fin.
void BuildMonitor(Game g, long pid, std::string cache, bool restart_on_fail) {
  const fs::path progress = fs::path(cache) / "progress.json";
  auto last_log = std::chrono::steady_clock::now() - std::chrono::seconds(10);
  // Délai maximal : une construction bloquée ne doit pas garder la boîte de progression indéfiniment (XD_BUILD_TIMEOUT_S, défaut 4 h).
  const auto t_start = std::chrono::steady_clock::now();
  long max_s = 4 * 3600;
  if (const char* e = std::getenv("XD_BUILD_TIMEOUT_S")) {
    long v = std::atol(e);
    if (v > 0) max_s = v;
  }
  bool timed_out = false;
  for (;;) {
    int st = 0;
    pid_t r = waitpid(pid_t(pid), &st, WNOHANG);  // enfant : le récolte ; sinon -1
    const bool alive = r == 0 || (r < 0 && BuildAlive(pid));
    std::string j;
    {
      std::ifstream f(progress);
      j.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    {
      std::lock_guard<std::mutex> lock(g_build_mutex);
      g_build.stage = JsonField(j, "stage");
      g_build.message = JsonField(j, "message");
      g_build.percent = std::atof(JsonField(j, "percent").c_str());
      g_build.elapsed = std::atof(JsonField(j, "elapsed_s").c_str());
      g_build.index = std::atoi(JsonField(j, "index").c_str());
      g_build.total = std::atoi(JsonField(j, "total").c_str());
    }
    auto now = std::chrono::steady_clock::now();
    if (now - last_log >= std::chrono::seconds(5)) {
      last_log = now;
      RTLOG_INFO("[dash] construction de {} : {:.0f} %  [{}] {}  ({:.0f} s)", g.name, g_build.percent, g_build.stage,
                  g_build.message, g_build.elapsed);
    }
    if (!alive) break;
    if (now - t_start >= std::chrono::seconds(max_s)) {
      timed_out = true;
      RTLOG_ERROR("[dash] construction de {} : délai de {} s dépassé, arrêt du processus {}", g.name, max_s, pid);
      killpg(pid_t(pid), SIGTERM);  // la construction est chef de session (setsid)
      kill(pid_t(pid), SIGTERM);
      for (int i = 0; i < 10; i++) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (waitpid(pid_t(pid), &st, WNOHANG) != 0 && kill(pid_t(pid), 0) != 0) break;
      }
      killpg(pid_t(pid), SIGKILL);
      kill(pid_t(pid), SIGKILL);
      waitpid(pid_t(pid), &st, WNOHANG);
      break;
    }
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
  std::string j;
  {
    std::ifstream f(progress);
    j.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  std::string err = JsonField(j, "error");
  if (timed_out) err = "la construction a dépassé le délai maximal (" + std::to_string(max_s / 60) + " min) et a été arrêtée";
  const bool ok = !timed_out && JsonField(j, "done") == "true" && err.empty();
  if (!ok) {
    if (err.empty()) err = "la construction s'est arrêtée avant la fin ; voir le journal";
    // refus du mode générique (étape scaffold, tools/recipe_build.py) : jeu non pris en charge, pas une panne
    const std::string kind = timed_out ? "timeout"
                             : err.find("non rendable nativement") != std::string::npos ? "unsupported" : "build";
    FailBuild(g, kind, err, cache + "/build.log", restart_on_fail);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(g_build_mutex);
    g_build.active = false;
    g_build.percent = 100.0;
    g_build.ready_seq = ++g_ready_seq;
  }
  std::error_code ec;
  fs::remove(BuildStatePath(), ec);
  // Pas de lancement automatique (il coupait l'utilisateur) : notification Xbox (dash_xam_hud_ui.cpp) et du bureau.
  Notify(g.name + " est prêt", "sélectionnez le jeu pour le lancer");
}

// Prépare un jeu à recette : renvoie vrai si son binaire est prêt (g.command/g.cwd remplis), faux si une construction a
// été lancée (ou refusée/échouée : message à l'écran, le Dashboard continue).
UpdateInfo ReadUpdate(const std::string& info) {
  UpdateInfo u;
  u.rev = JsonField(info, "update_rev");
  u.changes_fr = JsonField(info, "changes_fr");
  u.changes_en = JsonField(info, "changes_en");
  u.has_limit = JsonField(info, "previous_limit") == "true";
  return u;
}

// Boîte à poser alors que le lancement vient du hub (tl_hub_call) : le Dashboard y attend un lancement réel et resterait noir ;
// il est relancé, et la nouvelle instance reprend (Init, DASH_GAME_MENU).
void ResumeInNewDashboard(const Game& g, const char* what) {
  const std::string value = fmt::format("{:08X}{}", g.title_id, what);
  setenv("DASH_GAME_MENU", value.c_str(), 1);
  RestartDashboard("game_menu");
}

// Contrôle parental de la console : vrai si le lancement continue. Sinon XAM demande le code, et le bon code relance `g`, dont la
// commande est remplie (LaunchGame ne repasse pas par ici).
bool AllowedByConsole(const Game& g, const std::string& ratings) {
  if (ratings.empty() || !dash::hudui::Available()) return true;
  if (runtime::exec::ThreadState::Get() && !dash::parental::Restricted(g.title_id, ratings)) return true;
  if (tl_hub_call) ResumeInNewDashboard(g, ":launch");
  dash::hudui::RunGuest([g, ratings] {
    if (!dash::parental::Restricted(g.title_id, ratings) || dash::parental::AskPassCode(g.title_id)) LaunchGame(g);
  });
  return false;
}

bool PrepareRecipeGame(Game& g, const LaunchChoice& choice) {
  {
    std::unique_lock<std::mutex> lock(g_build_mutex);
    if (g_build.active) {
      // Jeu resélectionné pendant une construction (celui-ci ou un autre) : boîte d'état à jour, comme le suivi d'un téléchargement.
      RTLOG_INFO("[dash] une construction est déjà en cours ({}) : boîte d'état", g_build.name);
      g_build.status_seq++;
      lock.unlock();
      if (tl_hub_call) RestartDashboard("build_status");  // la nouvelle instance reprend le suivi et ouvre la boîte d'état
      return false;
    }
  }
  int rc = 0;
  const std::string tool = RecipeTool();
  std::string info;
  RunWithTimeout({"python3", "-I", tool, "launch-info", g.recipe}, 120, &rc, &info);
  const std::string supported = JsonField(info, "supported");
  if (rc != 0 || info.empty() || supported == "false") {
    std::string reason = JsonField(info, "reason");
    const std::string kind = supported == "false" ? "unsupported" : "unusable";
    if (reason.empty()) reason = "source ou recette inutilisable (" + g.recipe + ")";
    FailBuild(g, kind, reason, "", tl_hub_call);
    return false;
  }
  const std::string cache = JsonField(info, "cache");
  if (JsonField(info, "built") == "true") {
    g.command = JsonField(info, "native");
    g.cwd = JsonField(info, "cwd");
    g.kind = "native";
    RTLOG_INFO("[dash] {} : binaire du cache {}", g.name, g.cwd);
    return AllowedByConsole(g, JsonField(info, "ratings"));
  }
  // Mise à jour du Dashboard : la version déjà construite reste jouable, le joueur choisit (sans boîte possible : recompilation).
  if (const std::string previous = JsonField(info, "previous_cwd"); !previous.empty() && !choice.rebuild) {
    const UpdateInfo update = ReadUpdate(info);
    if (choice.play_previous || dash::options::DeclinedUpdate(g.title_id) == update.rev) {
      g.command = JsonField(info, "native");
      g.cwd = previous;
      g.kind = "native";
      RTLOG_INFO("[dash] {} : version précédente conservée {}", g.name, g.cwd);
      return AllowedByConsole(g, JsonField(info, "ratings"));
    }
    if (dash::options::BoxesAvailable()) {
      if (tl_hub_call) ResumeInNewDashboard(g, "");
      else dash::options::AskUpdate(g, update);
      return false;
    }
  }
  if (std::string miss = MissingToolchain(); !miss.empty()) {
    FailBuild(g, "toolchain", miss, "", tl_hub_call);
    return false;
  }
  RTLOG_INFO("[dash] {} : pas de binaire en cache, construction (recette) : {}", g.name, cache);
  std::error_code ec;
  fs::create_directories(cache, ec);
  const std::string log_path = cache + "/build.log";
  // Journal en ajout (l'échec précédent reste lisible), une ligne de séparation par session ; au-delà de 8 Mo, l'ancien
  // journal passe en build.log.old.
  {
    std::error_code ec2;
    if (fs::exists(log_path, ec2) && fs::file_size(log_path, ec2) > (8u << 20)) fs::rename(log_path, log_path + ".old", ec2);
    std::ofstream sep(log_path, std::ios::app);
    char ts[32] = "";
    std::time_t t = std::time(nullptr);
    std::strftime(ts, sizeof ts, "%F %T", std::localtime(&t));
    sep << "\n===== nouvelle session de construction " << g.name << " : " << ts << " =====\n";
  }
  // progress.json de l'essai précédent : sinon le moniteur le lit avant que la construction le réécrive (Deck 11/12 :
  // « [scaffold] echec (13 s) » 15 ms après le départ)
  fs::remove(fs::path(cache) / "progress.json", ec);
  pid_t pid = fork();
  if (pid < 0) {
    FailBuild(g, "build", std::string("fork : ") + std::strerror(errno), log_path, tl_hub_call);
    return false;
  }
  if (pid == 0) {
    setsid();
    int fd = open(log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    int devnull = open("/dev/null", O_RDONLY);
    dup2(devnull, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    long maxfd = sysconf(_SC_OPEN_MAX);
    for (int f = 3; f < (maxfd > 4096 ? 4096 : maxfd); f++) close(f);
    execlp("python3", "python3", "-I", tool.c_str(), "build", g.recipe.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  {
    std::lock_guard<std::mutex> lock(g_build_mutex);
    g_build = BuildStatus{};
    g_build.active = true;
    g_build.title_id = g.title_id;
    g_build.name = g.name;
    g_build.log_path = log_path;
    g_build.message = "démarrage";
    g_build.stage = "identify";
  }
  RTLOG_INFO("[dash] construction de {} lancée (pid {})", g.name, pid);
  SaveBuildState("running", g, pid, cache, "", log_path);
  if (tl_hub_call) {
    // Le hub est noir : nouvelle instance du Dashboard, qui reprend le suivi de la construction (ResumeBuild).
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    RestartDashboard("build_started");
  }
  std::thread(BuildMonitor, g, long(pid), cache, false).detach();
  return false;
}

}  // namespace

void RestartDashboardLater(const char* why, int delay_ms) {
  HandOverSignIn();  // ici : le fil de la relance n'est pas un fil invité
  std::thread([why, delay_ms] {
    std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
    RestartDashboard(why);
  }).detach();
}

// X tenu sur une manette au moment du lancement.
bool OptionsButtonHeld() {
  auto* rt = runtime::Runtime::instance();
  auto* is = rt ? static_cast<runtime::input::InputSystem*>(rt->input_system()) : nullptr;
  if (!is) return false;
  for (uint32_t user = 0; user < 4; user++) {
    runtime::input::X_INPUT_STATE st{};
    if (is->GetStateForUI(user, &st) == 0 && (uint32_t(uint16_t(st.gamepad.buttons)) & 0x4000u)) return true;
  }
  return false;
}

BuildStatus GetBuildStatus() {
  std::lock_guard<std::mutex> lock(g_build_mutex);
  return g_build;
}

std::optional<UpdateInfo> PendingUpdate(const Game& g) {
  if (g.recipe.empty()) return std::nullopt;
  int rc = 0;
  std::string info;
  RunWithTimeout({"python3", "-I", RecipeTool(), "launch-info", g.recipe}, 120, &rc, &info);
  if (rc != 0 || JsonField(info, "previous_cwd").empty()) return std::nullopt;
  return ReadUpdate(info);
}

bool LaunchGame(const Game& g0, LaunchChoice choice) {
  Game g = g0;
  if (!g.recipe.empty() && !choice.options_done && dash::options::BoxesAvailable() && OptionsButtonHeld()) {
    RTLOG_INFO("[dash] {} : X tenu au lancement, options du jeu", g.name);
    if (tl_hub_call) ResumeInNewDashboard(g, ":options");
    else dash::options::ShowMenu(g);
    return true;
  }
  if (!g.recipe.empty() && g.command.empty() && !PrepareRecipeGame(g, choice)) return true;  // construction, boîte ou code parental : le Dashboard continue
  if (g_launching.exchange(true)) return true;  // déjà en cours
  TouchLastPlayed(g.title_id);
  HandOverSignIn();
  std::string exe = SelfExe();
  auto args = SelfArgs();
  if (exe.empty() || args.empty()) {
    RTLOG_ERROR("[dash] lancement impossible : exécutable du Dashboard introuvable");
    g_launching = false;
    return false;
  }
  std::string cwd0 = fs::current_path().string();
  std::string relaunch = RelaunchCommand(exe, args);
  std::string game_cwd = g.cwd.empty() ? cwd0 : g.cwd;
  // Le jeu a son propre dossier de réglages : la résolution choisie dans ceux du Dashboard lui passe par l'environnement
  // (forme de l'image et résolution de rendu).
  std::string screen;
  if (const int32_t mode = RTCVAR_GET(present_mode_size)) screen = fmt::format("export RT_PRESENT_MODE_SIZE={}; ", mode);
  // Mode de fenêtre : les réglages d'un jeu le disent fenêtré, celui du joueur passe devant (l'environnement l'emporte sur le fichier).
  const int window_mode = runtime::RuntimeApp::WindowMode();
  screen += fmt::format("export RT_FULLSCREEN={} RT_FULLSCREEN_EXCLUSIVE={}; ", window_mode != 0, window_mode == 2);
  // Même console pour le jeu : disque dur, réglages, profils et XAM du Dashboard qui le lance (sinon il prend le dossier par défaut
  // et, s'il n'y est pas, attend XAM 60 s).
  std::error_code ec;
  if (const auto data = fs::absolute(dash::xamrt::DataRoot(), ec); !ec) screen += fmt::format("export RT_XAM_DATA_ROOT={}; ", Q(data.string()));
  // Limite d'images choisie par le joueur (DASH_NGPU_FPS déjà posé par un diagnostic : inchangé).
  if (!std::getenv("DASH_NGPU_FPS")) {
    if (const int fps = dash::options::EffectiveLimit(g.title_id); fps >= 0) screen += fmt::format("export DASH_NGPU_FPS={}; ", fps);
  }
  // Le jeu s'exécute dans un sous-shell (son environnement, son répertoire) ; le Dashboard est relancé
  // ensuite avec l'environnement d'origine (LD_LIBRARY_PATH compris).
  std::string script = fmt::format(
      "sleep 1; ( {}{}cd {} || cd {}; {} ) ; rc=$? ; echo \"[dash] jeu {:08X} termine (code $rc), retour au Dashboard\" >&2; "
      "cd {}; DASH_RETURNED_FROM={:08X}; export DASH_RETURNED_FROM; {}",
      screen, g.keep_ld ? "" : "unset LD_LIBRARY_PATH; ", Q(game_cwd), Q(cwd0), g.command, g.title_id, Q(cwd0), g.title_id,
      relaunch);
  RTLOG_INFO("[dash] LANCEMENT de {:08X} « {} » ({}) : {}  [cwd={}]", g.title_id, g.name, g.kind, g.command, game_cwd);
  RTLOG_INFO("[dash] superviseur : sh -c \"{}\"", script);
  runtime::FlushLogging();

  pid_t pid = fork();
  if (pid < 0) {
    RTLOG_ERROR("[dash] fork a échoué : {}", std::strerror(errno));
    g_launching = false;
    return false;
  }
  if (pid == 0) {
    setsid();
    // Fermer tous les descripteurs hérités (GPU, audio, sockets) sauf 0..2.
    long maxfd = sysconf(_SC_OPEN_MAX);
    for (int fd = 3; fd < (maxfd > 4096 ? 4096 : maxfd); fd++) close(fd);
    execl("/bin/sh", "sh", "-c", script.c_str(), static_cast<char*>(nullptr));
    _exit(127);
  }
  // Le Dashboard cède la place (libère GPU/audio/fenêtre) : le superviseur le relancera.
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  runtime::FlushLogging();
  std::_Exit(0);
}

namespace {
// Exécutable d'un titre système recompilé (`exe`) : variable d'environnement `env`, sinon à côté du Dashboard, sinon build voisin.
std::string SystemTitleExe(const char* exe, const char* env) {
  if (const char* e = std::getenv(env); e && *e) return fs::exists(e) ? e : std::string();
  const std::string self = SelfExe();
  if (self.empty()) return {};
  std::error_code ec;
  const fs::path beside = fs::path(self).parent_path() / exe;
  if (fs::is_regular_file(beside, ec) && beside != self) return beside.string();
  const std::string from = "/2.0.13604.0/", to = from + exe + "/";
  if (const size_t p = self.find(from); p != std::string::npos) {
    std::string dev = self;
    dev.replace(p, from.size(), to);
    dev = (fs::path(dev).parent_path() / exe).string();
    if (fs::is_regular_file(dev, ec)) return dev;
  }
  return {};
}

// Lance un titre système recompilé sous le superviseur (ne revient pas si le lancement réussit). `exe` : nom de l'exécutable, valeur de
// XENONDASH_EXE et suffixe du journal.
bool LaunchSystemTitle(const std::string& path, const char* exe, uint32_t title_id, const char* name) {
  if (path.empty()) return false;
  Game g;
  g.title_id = title_id;
  g.name = name;
  g.kind = "native";
  g.keep_ld = true;  // runtime partagé : même LD_LIBRARY_PATH que le Dashboard
  g.command = "exec " + Q(path);
  const auto args = SelfArgs();
  // Sous AppImage, le montage d'où tourne le Dashboard disparaît avec lui : le superviseur relance l'AppImage (comme pour le retour au
  // Dashboard), dont l'AppRun lance usr/bin/<exe> avec les mêmes données (XENONDASH_EXE=<exe> ; options et journal posés par l'AppRun).
  const char* ai = std::getenv("APPIMAGE");
  const bool in_appimage = ai && *ai && fs::exists(ai);
  if (in_appimage) g.command = std::string("XENONDASH_EXE=") + exe + " exec " + Q(ai);
  for (size_t i = 1; i < args.size() && !in_appimage; i++) {
    if (args[i].rfind("--dash_launch", 0) == 0) {  // lancement de test du Dashboard : pas pour le titre
      if (args[i].find('=') == std::string::npos && i + 1 < args.size()) i++;
      continue;
    }
    // Journal séparé : celui du Dashboard est conservé pour le diagnostic.
    g.command += " " + Q(args[i].rfind("--log_file=", 0) == 0 ? args[i] + "." + exe : args[i]);
  }
  RTLOG_INFO("[dash] titre système {} : {}", name, path);
  return LaunchGame(g);
}
}  // namespace

std::string AvatarEditorExe() { return SystemTitleExe("avatar", "DASH_AVATAR_EXE"); }
std::string BiometricSetupExe() { return SystemTitleExe("biometric", "DASH_BIOMETRIC_EXE"); }
bool LaunchBiometricSetup() { return LaunchSystemTitle(BiometricSetupExe(), "biometric", 0x584D07D7, "Kinect ID"); }

bool EditorInProcess() { return dash::titleswap::Enabled() && dash::titleswap::EditorAvailable(); }

void SetXamLaunchData(const std::vector<uint8_t>& data) {
  if (auto xam = RT_KERNEL_STATE()->GetKernelModule<runtime::kernel::xam::XamModule>("xam.xex")) {
    auto& ld = xam->loader_data();
    ld.launch_data = data;
    ld.launch_data_present = !data.empty();
  }
}

bool LaunchAvatarEditor() {
  // Un seul processus (défaut ; DASH_TITLE_SWAP=0 le coupe) : l'éditeur est chargé à la place du Dashboard, XAM et ses sessions restent résidents.
  if (EditorInProcess()) {
    RTLOG_INFO("[dash] éditeur d'avatar : chargé dans ce processus (swap de titre)");
    dash::titleswap::SwitchTo(dash::titleswap::Title::AvatarEditor);
    return true;  // fil système : bascule remise au fil principal du titre
  }
  return LaunchSystemTitle(AvatarEditorExe(), "avatar", 0x584D07D1, "Avatar Editor");
}

namespace {
std::atomic<bool> g_child_mode{false};
}
void SetChildMode(bool on) { g_child_mode.store(on); }
bool ChildMode() { return g_child_mode.load(); }

namespace {

std::string GuestStr(uint8_t* base, uint32_t addr) {
  if (!addr) return "<NULL>";
  std::string s;
  for (int i = 0; i < 260 && base[addr + i]; i++) s.push_back(char(base[addr + i]));
  return s;
}

std::string HexDump(const std::vector<uint8_t>& v, size_t n = 64) {
  std::string s;
  for (size_t i = 0; i < v.size() && i < n; i++) s += fmt::format("{:02x}", v[i]);
  return s;
}

void LogLaunchData() {
  auto xam = RT_KERNEL_STATE()->GetKernelModule<runtime::kernel::xam::XamModule>("xam.xex");
  if (!xam) return;
  auto& ld = xam->loader_data();
  RTLOG_INFO("[dash] données de lancement ({} octets) : {}", ld.launch_data.size(), HexDump(ld.launch_data));
}

bool OnLaunchRequest(const char* who, const std::string& path, uint32_t flags) {
  RTLOG_INFO("[dash] {}(chemin='{}', indicateurs={:#x})", who, path, flags);
  LogLaunchData();
  auto g = Resolve(path);
  if (!g) {
    RTLOG_WARN("[dash] {} : aucun jeu correspondant dans la bibliothèque, lancement ignoré", who);
    return false;
  }
  LaunchFromDashboard(*g);
  return false;
}

}  // namespace

void LaunchFromDashboard(const Game& g) {
  tl_hub_call = true;
  LaunchGame(g);  // ne revient pas si le jeu est lancé, ni si la construction/le refus/le suivi relance le Dashboard
  tl_hub_call = false;
}

// Reprise après la relance du Dashboard (hub noir pendant une construction, ou refus à afficher) : relit current_build.json.
void ResumeBuild() {
  std::string j;
  {
    std::ifstream f(BuildStatePath());
    if (!f) return;
    j.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  }
  Game g;
  g.title_id = ParseHex(JsonField(j, "title_id"));
  g.name = JsonField(j, "name");
  g.recipe = JsonField(j, "recipe");
  g.kind = "recipe";
  for (auto& x : Games())
    if (x.title_id == g.title_id) g = x;  // champs complets du registre (icône, type...)
  const std::string state = JsonField(j, "state"), cache = JsonField(j, "cache");
  const long pid = std::atol(JsonField(j, "pid").c_str());
  std::error_code ec;
  if (state == "failed") {
    FailBuild(g, JsonField(j, "kind"), JsonField(j, "error"), JsonField(j, "log"), false);  // supprime le fichier : message affiché une fois
  } else if (state == "running" && pid > 0) {
    // Processus fini pendant que le Dashboard était fermé (jeu lancé entre-temps) : le moniteur lit progress.json tout de suite et
    // annonce « prêt » ou l'échec.
    const bool alive = BuildAlive(pid);
    {
      std::lock_guard<std::mutex> lock(g_build_mutex);
      g_build = BuildStatus{};
      g_build.active = true;
      g_build.title_id = g.title_id;
      g_build.name = g.name;
      g_build.log_path = cache + "/build.log";
      g_build.message = "reprise du suivi";
      // Relance au départ de la construction (lancement par le Dashboard) : boîte de départ ; toute autre reprise (jeu resélectionné,
      // Dashboard relancé) : boîte d'état à jour.
      const char* from = std::getenv("DASH_RETURNED_FROM");
      g_build.status_seq = !alive || (from && std::string(from) == "build_started") ? 0 : 1;
    }
    RTLOG_INFO("[dash] reprise du suivi de la construction de {} (pid {})", g.name, pid);
    std::thread(BuildMonitor, g, pid, cache, false).detach();
  } else {
    fs::remove(BuildStatePath(), ec);  // état illisible
  }
}

void Init() {
  ResumeBuild();
  if (const char* r = std::getenv("DASH_RETURNED_FROM"))
    RTLOG_INFO("[dash] retour au Dashboard après le jeu {}", r);
  // Bibliothèque : actif sous AppImage (XENONDASH_AUTOSCAN=1, posé par AppRun) ou avec --dash_library_scan ; sans cela un
  // lancement de développement ne crée ni dossier de jeux ni données utilisateur.
  const char* as = std::getenv("XENONDASH_AUTOSCAN");
  if (RTCVAR_GET(dash_library_scan) || (as && std::string(as) == "1")) RescanLibrary(true, 4);
  // Boîte demandée par l'instance précédente (ResumeInNewDashboard), une fois XAM et le Dashboard affichés.
  if (const char* m = std::getenv("DASH_GAME_MENU"); m && *m) {
    const std::string value = m;
    unsetenv("DASH_GAME_MENU");
    std::thread([value] {
      if (!dash::xamredir::WaitXam()) return;
      std::this_thread::sleep_for(std::chrono::seconds(8));
      auto g = Find(ParseHex(value.substr(0, value.find(':'))));
      if (!g) return;
      if (value.find(":options") != std::string::npos) {
        dash::options::ShowMenu(*g);
      } else if (value.find(":launch") != std::string::npos) {
        LaunchGame(*g);
      } else if (const auto update = PendingUpdate(*g)) {
        dash::options::AskUpdate(*g, *update);
      }
    }).detach();
  }
  std::string t = RTCVAR_GET(dash_launch);
  if (t.empty()) return;
  uint32_t tid = ParseHex(t);
  std::thread([tid] {
    std::this_thread::sleep_for(std::chrono::seconds(std::max(0, RTCVAR_GET(dash_launch_delay))));
    if (auto g = Find(tid)) LaunchGame(*g);
    else RTLOG_ERROR("[dash] --dash_launch : TitleID {:08X} absent de games.toml", tid);
  }).detach();
}

}  // namespace dash::launch

namespace {
// Retour au Dashboard demandé par un titre natif lancé par le Dashboard : les comptes connectés et les données de lancement passent
// au Dashboard par le fichier de session ; le processus quitte et le superviseur relance le Dashboard.
[[noreturn]] void ReturnToDashboard(PPCContext& ctx, uint8_t* base) {
  dash::session::Session s;
  s.xuid = dash::session::SignedInXuids(ctx, base);
  // Titre hébergeant XAM : les données laissées par le jeu (XamLoaderSetLaunchData) sont chez XAM recompilé ; sinon module du runtime.
  if (!dash::xamredir::ReadXamLaunchData(base, s.launch)) {
    if (auto xam = RT_KERNEL_STATE()->GetKernelModule<runtime::kernel::xam::XamModule>("xam.xex")) {
      if (xam->loader_data().launch_data_present) s.launch = xam->loader_data().launch_data;
    }
  }
  dash::session::Write(s);
  RTLOG_INFO("[dash] retour au Dashboard demandé par le titre : le processus se termine, le superviseur relance le Dashboard");
  runtime::FlushLogging();
  std::_Exit(0);
}

// Mode titre (jeu hébergeant XAM recompilé) : lancer un exécutable est une affaire de processus (sur la console le noyau remplace le
// titre ; ici le jeu est un exécutable natif). Chemin NULL = retour au Dashboard ; un autre exécutable n'est pas pris en charge par
// l'hôte : refus journalisé (E_FAIL), jamais un faux succès.
bool TitleModeLaunch(const char* fn, PPCContext& ctx, uint8_t* base, uint32_t path) {
  if (!dash::xamrt::TitleMode()) return false;
  if (!path) ReturnToDashboard(ctx, base);
  RTLOG_ERROR("[dash] mode titre : {}({}) refusé : lancer un autre exécutable depuis un jeu natif n'est pas pris en charge (E_FAIL)",
               fn, dash::launch::GuestStr(base, path));
  ctx.r3.u64 = 0x80004005u;
  return true;
}

std::atomic<bool> g_title_terminated{false};
}  // namespace

// ExTerminateTitleProcess : sur la console, le noyau termine le processus du titre ; XAM charge ensuite l'exécutable suivant
// (XexLoadExecutable puis XexStartExecutable). Appelé par XAM recompilé quand il lance lui-même un exécutable : « Exit To Dashboard »
// (titre Kinect sans capteur, Guide), mesuré le 2026-12-01 avec Kinect Adventures! (XamLoaderLaunchTitleEx de XAM, lr 0x9010F510, puis
// XamAppUnloadStack, ExTerminateTitleProcess, XexLoadExecutable("\SystemRoot\dash.xex")). En mode titre, le titre natif est ce
// processus : la fin effective a lieu au chargement suivant (TitleModeLoadAfterTermination), une fois connu l'exécutable demandé.
// Hors mode titre (Dashboard, éditeur d'avatar lancé par XamLaunchAvatarEditor) : rien, comme le stub du runtime.
RT_HOOK_RAW(__imp__ExTerminateTitleProcess) {
  (void)base;
  if (dash::xamrt::TitleMode()) {
    g_title_terminated = true;
    RTLOG_INFO("[dash] mode titre : ExTerminateTitleProcess(0x{:X}) par XAM : le titre se termine au chargement suivant", ctx.r3.u32);
  }
  ctx.r3.u64 = 0;
}

bool dash::launch::TitleModeLoadAfterTermination(PPCContext& ctx, uint8_t* base, const std::string& name) {
  if (!dash::xamrt::TitleMode() || !g_title_terminated.load()) return false;
  std::string lower(name);
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  if (lower != "\\systemroot\\dash.xex")
    RTLOG_ERROR("[dash] mode titre : XAM charge \"{}\" après la fin du titre ; lancer un autre exécutable depuis un jeu natif n'est pas "
                 "pris en charge : retour au Dashboard",
                 name);
  ReturnToDashboard(ctx, base);
}

// Hors mode titre : XAM charge « \SystemRoot\dash.xex » une fois au démarrage ; tout chargement suivant est une relance du Dashboard
// demandée à XAM (XamLoaderLaunchTitleForReason, raison 10 : fin de dash.firstuse). La console redémarre le titre : le processus est
// relancé, comptes connectés gardés par le fichier de session.
void dash::launch::DashboardReload(PPCContext& ctx, uint8_t* base, const std::string& name) {
  if (dash::xamrt::TitleMode() || dash::launch::ChildMode()) return;
  std::string lower(name);
  std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  static std::atomic<int> loads{0};
  if (lower != "\\systemroot\\dash.xex" || loads.fetch_add(1) == 0) return;
  dash::session::Session s;
  s.xuid = dash::session::SignedInXuids(ctx, base);
  if (s.Any()) dash::session::Write(s);
  RestartDashboard("FFFE07D1");  // XamLoaderGetPriorTitleId : le Dashboard lui-même
}

// Les trois fonctions de lancement du Dashboard. Le Dashboard attend que XAM ne revienne pas : le processus
// quitte dans LaunchGame ; si aucun jeu ne correspond, on revient (le Dashboard continue).
RT_HOOK_RAW(__imp__XamLoaderLaunchTitle) {
  uint32_t path = ctx.r3.u32;
  if (TitleModeLaunch("XamLoaderLaunchTitle", ctx, base, path)) return;
  dash::launch::OnLaunchRequest("XamLoaderLaunchTitle", dash::launch::GuestStr(base, path), ctx.r4.u32);
  ctx.r3.u64 = 0x80004005u;  // E_FAIL : le jeu n'a pas été lancé (construction en cours, refus ou jeu inconnu)
}

RT_HOOK_RAW(__imp__XamLoaderLaunchTitleEx) {
  RTLOG_INFO("[dash] XamLoaderLaunchTitleEx(r3={:#x} r4={:#x} r5={:#x} r6={:#x})", ctx.r3.u64, ctx.r4.u64,
              ctx.r5.u64, ctx.r6.u64);
  // Titre natif lancé par le Dashboard (éditeur d'avatar) : chemin NULL = requête 10 de XAM, retour au Dashboard. Les comptes connectés
  // et les données de lancement que le titre vient de poser (XamLoaderSetLaunchData) passent au Dashboard par le fichier de session ; le
  // processus quitte et le superviseur relance le Dashboard.
  if (dash::launch::ChildMode() && ctx.r3.u32 == 0) {
    // Éditeur chargé en processus : le Dashboard est rechargé à sa place, sans relancer le processus.
    if (dash::titleswap::Enabled() && dash::titleswap::Current() == dash::titleswap::Title::AvatarEditor) {
      dash::titleswap::SwitchTo(dash::titleswap::Title::Dashboard);
      ctx.r3.u64 = 0;  // fil système : bascule remise au fil principal du titre
      return;
    }
    ReturnToDashboard(ctx, base);
  }
  if (TitleModeLaunch("XamLoaderLaunchTitleEx", ctx, base, ctx.r3.u32)) return;
  dash::launch::OnLaunchRequest("XamLoaderLaunchTitleEx", dash::launch::GuestStr(base, ctx.r3.u32), ctx.r6.u32);
  ctx.r3.u64 = 0x80004005u;  // E_FAIL : le jeu n'a pas été lancé (construction en cours, refus ou jeu inconnu)
}

// Kinect (13604) / Metro (17559) : « Play Game » du disque passe par XamLoaderLaunchTitleForReason(chemin ou NULL, raison...)
// (NULL = lancer le disque). Même traitement que XamLoaderLaunchTitle.
RT_HOOK_RAW(__imp__XamLoaderLaunchTitleForReason) {
  if (TitleModeLaunch("XamLoaderLaunchTitleForReason", ctx, base, ctx.r3.u32)) return;
  RTLOG_INFO("[dash] XamLoaderLaunchTitleForReason(r3={:#x} r4={:#x} r5={:#x} r6={:#x})", ctx.r3.u64, ctx.r4.u64,
              ctx.r5.u64, ctx.r6.u64);
  dash::launch::OnLaunchRequest("XamLoaderLaunchTitleForReason", dash::launch::GuestStr(base, ctx.r3.u32), ctx.r4.u32);
  ctx.r3.u64 = 0x80004005u;  // E_FAIL : le jeu n'a pas été lancé (construction en cours, refus ou jeu inconnu)
}

// XamLoaderGetMediaInfo(&type, &titre) : type de média (0 aucun, 1 disque de jeu Xbox 360, 2 Xbox d'origine...) et
// TitleID du disque (le Dashboard l'appelle en démarrant et pour remplir le bouton de disque).
// Simulation de disque supprimée (demande utilisateur, 2026-11-21) : toujours « aucun média ». Un vrai lecteur
// optique sera câblé ici plus tard.
RT_HOOK_RAW(__imp__XamLoaderGetMediaInfo) {
  DASH_XAM_TITLE(XamLoaderGetMediaInfo);
  uint32_t type = 0, title = 0;
  auto put = [&](uint32_t addr, uint32_t v) {
    if (addr) *reinterpret_cast<uint32_t*>(base + addr) = __builtin_bswap32(v);
  };
  put(ctx.r3.u32, type);
  put(ctx.r4.u32, title);
  // Journal borne : en mode XAM le XUI interroge cette fonction en boucle (682 506 appels mesures en
  // 38 s, un seul thread). Journaliser chaque appel noyait le journal et ralentissait tout.
  // DASH_TRACE_MEDIA=1 journalise chaque appel, avec le retour (utile pour tracer l'appelant).
  static std::atomic<long> n{0};
  const long count = ++n;
  static const bool trace_all = std::getenv("DASH_TRACE_MEDIA") != nullptr;
  if (trace_all || count <= 5 || count % 5000 == 0) {
    RTLOG_INFO("[dash] XamLoaderGetMediaInfo -> type={} titre={:08X} (appel {}{})", type, title,
                count, trace_all ? "" : " — journal borne, DASH_TRACE_MEDIA=1 pour tout");
  }
  ctx.r3.u64 = 0;
}

// XamLoaderGetPriorTitleId() : TitleID du titre qui a rendu la main au Dashboard (0 au premier démarrage). Le runtime le laissait
// en RT_EXPORT_STUB (r3 inchangé = valeur arbitraire). Le superviseur de lancement relance le Dashboard avec
// DASH_RETURNED_FROM=<TitleID hex> (retour d'un jeu) ; toute autre valeur (raison de relance non numérique) → 0.
RT_HOOK_RAW(__imp__XamLoaderGetPriorTitleId) {
  DASH_XAM_TITLE(XamLoaderGetPriorTitleId);
  static const uint32_t prior = [] {
    const char* r = std::getenv("DASH_RETURNED_FROM");
    if (!r || !*r) return 0u;
    char* end = nullptr;
    const unsigned long v = std::strtoul(r, &end, 16);
    return (*end == '\0' && std::strlen(r) <= 8) ? static_cast<uint32_t>(v) : 0u;
  }();
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true)) RTLOG_INFO("[dash] XamLoaderGetPriorTitleId -> {:08X}", prior);
  ctx.r3.u64 = prior;
}

// Kinect (13604) : XamLoaderGetMediaInfoEx(&a, &b, &c) — le hub l'interroge avant toute action sur le disque (tuile « Play »,
// A, Eject) : la 3e sortie est comparée à 0 et -2 (« pas de média »). Simulation de disque supprimée : a = b = 0
// (« aucun média », c = 0 ; 0xFFFFFFFE faisait traiter la Games Library comme vide). Un vrai lecteur optique
// sera câblé ici plus tard.
RT_HOOK_RAW(__imp__XamLoaderGetMediaInfoEx) {
  DASH_XAM_TITLE(XamLoaderGetMediaInfoEx);
  auto put = [&](uint32_t addr, uint32_t v) {
    if (addr) *reinterpret_cast<uint32_t*>(base + addr) = __builtin_bswap32(v);
  };
  put(ctx.r3.u32, 0);
  put(ctx.r4.u32, 0);
  put(ctx.r5.u32, 0);
  ctx.r3.u64 = 0;
}
