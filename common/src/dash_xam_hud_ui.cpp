// dash - fenêtres du HUD de XAM appelées depuis l'hôte (voir dash_xam_hud_ui.h).

#include "dash_xam_hud_ui.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include <runtime/logging.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xthread.h>
#include <runtime/types.h>

#include "dash_i18n.h"
#include "dash_launch.h"
#include "dash_xam_redirect.h"

namespace dash::hudui {
namespace {

// UTF-8 vers UTF-16 (noms de jeux, chemins et messages : tout ce qui vient de games.toml / dash_launch.cpp).
std::u16string Wide(const std::string& s) {
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    uint32_t cp = c;
    size_t n = 1;
    if (c >= 0xF0) {
      cp = c & 0x07u;
      n = 4;
    } else if (c >= 0xE0) {
      cp = c & 0x1Fu;
      n = 3;
    } else if (c >= 0xC0) {
      cp = c & 0x3Fu;
      n = 2;
    }
    if (i + n > s.size()) {
      out.push_back(u'?');
      break;
    }
    for (size_t k = 1; k < n; ++k) cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3Fu);
    if (cp >= 0x10000) {  // hors plan multilingue : paire de substitution
      cp -= 0x10000;
      out.push_back(static_cast<char16_t>(0xD800 | (cp >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00 | (cp & 0x3FF)));
    } else {
      out.push_back(static_cast<char16_t>(cp));
    }
    i += n;
  }
  return out;
}

// UTF-16 vers ASCII approximatif pour le journal (comme ReadWide, dash_xam_redirect.cpp).
std::string Narrow(const std::u16string& s) {
  std::string out;
  for (char16_t c : s) {
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
    } else {
      char b[8];
      std::snprintf(b, sizeof b, "\\u%04X", c);
      out += b;
    }
  }
  return out;
}

// Demande de boîte de message, remplie par les threads hôtes (watcher, tests) et servie dans l'ordre par l'unique
// thread invité : une seule fenêtre à la fois, et l'appel XAM est bloquant côté invité.
struct BoxRequest {
  std::u16string title, text;
  std::u16string x_label;  // légende X, vide : A et B seuls
  std::vector<std::u16string> buttons;
  int wait_ms = 600000;  // borne d'attente de la fermeture, côté thread invité
  std::function<void(uint32_t)> then;  // suite (Ask)
  std::function<void()> task;          // RunGuest : à exécuter à la place d'une boîte
  bool progress = false;               // boîte de départ ou d'état : remplacée par la boîte d'échec
};

std::mutex g_mu;
std::condition_variable g_cv;
std::deque<BoxRequest> g_queue;

void Push(BoxRequest req) {
  {
    std::lock_guard<std::mutex> lock(g_mu);
    g_queue.push_back(std::move(req));
  }
  g_cv.notify_one();
}

// Notifications (toasts) de progression : file propre et second thread invité, car le premier reste bloqué tant que la
// boîte de démarrage est ouverte et XNotifyQueueUI ne bloque pas (XAM met le message en file).
std::mutex g_toast_mu;
std::condition_variable g_toast_cv;
std::deque<std::u16string> g_toasts;
std::atomic<bool> g_close_requested{false};  // bouton Guide, scène affichée : ici car l'autre fil invité attend la fermeture d'une boîte

// Corps du thread invité (motif XHostThread des tests de dash_xam_redirect.cpp, StartTestThread) : sert les demandes
// les unes après les autres. Vit jusqu'à la fin du processus (object_ref retenu par Init).
// Demande de Guide en attente (posée par le rendu, servie par le thread invité).
std::atomic<bool> g_guide_requested{false};
std::atomic<bool> g_ready{false};  // Init a réussi
std::atomic<uint32_t> g_guide_user{0};
std::atomic<bool> g_progress_open{false};  // boîte de départ ou d'état à l'écran
std::chrono::steady_clock::time_point g_init_at{};

