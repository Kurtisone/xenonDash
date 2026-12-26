// dash - registre des jeux et lancement (voir dash_launch.cpp).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

struct PPCContext;

namespace dash::launch {

// Depuis un fil invité : relance le Dashboard à l'identique après `delay_ms` (superviseur détaché, puis sortie du processus), comptes
// connectés gardés : changement de langue (kernel_xconfig.cpp). `why` : chaîne littérale.
void RestartDashboardLater(const char* why, int delay_ms);

struct Game {
  uint32_t title_id = 0;
  std::string name;
  std::string kind;      // "native" ou "xenia"
  std::string command;   // commande shell complète
  std::string cwd;       // répertoire de travail du jeu (vide = celui du Dashboard)
  bool keep_ld = false;  // conserver LD_LIBRARY_PATH du Dashboard dans l'environnement du jeu
  uint32_t content_type = 0x00004000;  // catégorie dans Games Library (jeu complet par défaut)
  std::string icon;      // icône PNG (<= 16 Ko) ; à défaut celle du GPD/SPA du jeu (`spa`, ou <TitleID>.gpd du profil)
  std::string spa;       // fichier XDBF (.spa/.gpd) d'où tirer l'icône
  bool from_library = false;  // vient de games.auto.toml (bibliothèque), pas de games.toml
  std::string recipe;    // `recipe = "<source>"` : source du jeu (dossier avec default.xex, .xex ou .iso) ; recette games/_generic/
};

// État de la construction d'un jeu par le moteur de recettes (tools/recipe_build.py), pour l'écran de progression.
struct BuildStatus {
  bool active = false;   // une construction est en cours
  bool failed = false;   // la dernière construction a échoué (error)
  uint32_t title_id = 0;
  std::string name, stage, message, error;
  std::string kind;  // cause d'échec : unsupported, unusable, toolchain, timeout, build (texte traduit, dash_i18n)
  int index = 0, total = 0;  // étape courante / nombre d'étapes
  double percent = 0.0;  // 0..100
  double elapsed = 0.0;  // secondes
  std::string log_path;
  // Demandes de suivi (jeu resélectionné pendant sa construction, ou reprise après une relance qui n'est pas le départ) : chaque
  // incrément ouvre une boîte d'état à jour (dash_xam_hud_ui.cpp) ; 0 = aucune.
  int status_seq = 0;
  int fail_seq = 0;  // +1 à chaque échec ou refus : une boîte d'échec par incrément
  int ready_seq = 0;  // +1 à chaque construction réussie : notification « prêt »
};
BuildStatus GetBuildStatus();

// Bibliothèque de jeux (tools/game_library.py) : `init` (1re fois) puis `scan`.
void RescanLibrary(bool wait, int timeout_s = 4);

std::vector<Game> Games();  // relit games.toml à chaque appel
std::optional<Game> Find(uint32_t title_id);
// Plus aucune notion de « jeu dans le lecteur » : la simulation de disque est supprimée (demande utilisateur,
// 2026-11-21) — le lecteur ne réagira qu'à un véritable lecteur optique. Les lancements passent par LaunchGame.
bool LibraryEnabled();
// Ce que le joueur a déjà choisi dans les boîtes (dash_game_options.cpp) avant ce lancement.
struct LaunchChoice {
  bool options_done = false;   // X maintenu : options déjà montrées
  bool play_previous = false;  // jouer la version construite par une version précédente
  bool rebuild = false;        // recompiler
};
bool LaunchGame(const Game& g, LaunchChoice choice = {});  // ne revient pas si le lancement réussit
bool OptionsButtonHeld();                                  // X tenu sur une manette
// Jeu construit par une version précédente des outils, encore jouable tel quel (tools/recipe_build.py launch-info).
struct UpdateInfo {
  std::string rev;                     // version des outils proposée (« Jouer sans recompiler » la retient)
  std::string changes_fr, changes_en;  // changements depuis la construction (games/changements.json)
  bool has_limit = false;              // la version construite connaît la limite d'images
};
std::optional<UpdateInfo> PendingUpdate(const Game& g);
// Lancement demandé par l'interface du Dashboard (hub, « Jouer » de la bibliothèque). Le Dashboard attend un lancement réel : jeu
// lancé, construction, refus ou suivi d'une construction en cours le relancent (sinon hub noir, ou boîte d'erreur de lancement du
// Dashboard en plus de la nôtre). Revient seulement si la relance est impossible (l'appelant renvoie alors une erreur).
void LaunchFromDashboard(const Game& g);

// Éditeur d'avatar (AvatarEditor.xex recompilé, 2e exécutable `avatar`, dashboards/2.0.13604.0/avatar). Chemin de l'exécutable, vide s'il
// est absent : DASH_AVATAR_EXE (diagnostic), sinon `avatar` à côté du Dashboard, sinon le dossier de build voisin
// (2.0.13604.0 -> 2.0.13604.0/avatar, développement).
std::string AvatarEditorExe();
// Lance l'éditeur sous le superviseur (même chemin que LaunchGame : le Dashboard cède la place, puis est relancé à la sortie de
// l'éditeur). Mêmes options que le Dashboard, journal à part (<journal>.avatar). Ne revient pas si le lancement réussit.
bool LaunchAvatarEditor();
// « Kinect ID » (BiometricSetup.xex recompilé, 3e exécutable `biometric`, dashboards/2.0.13604.0/biometric) : mêmes règles que l'éditeur
// d'avatar (DASH_BIOMETRIC_EXE, journal <journal>.biometric), toujours en exécutable séparé.
std::string BiometricSetupExe();
bool LaunchBiometricSetup();
// Dans un titre natif lancé par le superviseur (l'éditeur) : XamLoaderLaunchTitleEx(NULL) = retour au Dashboard (écrit la session,
// quitte le processus).
void SetChildMode(bool on);
// Éditeur d'avatar chargé dans ce processus (défaut, common/src/dash_title_swap.cpp) plutôt que lancé comme exécutable.
bool EditorInProcess();
// Données de lancement du titre suivant (XamLoaderGetLaunchData) : posées dans le chargeur de XAM résident, sans fichier de session.
void SetXamLaunchData(const std::vector<uint8_t>& data);
bool ChildMode();
// Mode titre : XamLoaderLaunchTitleEx de XAM lui-même (Guide, « Exit To Dashboard ») termine le titre (ExTerminateTitleProcess) puis
// charge l'exécutable suivant (XexLoadExecutable). Appelé par le crochet de XexLoadExecutable : renvoie false si le titre n'a pas été
// terminé (chargement normal) ; sinon le processus du titre se termine (retour au Dashboard par le superviseur) et ne revient pas.
bool TitleModeLoadAfterTermination(PPCContext& ctx, uint8_t* base, const std::string& name);
// Second chargement de dash.xex par XAM (XexLoadExecutable) hors mode titre : relance le processus du Dashboard.
void DashboardReload(PPCContext& ctx, uint8_t* base, const std::string& name);
void Init();                     // --dash_launch

}  // namespace dash::launch
