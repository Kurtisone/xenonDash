// dash - reglages des jeux recompiles et boites Xbox associees (voir dash_game_options.h, docs/jeux.md).
#include "dash_game_options.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

#include <fmt/format.h>
#include <runtime/logging.h>

#include "dash_i18n.h"
#include "dash_xam_hud_ui.h"
#include "dash_xam_redirect.h"

namespace fs = std::filesystem;

namespace dash::options {
namespace {

std::mutex g_mu;

fs::path ConfigFile() {
  const char* x = std::getenv("XDG_CONFIG_HOME");
  const char* h = std::getenv("HOME");
  const fs::path root = x && *x ? fs::path(x) : fs::path(h ? h : ".") / ".config";
  return root / "xenondash" / "jeux.conf";
}

std::map<std::string, std::string> Load() {
  std::map<std::string, std::string> out;
  std::ifstream f(ConfigFile());
  for (std::string line; std::getline(f, line);) {
    if (const size_t p = line.find('='); p != std::string::npos) out[line.substr(0, p)] = line.substr(p + 1);
  }
  return out;
}

std::string Get(const std::string& key) {
  std::lock_guard<std::mutex> lock(g_mu);
  const auto all = Load();
  const auto it = all.find(key);
  return it == all.end() ? std::string() : it->second;
}

// Valeur vide = cle retiree. Ecriture par fichier voisin puis renommage.
void Set(const std::string& key, const std::string& value) {
  std::lock_guard<std::mutex> lock(g_mu);
  auto all = Load();
  if (value.empty()) all.erase(key);
  else all[key] = value;
  const fs::path file = ConfigFile(), tmp = file.string() + ".tmp";
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  {
    std::ofstream f(tmp, std::ios::trunc);
    for (const auto& [k, v] : all) f << k << '=' << v << '\n';
    if (!f) {
      RTLOG_WARN("[options] écriture impossible : {}", tmp.string());
      return;
    }
  }
  fs::rename(tmp, file, ec);
  if (ec) RTLOG_WARN("[options] écriture impossible : {} ({})", file.string(), ec.message());
}

std::string GameKey(const char* what, uint32_t title_id) { return fmt::format("{}.{:08X}", what, title_id); }

int Limit(const std::string& key) {
  const std::string v = Get(key);
  return v.empty() ? -1 : std::atoi(v.c_str());
}

// non regle -> 30 -> 60 -> sans limite -> non regle
int Next(int fps) { return fps < 0 ? 30 : fps == 30 ? 60 : fps == 60 ? 0 : -1; }

std::string LimitName(int fps, i18n::Msg unset) {
  if (fps < 0) return i18n::Text(unset);
  if (fps == 0) return i18n::Text(i18n::Msg::kNoLimit);
  return i18n::Format(i18n::Msg::kFps, std::to_string(fps));
}

// `back` : retour (B) vers la boîte d'où viennent les options ; vide : retour au Dashboard.
void ShowOptions(const launch::Game& g, launch::LaunchChoice choice, bool old_build, std::function<void()> back = {}) {
  using i18n::Msg;
  const std::string game_key = GameKey("limite", g.title_id);
  const std::string mine = LimitName(Limit(game_key), Msg::kDefault);
  const std::string all = LimitName(Limit("limite"), Msg::kAuto);
  std::string text = i18n::Format(Msg::kOptionsText, mine, all);
  if (old_build) text += std::string("\n\n") + i18n::Text(Msg::kOptionsOld);
  RTLOG_INFO("[options] {} : ce jeu « {} », tous les jeux « {} »", g.name, mine, all);
  hudui::Ask(i18n::Format(Msg::kOptionsTitle, g.name), text,
             {i18n::Text(Msg::kPlay), i18n::Format(Msg::kThisGame, mine), i18n::Format(Msg::kAllGames, all)},
             [g, choice, old_build, game_key, back](uint32_t button) {
               if (button == 0) {
                 launch::LaunchGame(g, choice);
                 return;
               }
               if (button != 1 && button != 2) {  // B
                 if (back) back();
                 return;
               }
               const std::string key = button == 1 ? game_key : std::string("limite");
               const int next = Next(Limit(key));
               Set(key, next < 0 ? std::string() : std::to_string(next));
               ShowOptions(g, choice, old_build, back);
             });
}

}  // namespace

int EffectiveLimit(uint32_t title_id) {
  const int mine = Limit(GameKey("limite", title_id));
  return mine >= 0 ? mine : Limit("limite");
}

std::string DeclinedUpdate(uint32_t title_id) { return Get(GameKey("garde", title_id)); }

bool BoxesAvailable() { return hudui::Available(); }

void AskUpdate(const launch::Game& g, const launch::UpdateInfo& update, bool then_options) {
  using i18n::Msg;
  const std::string& changes = i18n::French() ? update.changes_fr : update.changes_en;
  const std::string text = std::string(i18n::Text(Msg::kUpdateText)) + "\n" +
                           (changes.empty() ? std::string(i18n::Text(Msg::kUpdateInternal)) : changes);
  RTLOG_INFO("[options] {} : recompilation recommandée ({})", g.name, update.rev);
  hudui::Ask(i18n::Format(Msg::kUpdateTitle, g.name), text, {i18n::Text(Msg::kRebuild), i18n::Text(Msg::kPlayAsIs)},
             [g, update, then_options](uint32_t button) {
               RTLOG_INFO("[options] {} : choix {}", g.name, button);
               launch::LaunchChoice choice;
               choice.options_done = true;
               if (button == 0) {
                 Set(GameKey("garde", g.title_id), {});
                 choice.rebuild = true;
                 launch::LaunchGame(g, choice);
               } else if (button == 1) {
                 Set(GameKey("garde", g.title_id), update.rev);
                 choice.play_previous = true;
                 if (then_options) ShowOptions(g, choice, !update.has_limit);
                 else launch::LaunchGame(g, choice);
               } else if (button == xamredir::kChoiceX) {
                 // X : les options sans retenir de refus ; « Jouer » lance la version construite, B revient à cette boîte.
                 choice.play_previous = true;
                 ShowOptions(g, choice, !update.has_limit, [g, update, then_options] { AskUpdate(g, update, then_options); });
               }
             },
             i18n::Text(Msg::kOptionsKey));
}

void ShowMenu(const launch::Game& g) {
  // Une seule boîte par geste : X sur la page du jeu puis A, X encore tenu, demanderait la même deux fois.
  static std::atomic<int64_t> last{0};
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
  if (now - last.exchange(now) < 1500) return;
  if (const auto update = launch::PendingUpdate(g)) {
    AskUpdate(g, *update, true);
    return;
  }
  launch::LaunchChoice choice;
  choice.options_done = true;
  ShowOptions(g, choice, false);
}

}  // namespace dash::options