// Au démarrage (reprise d'une construction après un lancement par le hub), XAM n'est pas encore lié, puis pose sa propre
// boîte d'erreur, masquée et fermée par des A : une boîte demandée là les recevrait et se fermerait sans avoir été vue
// (mesuré au banc). Attente de sa fermeture ; 5 s au plus pour une boîte qui ne vient pas.
void WaitHudReady() {
  dash::xamredir::WaitXam();
  while (dash::xamredir::BootErrorBoxPending() ||
         (!dash::xamredir::BootErrorBoxSeen() && std::chrono::steady_clock::now() - g_init_at < std::chrono::seconds(5))) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

void GuestLoop() {
  for (;;) {
    BoxRequest req;
    bool guide = false;
    {
      std::unique_lock<std::mutex> lock(g_mu);
      g_cv.wait(lock, [] { return !g_queue.empty() || g_guide_requested.load(); });
      if (g_queue.empty()) {
        guide = true;
        g_guide_requested.store(false);
      } else {
        req = std::move(g_queue.front());
        g_queue.pop_front();
      }
    }
    if (guide) {
      // Guide de la console, pas la lame maison : XAM recompilé l'affiche (ou dit pourquoi il ne peut pas).
      const bool ok = dash::xamredir::ShowXamGuide(g_guide_user.load(), 0);
      if (!ok) {
        RTLOG_WARN("[guide] XamShowGuideUI n'a pas abouti (voir la ligne [guide] ci-dessus : XAM non chargé, "
                    "non redirigé, ou appel refusé)");
      }
      continue;
    }
    WaitHudReady();
    if (req.task) {
      req.task();
      continue;
    }
    g_progress_open.store(req.progress);
    std::vector<const char16_t*> buttons;
    for (const std::u16string& b : req.buttons) buttons.push_back(b.c_str());
    uint32_t choice = 0xFFFFFFFF;
    // XAM refuse (r3 = 5) une boîte demandée pendant que la précédente se ferme (suite d'Ask) : nouvel essai, 5 s au plus.
    bool shown = false;
    for (int attempt = 0; !shown && attempt < 20; ++attempt) {
      if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(250));
      shown = dash::xamredir::ShowXamMessageBox(req.title.c_str(), req.text.c_str(), buttons.data(), buttons.size(), 0, 0,
                                                &choice, req.wait_ms, req.x_label.empty() ? nullptr : req.x_label.c_str());
    }
    g_progress_open.store(false);
    if (shown) {
      RTLOG_INFO("[hudui] boîte « {} » fermée (bouton {})", Narrow(req.title), choice);
    } else {
      RTLOG_WARN("[hudui] boîte « {} » non affichée", Narrow(req.title));
    }
    if (req.then) req.then(choice);
  }
}

// Palier N5 : la fenêtre ImGui de progression (ImGui, retirée) devient la boîte de message
// Xbox du HUD. Une boîte au démarrage de la construction (nom du jeu, durée estimée ; « Masquer » la ferme sans toucher à la
// construction), une boîte d'état sur demande (jeu resélectionné), une à l'échec (erreur + journal) ; au succès une simple
// notification « prêt » (le jeu n'est pas lancé : ready_seq, BuildMonitor de dash_launch.cpp). Tant qu'une boîte de progression est
// à l'écran, son texte suit l'avancement (UpdateProgressBox) et les notifications d'étape, qui la couvriraient, se taisent.
// Étape courante : « étape i/n : nom ».
std::string StepLine(const dash::launch::BuildStatus& st) {
  using namespace dash::i18n;
  std::string line;
  if (st.total > 0) line = Format(Msg::kStep, std::to_string(st.index), std::to_string(st.total));
  if (!st.stage.empty()) line += (line.empty() ? "" : " : ") + StageName(st.stage);
  return line;
}

std::string PercentText(const dash::launch::BuildStatus& st) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.0f %%", st.percent);
  return buf;
}

std::string StartText(const dash::launch::BuildStatus& st) {
  using namespace dash::i18n;
  std::string text = std::string(Text(Msg::kStartFirst)) + " " + Text(Msg::kStartLong);
  text += " " + std::string(Text(Msg::kStartAuto));
  text += "\n" + std::string(Text(Msg::kStartNotify));
  if (const std::string step = StepLine(st); !step.empty()) text += "\n" + step + " (" + PercentText(st) + ")";
  return text;
}

std::string StatusText(const dash::launch::BuildStatus& st) {
  using namespace dash::i18n;
  std::string text = Text(Msg::kStatusHead);
  if (const std::string step = StepLine(st); !step.empty()) text += "\n" + step;
  text += "\n" + Format(Msg::kProgress, PercentText(st));
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.0f", st.elapsed / 60.0);
  text += "\n" + Format(Msg::kElapsed, buf);
  text += "\n" + std::string(Text(Msg::kStartAuto));
  return text;
}

