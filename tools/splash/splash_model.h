// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash launch screen: state machine fed with the session log lines, time estimation. No dependency (tested alone).
#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace splash {

// Durées mesurées aux lancements précédents (fichier « clé valeur »), valeurs par défaut sinon (Steam Deck, 12/2026).
struct Times {
  double rate = 0.07;  // secondes par shader traduit
  double zip = 30, import = 20, check = 1.5, boot = 9;

  void Load(const std::string& path) {
    std::ifstream f(path);
    std::string key;
    double v;
    while (f >> key >> v)
      if (double* slot = Slot(key); slot && v > 0 && v < 3600) *slot = v;
  }
  void Save(const std::string& path) const {
    const std::string tmp = path + ".tmp";
    {
      std::ofstream f(tmp);
      f << "rate " << rate << "\nzip " << zip << "\nimport " << import << "\ncheck " << check << "\nboot " << boot << "\n";
      if (!f) return;
    }
    std::rename(tmp.c_str(), path.c_str());
  }
  double* Slot(const std::string& key) {
    if (key == "rate") return &rate;
    if (key == "zip") return &zip;
    if (key == "import") return &import;
    if (key == "check") return &check;
    if (key == "boot") return &boot;
    return nullptr;
  }
};

enum class State { kPending, kRunning, kDone, kFailed };

struct Step {
  std::string id;
  State state = State::kPending;
  double start = 0, end = 0;
  // Shaders : avancement cumulé sur les lots successifs d'une même partie (dash : lot principal, NGPU, dashnui).
  int done = 0, total = 0, expected = 0, base = 0, batch_i = 0, batch_n = 0;

  bool Shaders() const { return id.rfind("sh:", 0) == 0; }
};

// Nombre de shaders attendu par partie, avant que le journal ne donne le vrai.
inline int ExpectedShaders(const std::string& part) {
  if (part == "dash") return 301;
  if (part == "hud") return 43;
  if (part == "avatar") return 103;
  return 60;
}

inline std::string Title(const std::string& id) {
  if (id == "zip") return "Décompression de la mise à jour";
  if (id == "import") return "Installation de la mise à jour";
  if (id == "check") return "Vérification des fichiers";
  if (id == "sh:dash") return "Génération des shaders du tableau de bord";
  if (id == "sh:hud") return "Génération des shaders du Guide";
  if (id == "sh:avatar") return "Génération des shaders des avatars";
  if (id == "sh:biometric") return "Génération des shaders de Kinect ID";
  if (id == "boot") return "Démarrage du tableau de bord";
  return "Génération des shaders";
}

inline std::string ShortTitle(const std::string& id) {
  if (id == "zip") return "Décompression";
  if (id == "import") return "Installation";
  if (id == "check") return "Vérification";
  if (id == "sh:dash") return "Menus";
  if (id == "sh:hud") return "Guide";
  if (id == "sh:avatar") return "Avatars";
  if (id == "sh:biometric") return "Kinect ID";
  if (id == "boot") return "Démarrage";
  return "Shaders";
}

inline std::string RemainingText(double seconds) {
  if (seconds < 5) return "quelques secondes";
  const int s = static_cast<int>(seconds + 0.5);
  char buf[48];
  if (s < 60) std::snprintf(buf, sizeof buf, "environ %d s", (s + 4) / 5 * 5);
  else std::snprintf(buf, sizeof buf, "environ %d min %02d s", s / 60, s % 60);
  return buf;
}

class Model {
 public:
  Times times;

  const std::vector<Step>& steps() const { return steps_; }
  bool done() const { return done_; }
  bool failed() const { return failed_; }
  const std::string& error() const { return error_; }
  const std::string& detail() const { return detail_; }
  bool first_launch() const { return Find("import") != nullptr; }

  const Step* Current() const {
    for (const Step& s : steps_)
      if (s.state == State::kRunning) return &s;
    return nullptr;
  }

