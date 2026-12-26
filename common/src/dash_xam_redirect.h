// xenondash common - redirection des imports XAM du Dashboard vers XAM recompilé (palier E, docs/xam_recompile.md).
//
// Le Dashboard appelle ses imports XAM par `__imp__<Nom>(ctx, base)`. Ces symboles sont, par défaut, le HLE du runtime
// (src/kernel/xam). Chaque import XAM a ici un hook dans l'exécutable : si son nom figure dans DASH_XAM_REDIRECT, le
// hook exécute l'export de même nom de XAM recompilé (module chargé, résolu par ordinal) ; sinon il appelle le HLE.
//
// Usage :
//   DASH_XAM_MODULE=2 DASH_XAM_REDIRECT=XGetLanguage,XamUserGetSigninState ./dash ...
//   DASH_TEST_MSGBOX=<secondes> : après ce délai, appelle XamShowMessageBoxUI depuis un thread titre (test).

#pragma once

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <runtime/hook.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>

#include "dash_xam_runtime.h"

namespace runtime::system {
class KernelState;
class UserModule;
}  // namespace runtime::system
namespace runtime::exec {
class ExportResolver;
}

namespace dash::xamredir {

// Appelée après le chargement de XAM recompilé. Lit DASH_XAM_REDIRECT et résout chaque nom vers l'export du module.
void Configure(runtime::system::KernelState* ks, runtime::exec::ExportResolver* resolver, runtime::system::UserModule* xam);

// Palier G : imports `xam.xex` d'un module recompilé (hud.xex...). Le module définit, pour chaque import XAM, un
// `__imp__<Nom>` masqué (dashboards/<projet>/src/hud_xam_imports.cpp, produit par tools/gen_module_xam_imports.py) qui
// appelle CallModuleImport : l'export de même ordinal de XAM recompilé s'exécute avec le même contexte ; si XAM n'en
// a pas, repli sur le symbole visible de l'exécutable (accroche de common/ ou HLE du runtime).
struct ModuleImport {
  const char* name;
  uint16_t ordinal;
  std::atomic<PPCFunc*> fn{nullptr};  // fonction de XAM recompilé, ou du repli
  std::atomic<bool> guest{false};     // true : XAM recompilé
  std::atomic<uint64_t> calls{0};
};

void CallModuleImport(ModuleImport& imp, PPCContext& ctx, uint8_t* base);
// Import de dash.xex sans accroche (dash_xam_imports.cpp produit) : XAM recompilé en mode profil XAM, sinon HLE.
void CallDashImport(ModuleImport& imp, PPCContext& ctx, uint8_t* base);

// Palier N4 : DASH_PROFILE_MODE=xam (avec DASH_XAM_MODULE). Les profils sont alors ceux de XAM recompilé (création par la fenêtre
// « Create Profile » de createprofile.xex, connexion par signin.xex) et non le profil local du HLE (dash_profile.cpp, dash_user.cpp) :
// aucun profil n'existe au démarrage. Les accroches de profil de common/ passent alors la main à l'export de même nom de XAM.
bool ProfileModeXam();

// Vrai si une scène de XAM est empilée au-dessus du niveau de repos (Guide, boîte, signin...) : pile de scènes de l'état UI
// (0x81BFCAE8 +36) > repos. Repos = 1 au démarrage (la scène de boot de l'app 252 reste empilée, chrome du HUD) ; il tombe à 0
// dès que la pile est vue vide après avoir été non vide : XamAppUnloadStack (signin.xex, sub_901047C0) vide toute la pile,
// scène de boot comprise. Mode titre seulement (via XamSceneShown et XamIsUIActive) : le repos n'est appris qu'aux appels.
bool XamSceneAboveRest(const uint8_t* base);
// Interface de XAM affichée selon XAM lui-même (mot +164, celui de son bouton Guide et de XamIsUIActive ; mode titre : la pile
// ci-dessus), depuis n'importe quel fil de l'hôte ; faux tant que XAM n'est pas chargé, et pour la boîte d'erreur de démarrage
// (jamais montrée). Partagé par le compositeur du HUD, le portier des entrées et le bouton Guide.
bool XamSceneShown();

// Ferme toutes les scènes de XAM (XamAppUnloadStack(1)). Fil invité seulement.
bool CloseXamScenes();

// Boîte d'erreur de démarrage que XAM fait afficher faute de ProcessDump.Xex (« Disque non reconnu » / « Unrecognized
// Disc » / « Game Error » selon langue et démarrage) : signalée par xam_hud_trace.cpp à sa cause, donc sans dépendre du
// texte. Tant qu'elle est ouverte le compositeur du HUD n'affiche rien et le HUD reçoit un A.
void NoteBootErrorBox();
bool BootErrorBoxPending(const uint8_t* base);
bool BootErrorBoxPending();
bool BootErrorBoxSeen();  // XAM l'a posée (elle l'est peu après sa liaison)

// Vrai quand les notifications du titre sont celles de XAM recompilé (écouteurs, XNotifyGetNext, diffusions) : mode titre, ou mode
// profil XAM.
bool XamNotifications();

// Navigation demandée au Dashboard par XAM (XNotifyBroadcast 0x80040016) : vrai jusqu'à la relecture suivante des données de
// lancement (XamLoaderGetLaunchData), que XAM a dans l'état de son chargeur. Un seul exemplaire, dans dash : un drapeau défini
// dans un en-tête était dupliqué entre dash et libdash_xam.so (calibration audio du Tuner : retour au menu).
extern std::atomic<bool> g_xam_navigate_pending;
void MarkXamNavigate();

// Diffusion d'une notification par l'hôte, vers les écouteurs en service : XNotifyBroadcast de XAM recompilé (depuis un fil invité
// dédié, après la liaison de XAM ; l'appelant n'attend pas) ou le runtime.
void Notify(uint32_t id, uint32_t param);

// Attend la liaison de XAM recompilé (15 s au plus). Faux s'il n'est toujours pas lié.
bool WaitXam();

// Exécute l'export `name` de XAM recompilé avec le contexte `ctx`. Faux (rien d'exécuté) si XAM n'est pas chargé ou n'a pas cet export.
bool CallXamExport(const char* name, PPCContext& ctx, uint8_t* base);

// Données de lancement. L'hôte (session, éditeur d'avatar) les écrit dans le module XAM du runtime : Push les dépose une fois dans
// le chargeur de XAM recompilé. Read les relit chez lui (faux : aucune). Fil invité seulement.
void PushHostLaunchData(PPCContext& ctx, uint8_t* base);
bool ReadXamLaunchData(PPCContext& ctx, uint8_t* base, std::vector<uint8_t>& out);

// Mode titre (dash::xamrt::TitleMode) : import `name` du titre servi par XAM recompilé, après l'attente de sa liaison ; sans export,
// refus journalisé (E_FAIL), jamais le HLE du runtime. Rend toujours vrai (l'appel est traité).
bool CallTitleExport(const char* name, PPCContext& ctx, uint8_t* base);

// Mode titre : XexGetProcedureAddress(module, ordinal ou nom, &adresse) appelé par le TITRE sur le module xam.xex du noyau : l'adresse
// rendue est celle de l'export de XAM recompilé (comme ses imports, routés par CallModuleImport), pas le relais HLE du runtime. Vrai si
// l'appel est traité (r3 = 0, adresse écrite) ; faux : le noyau du runtime le traite (autre module, appelant XAM, export absent).
bool TitleXamProcedureAddress(PPCContext& ctx, uint8_t* base);

// Titre système lié au NUI (BiometricSetup.xex) : ses messages XMsg à l'application 0xFE (services NUI de XAM : identité, trames,
// réglages) vont à XAM recompilé. Le Dashboard n'en a pas besoin : dashnui.xex, module, appelle déjà XAM directement.
void RouteNuiMessagesToXam();

// Chaîne UTF-16 big-endian dans le tas système invité ; renvoie son adresse invitée (0 si le noyau n'est pas prêt).
uint32_t PutWide(const char16_t* s);

// Palier N5 : boîte de message Xbox du HUD de XAM (XamShowMessageBoxUI redirigé vers XAM recompilé), appelée depuis
// l'hôte — socle de dash_xam_hud_ui.cpp (progression de construction). À appeler depuis un thread invité (XHostThread) :
// la fonction invité lit le 9e argument sur la pile de l'appelant. Faux si XAM n'est pas chargé/redirigé ou si la
// requête est refusée. `wait_ms` > 0 : attend la fermeture (borne) et écrit le bouton choisi dans *choice si non nul
// (0xFFFFFFFF = aucun). Le rendu est celui du HUD natif (palier N2), par-dessus le Dashboard.
// `x_label` non nul : légende X à côté de « A » et « B » (src_xam_patch/xam_box_legend.cpp) ; X ferme la boîte et donne
// *choice = kChoiceX.
constexpr uint32_t kChoiceX = 0xFFFFFFFEu;
bool ShowXamMessageBox(const char16_t* title, const char16_t* text, const char16_t* const* buttons, size_t button_count,
                       uint32_t active_button, uint32_t flags, uint32_t* choice, int wait_ms,
                       const char16_t* x_label = nullptr);

// Pour XAM recompilé, à la création d'une boîte (titre invité, UTF-16BE) : libellé X à poser si c'est la boîte de l'hôte qui le
// demande, vide sinon.
std::u16string TakeBoxXLabel(const uint8_t* title);

// Referme sans l'afficher la prochaine XamShowMessageBoxUI que le Dashboard demande sur ce fil (5 s au plus) : boîte
// d'erreur qui suit un « Play Game » dont le jeu part en construction (dash_library.cpp).
void DismissNextMessageBox();

// Guide de la console : XamShowGuideUI (ordinal 772) de XAM recompilé, appelé depuis l'hôte — c'est ce que le
// bouton Guide doit ouvrir, pas une lame dessinée par le titre. À appeler depuis un thread invité (XHostThread),
// comme ShowXamMessageBox. `wait_ms` > 0 : attend la fermeture (borne). Faux si XAM n'est pas chargé/redirigé ou si
// l'appel est refusé ; le journal dit alors lequel des deux.
bool ShowXamGuide(uint32_t user_index, int wait_ms);

// Notification Xbox (toast) : XNotifyQueueUI de XAM recompilé, non bloquante. À appeler depuis un thread invité
// (XHostThread). Faux si XAM n'est pas chargé/redirigé ou si XAM refuse (r3 != 0).
bool ShowXamToast(const char16_t* text);

// XUID (masque 3) de l'utilisateur `user` (0 à 3) connecté dans XAM recompilé, 0 si l'emplacement est vide. Appel invité : `ctx` est le
// contexte de l'appelant (sa pile sert de tampon).
uint64_t UserXuid(const PPCContext& ctx, uint8_t* base, uint32_t user);

// Familles dont les données sont tenues par XAM recompilé en mode profil XAM (et toujours en mode titre) : le contenu et le
// stockage, les succès, jeux joués et images.
bool ContentViaXam();
bool GamesViaXam();

}  // namespace dash::xamredir