void ShowStartBox(const dash::launch::BuildStatus& st) {
  using namespace dash::i18n;
  BoxRequest req;
  req.title = Wide(st.name);
  req.text = Wide(StartText(st));
  req.buttons = {Wide(Text(Msg::kHide))};
  req.progress = true;
  RTLOG_INFO("[hudui] boîte de départ : {}", st.name);
  Push(std::move(req));
}

// Échec : la boîte de départ ou d'état, en file ou à l'écran, laisse la place à la boîte d'échec (sinon celle-ci attend
// que la 1re soit masquée ; une 2e demandée pendant la fermeture de la 1re est refusée par XAM, r3=5 : nouvel essai).
void DropProgressBox() {
  {
    std::lock_guard<std::mutex> lock(g_mu);
    std::erase_if(g_queue, [](const BoxRequest& r) { return r.progress; });
  }
  if (!g_progress_open.load()) return;
  {
    std::lock_guard<std::mutex> lock(g_toast_mu);
    g_close_requested.store(true);
  }
  g_toast_cv.notify_one();
}

// Boîte d'état (suivi « comme un téléchargement »), ouverte à la demande.
void ShowStatusBox(const dash::launch::BuildStatus& st) {
  using namespace dash::i18n;
  BoxRequest req;
  req.title = Wide(st.name);
  RTLOG_INFO("[hudui] boîte d'état : {} ({:.0f} %, {})", st.name, st.percent, st.stage);
  req.text = Wide(StatusText(st));
  req.buttons = {Wide(Text(Msg::kHide))};
  req.progress = true;
  Push(std::move(req));
}

// Échec : une phrase traduite selon la cause (st.kind) ; la cause technique (st.error, en français) reste au journal et
// dans failure.json. Chemin du journal de construction seulement s'il existe (échec pendant la construction).
void ShowFailBox(const dash::launch::BuildStatus& st) {
  using namespace dash::i18n;
  BoxRequest req;
  req.title = Wide(st.name);
  std::string text = std::string(Text(Msg::kFailHead)) + "\n" + FailReason(st.kind, st.error);
  if (!st.log_path.empty()) {
    text += "\n" + std::string(Text(Msg::kFailDetails));
    text += "\n" + Format(Msg::kLog, st.log_path);
  }
  RTLOG_INFO("[hudui] boîte d'échec ({}) : {}", st.kind, st.error);
  req.text = Wide(text);
  req.buttons = {Wide(Text(Msg::kOk))};
  Push(std::move(req));
}

void PushToast(const std::string& text) {
  {
    std::lock_guard<std::mutex> lock(g_toast_mu);
    g_toasts.push_back(Wide(text));
  }
  g_toast_cv.notify_one();
}

void ToastLoop() {
  auto next_toast = std::chrono::steady_clock::now();
  for (;;) {
    std::u16string t;
    {
      std::unique_lock<std::mutex> lock(g_toast_mu);
      const auto close = [] { return g_close_requested.load(); };
      g_toast_cv.wait(lock, [&] { return close() || !g_toasts.empty(); });
      // La notification en cours garde 2,5 s à l'écran ; une fermeture n'attend pas.
      if (!close()) g_toast_cv.wait_until(lock, next_toast, close);
      if (!g_close_requested.exchange(false)) {
        t = std::move(g_toasts.front());
        g_toasts.pop_front();
      }
    }
    if (t.empty()) {
      if (dash::xamredir::XamSceneShown() && !dash::xamredir::CloseXamScenes()) RTLOG_WARN("[guide] bouton Guide : scène de XAM non fermée");
      continue;
    }
    if (dash::xamredir::ShowXamToast(t.c_str())) RTLOG_INFO("[hudui] notification : {}", Narrow(t));
    next_toast = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
  }
}

// Simulation de progression (DASH_TEST_BUILDBOX=progress) : remplace GetBuildStatus par un état fictif qui avance par
// étapes, pour exercer le chemin réel (boîte de démarrage puis notifications) sans recompiler de jeu ni toucher au
// disque. Jamais active hors de cette variable.
std::mutex g_sim_mu;
bool g_sim = false;
dash::launch::BuildStatus g_sim_status;

dash::launch::BuildStatus CurrentStatus() {
  {
    std::lock_guard<std::mutex> lock(g_sim_mu);
    if (g_sim) return g_sim_status;
  }
  return dash::launch::GetBuildStatus();
}

// Clé d'une étape : une notification par changement d'étape (pas par tranche d'avancement : la boîte de départ annonce une
// notification par étape ; l'avancement chiffré est dans les boîtes).
std::string StageKey(const dash::launch::BuildStatus& st) { return std::to_string(st.index) + "/" + st.stage; }