  void Feed(const std::string& line, double now) {
    if (done_ || failed_) return;
    if (Has(line, "XenonDash : dezippage de ")) {
      PlanImport();
      steps_.insert(steps_.begin(), Make("zip"));
      Begin("zip", now);
    } else if (Has(line, "XenonDash : étape import")) {
      PlanImport();
      Begin("import", now);
    } else if (Has(line, "XenonDash : étape verification")) {
      Plan("check");
      Plan("boot");
      Begin("check", now);
    } else if (Has(line, "XenonDash : étape demarrage")) {
      Plan("boot");
      Begin("boot", now);
      DropPending("boot");
    } else if (Starts(line, "[shaders] ")) {
      FeedShaders(line.substr(10), now);
    } else if (Has(line, "[port] === extract ===")) {
      detail_ = "Extraction de la mise à jour";
    } else if (Has(line, "[port] === assets ===")) {
      detail_ = "Polices, modules et ressources";
    } else if (Has(line, "[port] partition système étendue")) {
      detail_ = "Partition système";
    } else if (Starts(line, "[ngpu] surface Vulkan")) {
      detail_ = "Initialisation de l'affichage";
    } else if (Starts(line, "[hud] noyau")) {
      detail_ = "Chargement du Guide Xbox";
    } else if (Starts(line, "[ngpu] première image présentée")) {
      Finish(now);
    } else if (Starts(line, "[import] ÉCHEC")) {
      const size_t sep = line.find(" : ");
      error_ = sep == std::string::npos ? line.substr(9) : line.substr(sep + 3);
    } else if (Has(line, "Import en échec")) {
      Fail(error_.empty() ? "L'import de la mise à jour a échoué." : error_);
    } else if (Has(line, "XenonDash : échec au lancement")) {
      Fail(error_.empty() ? "Le lancement a échoué." : error_);
    } else if (Starts(line, "XenonDash : dash terminé")) {
      if (Has(line, "code 0")) done_ = true;
      else Fail("Le tableau de bord s'est arrêté pendant son démarrage.");
    }
  }

  // Secondes restantes, toutes étapes confondues.
  double Remaining(double now) const {
    double r = 0;
    for (const Step& s : steps_) {
      if (s.state == State::kRunning) r += StepRemaining(s, now);
      else if (s.state == State::kPending) r += Estimate(s);
    }
    return r;
  }

  // Avancement global 0..1, pondéré par les durées, jamais en recul (le plan peut s'allonger).
  double Fraction(double now) const {
    if (done_) return 1.0;
    double spent = 0, total = 0;
    for (const Step& s : steps_) {
      if (s.state == State::kDone || s.state == State::kFailed) {
        const double d = std::max(s.end - s.start, 0.0);
        spent += d;
        total += d;
      } else if (s.state == State::kRunning) {
        const double e = std::max(now - s.start, 0.0);
        spent += e;
        total += e + StepRemaining(s, now);
      } else {
        total += Estimate(s);
      }
    }
    const double f = total > 0 ? spent / total : 0;
    shown_ = std::max(shown_, std::min(f, 0.99));
    return shown_;
  }

 private:
  std::vector<Step> steps_;
  bool done_ = false, failed_ = false;
  std::string error_, detail_;
  mutable double shown_ = 0;

  static bool Has(const std::string& l, const char* s) { return l.find(s) != std::string::npos; }
  static bool Starts(const std::string& l, const char* s) { return l.rfind(s, 0) == 0; }

  static Step Make(const std::string& id) {
    Step s;
    s.id = id;
    if (s.Shaders()) s.expected = ExpectedShaders(id.substr(3));
    return s;
  }
  const Step* Find(const std::string& id) const {
    for (const Step& s : steps_)
      if (s.id == id) return &s;
    return nullptr;
  }
  Step* Find(const std::string& id) {
    for (Step& s : steps_)
      if (s.id == id) return &s;
    return nullptr;
  }
  // Ajoute l'étape si absente, avant « boot » (toujours dernière).
  void Plan(const std::string& id) {
    if (Find(id)) return;
    auto at = steps_.end();
    if (id != "boot")
      at = std::find_if(steps_.begin(), steps_.end(), [](const Step& s) { return s.id == "boot"; });
    steps_.insert(at, Make(id));
  }
  void PlanImport() {
    for (const char* id : {"import", "sh:dash", "sh:hud", "sh:avatar", "sh:biometric", "boot"}) Plan(id);
  }
  void DropPending(const std::string& keep) {
    std::erase_if(steps_, [&](const Step& s) { return s.state == State::kPending && s.id != keep; });
  }