// Accroche d'une de ces familles : exécute l'export de XAM recompilé quand `family` est vraie, après la liaison de XAM (une poignée
// créée par le runtime avant elle ne serait pas lisible par XAM). À placer en tête du corps d'une accroche brute.
#define DASH_XAM_FAMILY(family, name)                                                                   \
  DASH_XAM_TITLE(name);                                                                                 \
  if (dash::xamredir::family() && dash::xamredir::WaitXam() && dash::xamredir::CallXamExport(#name, ctx, base)) return

// Idem pour une accroche typée.
#define DASH_XAM_FAMILY_HOOK(family, name, function)                                                    \
  extern "C" RT_FUNC(__imp__##name) {                                                                  \
    DASH_XAM_FAMILY(family, name);                                                                      \
    runtime::ppc::HostToGuestFunction<function>(ctx, base);                                                 \
  }

// Accroche typée (comme RT_HOOK) qui, en mode profil XAM, exécute l'export de XAM recompilé de même nom.
#define DASH_XAM_FWD_HOOK(name, function)                                                               \
  extern "C" RT_FUNC(__imp__##name) {                                                                  \
    if (dash::xamrt::TitleMode() && dash::xamredir::CallTitleExport(#name, ctx, base)) return;         \
    if (dash::xamredir::ProfileModeXam() && dash::xamredir::CallXamExport(#name, ctx, base)) return;   \
    runtime::ppc::HostToGuestFunction<function>(ctx, base);                                                \
  }

// Idem pour une accroche brute : à placer en tête du corps.
#define DASH_XAM_FWD(name)                                                                              \
  if (dash::xamrt::TitleMode() && dash::xamredir::CallTitleExport(#name, ctx, base)) return;             \
  if (dash::xamredir::ProfileModeXam() && dash::xamredir::CallXamExport(#name, ctx, base)) return

// Accroche du Dashboard (comportement propre au Dashboard, HLE) qu'un TITRE hébergeant XAM ne doit pas voir : en mode titre l'import va
// à XAM recompilé (CallTitleExport). À placer en tête du corps d'une accroche brute.
#define DASH_XAM_TITLE(name) \
  if (dash::xamrt::TitleMode() && dash::xamredir::CallTitleExport(#name, ctx, base)) return

// Idem pour une accroche typée (RT_HOOK(__imp__<name>, function)).
#define DASH_XAM_TITLE_HOOK(name, function)                                                             \
  extern "C" RT_FUNC(__imp__##name) {                                                                  \
    if (dash::xamrt::TitleMode() && dash::xamredir::CallTitleExport(#name, ctx, base)) return;         \
    runtime::ppc::HostToGuestFunction<function>(ctx, base);                                                \
  }