std::string ToastText(const dash::launch::BuildStatus& st) { return st.name + " : " + StepLine(st); }

// Surveille l'état de la construction (CurrentStatus = GetBuildStatus, mis à jour par BuildMonitor/ResumeBuild de
// dash_launch.cpp, y compris dans l'instance relancée après un lancement par le hub) et affiche aux transitions : la
// boîte de démarrage, une notification Xbox à chaque étape, la boîte d'état à chaque demande (status_seq), la boîte
// d'échec. Côté hôte, 500 ms ; le statut failed reste jusqu'au lancement suivant (g_build réinitialisé), d'où une boîte
// par transition.
// Boîte d'état d'une reprise : attend la 1re lecture de progress.json par BuildMonitor (étape connue), au plus kStatusWait.
constexpr auto kStatusWait = std::chrono::seconds(3);
constexpr auto kReadyDelay = std::chrono::seconds(10);

void BuildWatcher() {
  bool was_active = false, was_failed = false, start_shown = false;
  std::chrono::steady_clock::time_point started{};
  std::string last_key;
  const auto boot = std::chrono::steady_clock::now();
  int last_seq = 0, last_fail_seq = 0, last_ready_seq = 0;
  std::string (*box_text)(const dash::launch::BuildStatus&) = StartText;  // dernière boîte de progression demandée
  std::string shown_text;
  const auto update_box = [&](std::string text) {
    if (!g_progress_open.load() || text == shown_text) return;
    dash::xamredir::SetXamBoxText(Wide(text));
    shown_text = std::move(text);
  };
  for (;;) {
    const dash::launch::BuildStatus st = CurrentStatus();
    if (st.active && !was_active) {
      started = std::chrono::steady_clock::now();
      start_shown = false;
      last_seq = 0;
    }
    if (st.active && st.status_seq != last_seq &&
        (!st.stage.empty() || std::chrono::steady_clock::now() - started >= kStatusWait)) {
      // Suivi demandé : remplace la boîte de départ (déjà vue au lancement d'origine)
      last_seq = st.status_seq;
      start_shown = true;
      last_key = StageKey(st);
      ShowStatusBox(st);
      box_text = StatusText;
      shown_text.clear();
    } else if (st.active && st.status_seq != last_seq) {
      // étape pas encore lue : ni boîte de départ ni notification avant la boîte d'état
    } else if (st.active && !start_shown) {
      // Tout de suite : différée jusqu'à la fin de l'analyse, rien à l'écran pendant 15 à 30 s après le lancement. Un jeu
      // refusé ensuite : la boîte d'échec la remplace.
      ShowStartBox(st);
      box_text = StartText;
      shown_text.clear();
      start_shown = true;
      last_key = StageKey(st);
    } else if (st.active && !st.stage.empty()) {
      const std::string key = StageKey(st);
      if (key != last_key) {
        last_key = key;
        if (!g_progress_open.load()) PushToast(ToastText(st));
      }
    }
    if (st.active && !st.stage.empty()) update_box(box_text(st));
    if (st.failed && (!was_failed || st.fail_seq != last_fail_seq)) {
      DropProgressBox();
      ShowFailBox(st);
    }
    last_fail_seq = st.fail_seq;
    // Construction finie Dashboard fermé : connue dès le démarrage, avant XAM (notification perdue, mesuré au banc) -> attente.
    if (st.ready_seq > last_ready_seq && std::chrono::steady_clock::now() - boot >= kReadyDelay) {
      last_ready_seq = st.ready_seq;
      const std::string ready = dash::i18n::Format(dash::i18n::Msg::kReady, st.name);
      update_box(ready);
      PushToast(ready);
    }
    was_active = st.active;
    was_failed = st.failed;
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
}

// DASH_TEST_BUILDBOX=start|fail|progress|status : transition simulée 10 s après le démarrage (sans vraie recompilation) ;
// status = progress avec une demande de suivi à la 5e étape (boîte d'état).
void TestThread(const char* scenario) {
  std::this_thread::sleep_for(std::chrono::seconds(10));
  if (std::string_view(scenario) == "progress" || std::string_view(scenario) == "status") {
    const bool status = std::string_view(scenario) == "status";
    // Construction fictive : 5 étapes, 4 s chacune ; le BuildWatcher réel affiche la boîte puis les notifications.
    // clés réelles de tools/recipe_build.py (noms traduits par StageName)
    static const char* const kStages[] = {"extract", "scaffold", "codegen", "shaders", "compile"};
    for (int i = 0; i <= 5; i++) {
      {
        std::lock_guard<std::mutex> lock(g_sim_mu);
        g_sim = true;
        g_sim_status = dash::launch::BuildStatus();
        g_sim_status.active = i < 5;
        g_sim_status.ready_seq = i < 5 ? 0 : 1;
        g_sim_status.name = "Jeu de test (HUD)";
        g_sim_status.log_path = "/tmp/xenondash-test/build.log";
        g_sim_status.total = 5;
        g_sim_status.index = i < 5 ? i + 1 : 5;
        g_sim_status.stage = kStages[i < 5 ? i : 4];
        g_sim_status.percent = i * 100.0 / 5.0;
        g_sim_status.elapsed = i * 4.0 * 60.0;
        g_sim_status.status_seq = status && i >= 4 ? 1 : 0;  // jeu resélectionné à l'étape 5
      }
      std::this_thread::sleep_for(std::chrono::seconds(4));
    }
    std::lock_guard<std::mutex> lock(g_sim_mu);
    g_sim = false;
    return;
  }
  dash::launch::BuildStatus st;
  st.name = "Jeu de test (HUD)";
  st.log_path = "/tmp/xenondash-test/build.log";
  if (std::string_view(scenario) == "fail") {
    st.error = "erreur simulée par DASH_TEST_BUILDBOX";
    ShowFailBox(st);
  } else {
    ShowStartBox(st);
  }
}

}  // namespace