  void End(Step& s, double now, State state = State::kDone) {
    s.state = state;
    s.end = now;
    const double d = now - s.start;
    if (state != State::kDone || d < 0.05) return;
    if (s.Shaders()) {
      if (s.total >= 20) times.rate = 0.5 * times.rate + 0.5 * d / s.total;
    } else if (double* slot = times.Slot(s.id)) {
      *slot = d;
    }
  }
  void Begin(const std::string& id, double now) {
    for (Step& s : steps_)
      if (s.state == State::kRunning && s.id != id) End(s, now);
    Plan(id);
    Step* s = Find(id);
    if (s->state != State::kRunning) {
      s->state = State::kRunning;
      s->start = now;
    }
    detail_.clear();
  }
  void Finish(double now) {
    for (Step& s : steps_)
      if (s.state == State::kRunning) End(s, now);
    DropPending("");
    done_ = true;
  }
  void Fail(const std::string& why) {
    error_ = why;
    failed_ = true;
  }

  void FeedShaders(const std::string& rest, double now) {
    if (Starts(rest, "à générer :")) {
      Step* cur = nullptr;
      for (Step& s : steps_)
        if (s.state == State::kRunning) cur = &s;
      if (cur && (cur->id == "import" || cur->id == "check")) End(*cur, now);
      std::erase_if(steps_, [](const Step& s) { return s.Shaders() && s.state == State::kPending; });
      std::istringstream list(rest.substr(std::string("à générer :").size()));
      for (std::string part; list >> part;) Plan("sh:" + part);
    } else if (Starts(rest, "traduction ")) {
      int i = 0, n = 0;
      Step* cur = nullptr;
      for (Step& s : steps_)
        if (s.state == State::kRunning && s.Shaders()) cur = &s;
      if (!cur || std::sscanf(rest.c_str() + 11, "%d/%d", &i, &n) != 2 || n <= 0) return;
      if (cur->batch_n && (n != cur->batch_n || i <= cur->batch_i)) cur->base += cur->batch_n;
      cur->batch_i = i;
      cur->batch_n = n;
      cur->done = cur->base + i;
      cur->total = std::max(cur->expected, cur->base + n);
    } else if (Starts(rest, "ÉCHEC ")) {
      for (Step& s : steps_)
        if (s.state == State::kRunning && s.Shaders()) End(s, now, State::kFailed);
    } else {
      const size_t sep = rest.find(" : ");
      if (sep == std::string::npos) return;
      const std::string part = rest.substr(0, sep), what = rest.substr(sep + 3);
      if (part != "dash" && part != "hud" && part != "avatar" && part != "biometric") return;
      const std::string id = "sh:" + part;
      Step* s = Find(id);
      if (Starts(what, "génération depuis")) {
        Begin(id, now);
      } else if (s && Starts(what, "déjà généré")) {
        std::erase_if(steps_, [&](const Step& x) { return x.id == id && x.state == State::kPending; });
      } else if (s && s->state == State::kRunning && Has(what, " shaders dans ")) {
        s->done = s->total;
        End(*s, now);
      }
    }
  }

  double Estimate(const Step& s) const {
    if (s.Shaders()) return std::max(s.total, s.expected) * times.rate;
    if (s.id == "zip") return times.zip;
    if (s.id == "import") return times.import;
    if (s.id == "check") return times.check;
    return times.boot;
  }
  double StepRemaining(const Step& s, double now) const {
    const double elapsed = std::max(now - s.start, 0.0), est = Estimate(s);
    // au-delà de l'estimation sans mesure : « encore un peu », jamais zéro
    const double planned = std::max({est - elapsed, 0.1 * est, 1.0});
    if (!s.Shaders() || s.done < 10 || elapsed < 1.0 || s.total <= 0) return planned;
    const double measured = elapsed * (s.total - s.done) / s.done;
    const double w = std::min(1.0, s.done / (0.3 * s.total));
    return w * measured + (1 - w) * planned;
  }
};

}  // namespace splash