bool Available() { return g_ready.load(); }

void Ask(const std::string& title, const std::string& text, const std::vector<std::string>& buttons,
         std::function<void(uint32_t)> then, const std::string& x_label) {
  BoxRequest req;
  req.x_label = Wide(x_label);
  req.title = Wide(title);
  req.text = Wide(text);
  for (const std::string& b : buttons) req.buttons.push_back(Wide(b));
  req.then = std::move(then);
  Push(std::move(req));
}

void RunGuest(std::function<void()> task) {
  BoxRequest req;
  req.task = std::move(task);
  Push(std::move(req));
}

void RequestGuide(uint32_t user) {
  if (!std::getenv("DASH_XAM_MODULE")) {
    RTLOG_WARN("[guide] demande de Guide ignorée : DASH_XAM_MODULE absent (pas de XAM recompilé)");
    return;
  }
  if (dash::xamredir::XamSceneShown()) {
    {
      std::lock_guard<std::mutex> lock(g_toast_mu);
      g_close_requested.store(true);
    }
    g_toast_cv.notify_one();
    RTLOG_INFO("[guide] bouton Guide (utilisateur {}) : scène de XAM affichée, fermeture demandée", user);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(g_mu);
    g_guide_user.store(user < 4 ? user : 0);
    g_guide_requested.store(true);
  }
  g_cv.notify_one();
  RTLOG_INFO("[guide] bouton Guide (utilisateur {}) : demande déposée pour le thread invité", user);
}

void Init(runtime::system::KernelState* ks) {
  if (!ks || !std::getenv("DASH_XAM_MODULE")) return;  // sans XAM recompilé : pas de HUD
  g_init_at = std::chrono::steady_clock::now();
  // L'unique thread invité des fenêtres (l'object_ref vit jusqu'à la fin du processus, comme les tests de
  // dash_xam_redirect.cpp). Le corps attend la première demande ; une demande antérieure au chargement de XAM échoue
  // avec un avertissement (ShowXamMessageBox).
  static runtime::system::object_ref<runtime::system::XHostThread> host;
  host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [] {
    GuestLoop();
    return 0;
  }));
  host->set_name("XAM hudui");
  host->Create();
  static runtime::system::object_ref<runtime::system::XHostThread> toast_host;
  toast_host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [] {
    ToastLoop();
    return 0;
  }));
  toast_host->set_name("XAM hudui toast");
  toast_host->Create();
  std::thread(BuildWatcher).detach();
  g_ready.store(true);
  if (const char* test = std::getenv("DASH_TEST_BUILDBOX"); test && *test) {
    const std::string scenario = test;
    std::thread([scenario] { TestThread(scenario.c_str()); }).detach();
  }
  RTLOG_INFO("[hudui] fenêtres du HUD de XAM : thread invité prêt (progression de construction par boîte de message Xbox)");
}

}  // namespace dash::hudui
