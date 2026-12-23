// xenondash common - redirection des imports XAM du Dashboard vers XAM recompilé (voir dash_xam_redirect.h).

#include "dash_launch.h"
#include "dash_session.h"
#include "dash_xam_redirect.h"
#include "dash_xam_runtime.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <condition_variable>
#if !defined(_WIN32)
#include <dlfcn.h>
#endif
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include <fmt/format.h>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/runtime.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xam/user_profile.h>
#include <runtime/system/xex_module.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xthread.h>
#include <runtime/types.h>

extern "C" void __imp__XMsgStartIORequest(PPCContext& __restrict ctx, uint8_t* base);  // import des titres, défini plus bas

namespace dash::kinect_hle {
bool SensorPresent();               // common/src/kernel_kinect.cpp : capteur Kinect réel présent et utilisable
bool WaitXamReady(int timeout_ms);  // idem : attend l'état « prêt » (12) de la machine d'état du capteur de XAM
}

namespace dash {
long VdSwapCount() __attribute__((weak));  // common/src/xam_kernel_stubs.cpp : presentations (VdSwap) depuis le lancement
}

namespace ngpu {
// Vrai tant que le HUD de XAM (boite de message, clavier...) a quelque chose a montrer (native_gpu/src/hud_front.cpp, palier N2) ;
// symbole faible : absent des executables sans rendu natif du HUD.
bool HudActive() __attribute__((weak));
}  // namespace ngpu

namespace dash::xamredir {

// Chaîne UTF-16 big-endian dans le tas système invité ; renvoie son adresse invitée (0 si le noyau n'est pas prêt).
uint32_t PutWide(const char16_t* s) {
  const size_t n = std::char_traits<char16_t>::length(s) + 1;  // avec le zéro final
  const uint32_t a = RT_KERNEL_MEMORY()->SystemHeapAlloc(static_cast<uint32_t>(n * 2));
  auto* dst = reinterpret_cast<uint16_t*>(RT_KERNEL_MEMORY()->virtual_membase() + a);
  for (size_t i = 0; i < n; ++i) dst[i] = __builtin_bswap16(static_cast<uint16_t>(s[i]));
  return a;
}

namespace {

// Un import : nom sans préfixe, HLE du runtime (résolu à la demande), export de XAM recompilé (si redirigé).
struct Slot {
  explicit Slot(const char* n);

  const char* name;
  std::atomic<PPCFunc*> hle{nullptr};
  std::atomic<PPCFunc*> guest{nullptr};
  std::atomic<uint32_t> guest_addr{0};
  std::atomic<uint64_t> calls{0};
};

std::vector<Slot*>& Slots() {
  static std::vector<Slot*> slots;
  return slots;
}

Slot::Slot(const char* n) : name(n) { Slots().push_back(this); }

Slot* FindSlot(std::string_view name) {
  for (Slot* s : Slots()) {
    if (name == s->name) return s;
  }
  return nullptr;
}

// HLE du runtime pour `sym` (ex. __imp__XGetLanguage). Sous Linux, la bibliothèque du runtime référence ses propres exports
// par la GOT : sa table de registre (runtime::ppc::FindPPCFuncByName) pointe alors sur le hook de l'exécutable (interposition
// ELF), et le repli s'appellerait lui-même. dlsym(RTLD_NEXT) depuis l'exécutable renvoie la définition suivante, celle
// du runtime. Sous Windows, les DLL ne s'interposent pas : la table de registre suffit.
PPCFunc* FindHle(const std::string& sym) {
#if defined(_WIN32)
  return runtime::ppc::FindPPCFuncByName(sym.c_str());
#else
  return reinterpret_cast<PPCFunc*>(dlsym(RTLD_NEXT, sym.c_str()));
#endif
}

void DispatchImpl(Slot& s, PPCContext& ctx, uint8_t* base);
void SyncHleProfileWithXam(const PPCContext& ctx, uint8_t* base, uint64_t wanted);
// Posé par XamProfileCreate (createprofile.xex), consommé à l'alignement sur le nouveau compte.
std::atomic<bool> g_profile_created{false};
void SyncHleAvatarManifest(const PPCContext& ctx, uint8_t* base);
void NoteAvatarManifestChanged(uint32_t hr);
std::atomic<int> g_manifest_refresh{0};  // lectures du manifeste restant à tenter après XamAvatarSetManifest
std::atomic<runtime::system::KernelState*> g_ks{nullptr};

// Exécute l'import : XAM recompilé si redirigé, sinon le HLE du runtime (même fonction que sans ce fichier).
// Trace : première exécution de chaque import (voie et compteur), puis tous les 1000 appels.
void Dispatch(Slot& s, PPCContext& ctx, uint8_t* base) {
  // Entrees : tant que le HUD est affiche (et jusqu'au relachement de tous les boutons ensuite), le Dashboard ne recoit plus rien, comme un
  // titre sous une interface systeme (sinon l'appui qui ferme la boite declenche aussi une action du Dashboard).
  static std::atomic<bool> wait_release{false};
  const bool is_state = std::string_view(s.name) == "XamInputGetState";
  const bool is_key = std::string_view(s.name) == "XamInputGetKeystrokeEx";
  if ((is_state || is_key) && ngpu::HudActive) {
    // Scene XAM ouverte = overlay visible ET masque « interfaces systeme actives » de XAM non nul (0x81BFCAE8 +0 : le portier
    // sub_8189F0D0 refuse toute ouverture tant qu'il est non nul, cf. ShowXamGuide). Le chrome permanent du HUD rend l'overlay
    // visible au repos : la visibilite seule ne suffit pas (mesure du 2026-11-22).
    // Même critère que le compositeur (hud_front.cpp, PublishOverlay) : masque +0 non nul (ouverture) ou pile de scènes +36
    // au-dessus du repos (XamSceneAboveRest : Guide ou boîte empilé sur la scène de boot ; le masque retombe à 0 Guide affiché).
    const uint32_t ui_mask = __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + 0x81BFCAE8u));
    const bool visible = ngpu::HudActive();
    const bool hud = visible && (ui_mask != 0 || XamSceneAboveRest(base));
    if (hud) wait_release.store(true);
    if (std::getenv("DASH_HUD_INPUT_LOG")) {
      static std::atomic<int> prev{-1};
      const int now = (hud ? 1 : 0) | (wait_release.load() ? 2 : 0);
      if (prev.exchange(now) != now)
        std::fprintf(stderr, "[hud] entrees %s (overlay visible=%d masque UI=%08X attente relachement=%d, via %s)\n",
                     (now & 3) ? "CAPTEES" : "libres", int(visible), ui_mask, int(wait_release.load()), s.name);
    }
    if (hud || wait_release.load()) {
      if (is_key) {
        if (hud) {
          // La file de frappes du HLE (pilote clavier du runtime, jusqu'à 256 frappes) est vidée et jetée : XAM lit ses touches par
          // xinputd, pas par cette file. Laissées en attente, les frappes faites dans le Guide étaient livrées au Dashboard à sa
          // fermeture, dès que la première frappe relâchée levait l'attente : le A qui connecte le profil ouvrait ensuite la tuile
          // sélectionnée (System Settings, Getting Started ; mesure du 2026-11-25).
          const uint64_t user = ctx.r3.u64, flags = ctx.r4.u64, out = ctx.r5.u64;
          for (int i = 0; i < 256; ++i) {
            ctx.r3.u64 = user;
            ctx.r4.u64 = flags;
            ctx.r5.u64 = out;
            DispatchImpl(s, ctx, base);
            if (ctx.r3.u32 != 0) break;  // ERROR_EMPTY (ou manette absente) : file vide
          }
          if (out) std::memset(base + uint32_t(out), 0, 8);  // X_INPUT_KEYSTROKE : rien de lisible pour le Dashboard
          ctx.r3.u64 = 0x10D2;  // ERROR_EMPTY
          return;
        }
        // Apres la scene : la file de frappes du Dashboard est lue mais jetee jusqu'au relachement (KEYUP) ou file vide. Sans ce
        // chemin, l'attente ne se levait que par XamInputGetState, que le hub n'appelle presque pas : le hub restait sourd.
        DispatchImpl(s, ctx, base);
        const uint32_t out = ctx.r5.u32;  // XamInputGetKeystrokeEx(r3 = &utilisateur, r4 = drapeaux, r5 = X_INPUT_KEYSTROKE*)
        const bool empty = ctx.r3.u32 != 0;
        const bool keyup = !empty && out && (((base[out + 4] << 8) | base[out + 5]) & 0x0002);
        if (empty || keyup) wait_release.store(false);
        ctx.r3.u64 = 0x10D2;
        return;
      }
      const uint32_t out = ctx.r4.u32;
      DispatchImpl(s, ctx, base);  // le HLE remplit l'etat ; on le garde pour detecter le relachement
      if (out && ctx.r3.u32 == 0) {
        uint8_t* st = base + out;
        bool down = false;
        down = st[4] || st[5] || st[6] > 30 || st[7] > 30;  // boutons et gachettes (les sticks, qui derivent, ne comptent pas)
        if (!down && !hud) wait_release.store(false);
        std::memset(st + 4, 0, 12);
      }
      return;
    }
  }
  // Connexion/déconnexion d'un utilisateur dans XAM recompilé : XAM diffuse XN_SYS_SIGNINCHANGED dans ses propres files de
  // notification ; le Dashboard écoute celles du HLE (XamNotifyCreateListener/XNotifyGetNext du runtime). La notification est donc
  // rediffusée côté HLE quand l'état de connexion d'un utilisateur change (palier N4, mode profil XAM).
  // Diagnostic : XAM interroge XamUserGetXUID en boucle (1000+ appels mesures le 2026-11-20) quand
  // aucun profil n'existe : il attend un XUID qui ne vient jamais. On journalise la valeur rendue.
  if (std::string_view(s.name) == "XamUserGetXUID") {
    // Mesure du 2026-11-20 : XAM enumere normalement les 4 utilisateurs (index 0..3) a chaque
    // rafraichissement de session. Le 0x80070525 observe dans les journaux precedents etait le r3
    // APRES l'appel (statut d'erreur rendu), pas l'argument — d'ou une fausse piste de « boucle ».
    const uint32_t index_avant = static_cast<uint32_t>(ctx.r3.u32);
    DispatchImpl(s, ctx, base);
    static std::atomic<int> _n{0};
    const int n = ++_n;
    if (n <= 8 || n % 5000 == 0)
      RTLOG_INFO("[xuid] GetXUID(index={} mask={}) -> 0x{:08X} (appel {})",
                  index_avant, static_cast<uint32_t>(ctx.r4.u32),
                  static_cast<uint32_t>(ctx.r3.u64), n);
    return;
  }
  // Journal ciblé (une ligne par appel, rares) : « Profile » du menu principal (sub_923190D8 du Dashboard) demande la carte de joueur
  // à XAM ; si l'éditeur de profil ne s'ouvre pas chez l'utilisateur, la ligne dit si le Dashboard a bien appelé et ce que XAM a rendu.
  if (std::string_view(s.name) == "XamShowGamerCardUIForXUID" && s.guest.load()) {
    const uint32_t user = ctx.r3.u32;
    const uint64_t xuid = ctx.r4.u64;
    DispatchImpl(s, ctx, base);
    RTLOG_INFO("[xamredir] XamShowGamerCardUIForXUID(utilisateur {}, xuid {:016X}) -> 0x{:08X}", user, xuid, ctx.r3.u32);
    return;
  }
  if (std::string_view(s.name) == "XamUserGetSigninState" && s.guest.load()) {
    static std::atomic<int> last[4] = {-1, -1, -1, -1};
    const uint32_t user = ctx.r3.u32;
    DispatchImpl(s, ctx, base);
    if (user < 4) {
      const int state = static_cast<int>(ctx.r3.u32);
      const int before = last[user].exchange(state);
      if (before != -1 && before != state) {
        uint32_t mask = 0;
        for (uint32_t i = 0; i < 4; ++i) mask |= (last[i].load() > 0 ? 1u : 0u) << i;
        RTLOG_INFO("[xamredir] état de connexion de l'utilisateur {} : {} -> {} : masque {:X}{}", user,
                    before, state, mask, XamNotifications() ? " (diffusé par XAM)" : " : XN_SYS_SIGNINCHANGED rediffusé");
        if (auto* ks = g_ks.load(); ks && !XamNotifications())
          ks->BroadcastNotification(runtime::system::XNotificationID(0x0000000A), mask);
      }
    }
    return;
  }
  // Mode profil XAM, réglages de profil servis par le HLE (seulement si DASH_XAM_NOREDIRECT retire ces deux imports : par défaut, XAM
  // les sert) : le Dashboard les demande pour le XUID du compte connecté dans XAM recompilé. Le HLE refusait ce XUID (le sien est celui de
  // l'utilisateur fixe du runtime) : X_E_NO_SUCH_USER, carte joueur vide (ni gamertag ni avatar, « 0 » au lieu du Gamerscore).
  // On aligne donc l'identité du profil HLE sur le compte connecté (XUID et gamertag lus dans XAM) avant de servir la requête.
  if (ProfileModeXam() && !s.guest.load() &&
      (std::string_view(s.name) == "XamUserReadProfileSettings" || std::string_view(s.name) == "XamUserReadProfileSettingsEx")) {
    const uint32_t xuid_count = ctx.r5.u32, xuids = ctx.r6.u32, count = ctx.r7.u32, ids = ctx.r8.u32;
    const uint64_t wanted = (xuid_count && xuids) ? __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + xuids)) : 0;
    SyncHleProfileWithXam(ctx, base, wanted);
    // Le hub lit le manifeste d'avatar du profil par ce réglage (0x63E80044, avec la carte joueur) : on le donne au HLE depuis XAM.
    if (ids && count < 64)
      for (uint32_t i = 0; i < count; ++i)
        if (__builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ids + 4 * i)) == 0x63E80044u) {
          SyncHleAvatarManifest(ctx, base);
          break;
        }
    DispatchImpl(s, ctx, base);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) < 4)
      RTLOG_INFO("[xamredir] {}(xuid {:016X}) par HLE -> 0x{:08X}", s.name, wanted, ctx.r3.u32);
    // DASH_TRACE_SETTINGS=1 : identifiants des réglages demandés (ex. 0x63E80044, manifeste d'avatar du profil).
    if (std::getenv("DASH_TRACE_SETTINGS") && ids && count && count < 64) {
      std::string list;
      for (uint32_t i = 0; i < count; ++i)
        list += fmt::format(" {:08X}", __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ids + 4 * i)));
      RTLOG_INFO("[xamredir] {} : réglages{}", s.name, list);
    }
    return;
  }
  DispatchImpl(s, ctx, base);
}

// XUID (masque 3 : hors ligne ou en ligne) de l'utilisateur `user` dans XAM recompilé, 0 si l'emplacement est vide. Appel invité,
// tampon pris sous la pile de l'appelant.
uint64_t XamXuidOfUser(const PPCContext& ctx, uint8_t* base, uint32_t user) {
  const uint32_t xuid_buf = ctx.r1.u32 - 0x40;  // entre la pile de l'appelant et celle de l'appel (tmp.r1)
  PPCContext tmp = ctx;
  tmp.r1.u64 = ctx.r1.u32 - 0x400;
  std::memset(base + xuid_buf, 0, 8);
  tmp.r3.u64 = user;
  tmp.r4.u64 = 3;
  tmp.r5.u64 = xuid_buf;
  if (!CallXamExport("XamUserGetXUID", tmp, base) || tmp.r3.u32 != 0) return 0;
  return __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + xuid_buf));
}

// Emplacement (0 à 3) du compte connecté dans XAM recompilé : celui de XUID `xuid`, ou le premier occupé si `xuid` = 0 ; -1 sinon.
// Le profil HLE est unique, mais le compte peut être connecté à n'importe quel emplacement : celui de sa manette (mesure du Steam
// Deck du 2026-11-27, seconde manette, emplacement 1 : XamAvatarGetManifestLocalUser(0) -> 0x80070525, avatar choisi jamais
// donné au hub).
int XamUserIndex(const PPCContext& ctx, uint8_t* base, uint64_t xuid, uint64_t* found = nullptr) {
  for (uint32_t user = 0; user < 4; ++user) {
    const uint64_t x = XamXuidOfUser(ctx, base, user);
    if (x && (!xuid || x == xuid)) {
      if (found) *found = x;
      return static_cast<int>(user);
    }
  }
  return -1;
}

// Lit dans XAM recompilé le XUID et le gamertag du compte connecté (`wanted`, sinon le premier emplacement occupé ; appels invités,
// tampons pris sous la pile de l'appelant) et les donne au profil HLE. Un XUID étranger aux comptes connectés n'est pas adopté.
void SyncHleProfileWithXam(const PPCContext& ctx, uint8_t* base, uint64_t wanted) {
  runtime::system::KernelState* ks = g_ks.load();
  auto* profile = ks ? ks->user_profile() : nullptr;
  if (!profile) return;
  const uint32_t sp = ctx.r1.u32;
  const uint32_t tag_buf = sp - 0x80;
  uint64_t xuid = 0;
  const int user = XamUserIndex(ctx, base, wanted, &xuid);
  if (user < 0 || xuid == profile->xuid()) return;
  std::memset(base + tag_buf, 0, 32);
  PPCContext tmp = ctx;
  tmp.r1.u64 = sp - 0x400;
  tmp.r3.u64 = static_cast<uint32_t>(user);
  tmp.r4.u64 = tag_buf;
  tmp.r5.u64 = 16;
  std::string gamertag;
  if (CallXamExport("XamUserGetGamerTag", tmp, base) && tmp.r3.u32 == 0) {
    for (uint32_t i = 0; i < 15; ++i) {
      const uint16_t c = static_cast<uint16_t>(base[tag_buf + 2 * i] << 8 | base[tag_buf + 2 * i + 1]);
      if (!c) break;
      gamertag += c < 0x80 ? static_cast<char>(c) : '?';
    }
  }
  RTLOG_INFO("[xamredir] profil HLE aligné sur le compte XAM connecté (emplacement {}) : XUID {:016X} -> {:016X}, gamertag '{}'",
              user, profile->xuid(), xuid, gamertag);
  // Changement de compte sur le même emplacement (Switch Profile) : l'état de connexion reste « connecté », la rediffusion de
  // XamUserGetSigninState ne part pas. Les XUID des profils de XAM commencent par 0xE (celui du HLE au démarrage, non).
  const bool switched = (profile->xuid() >> 60) == 0xE;
  profile->SetIdentity(xuid, gamertag);
  if (switched && !XamNotifications()) {
    RTLOG_INFO("[xamredir] compte changé sur l'emplacement {} : XN_SYS_SIGNINCHANGED rediffusé", user);
    ks->BroadcastNotification(runtime::system::XNotificationID(0x0000000A), 1u << user);
  }
  // Le Dashboard n'énumère le stockage qu'au démarrage et ne relit la liste que sur XN_SYS_STORAGEDEVICESCHANGED (0xB, mesuré
  // au banc ; 0xA, 0xE et 0x02000007 sans effet) ; la diffusion de XAM recompilé n'atteint pas ses écouteurs.
  if (g_profile_created.exchange(false)) {
    RTLOG_INFO("[xamredir] profil créé : XN_SYS_STORAGEDEVICESCHANGED diffusé (liste du stockage)");
    Notify(0x0000000B, 0);
  }
}

// Manifeste d'avatar (réglage 0x63E80044, 1000 octets) du compte connecté dans XAM recompilé, lu par XamAvatarGetManifestLocalUser
// (XAM le lit dans le GPD du profil, écrit par XamAvatarSetManifest) et donné au profil HLE. Sans lui, le HLE ne connaît pas ce
// réglage et le hub dessine la silhouette grise par défaut. Une fois par XUID ; rien n'est donné si XAM échoue ou si le manifeste
// est vide (profil sans avatar : le Dashboard ouvre alors le choix d'avatar).
void SyncHleAvatarManifest(const PPCContext& ctx, uint8_t* base) {
  constexpr uint32_t kSetting = 0x63E80044u, kSize = 1000;
  runtime::system::KernelState* ks = g_ks.load();
  auto* profile = ks ? ks->user_profile() : nullptr;
  if (!profile || !profile->xuid()) return;
  static std::mutex mu;
  static uint64_t synced = 0;
  std::lock_guard<std::mutex> lock(mu);
  const bool refresh = g_manifest_refresh.load() > 0;  // XamAvatarSetManifest vient de réussir : relire jusqu'à voir le nouveau
  if (synced == profile->xuid() && !refresh) return;
  const int user = XamUserIndex(ctx, base, profile->xuid());  // emplacement du compte dont le HLE a le XUID
  if (user < 0) {
    if (refresh) g_manifest_refresh.fetch_sub(1);
    return;
  }
  const uint32_t buf = RT_KERNEL_MEMORY()->SystemHeapAlloc(kSize);
  if (!buf) return;
  std::memset(base + buf, 0, kSize);
  PPCContext tmp = ctx;
  tmp.r1.u64 = ctx.r1.u32 - 0x400;
  tmp.r3.u64 = static_cast<uint32_t>(user);
  tmp.r4.u64 = buf;
  tmp.r5.u64 = 0;  // sans OVERLAPPED : appel synchrone
  const bool called = CallXamExport("XamAvatarGetManifestLocalUser", tmp, base);
  const uint32_t hr = tmp.r3.u32;
  std::vector<uint8_t> manifest(base + buf, base + buf + kSize);
  RT_KERNEL_MEMORY()->SystemHeapFree(buf);
  const bool empty = std::all_of(manifest.begin(), manifest.end(), [](uint8_t b) { return b == 0; });
  std::string head;
  for (int i = 0; i < 16; ++i) head += fmt::format("{:02X}", manifest[i]);
  RTLOG_INFO("[avatar] manifeste du profil {:016X} (emplacement {}) : XamAvatarGetManifestLocalUser -> 0x{:08X}{} ; {} ; début {}",
              profile->xuid(), user, hr, called ? "" : " (export absent)", empty ? "vide" : "donné au HLE (réglage 0x63E80044)", head);
  synced = profile->xuid();
  static std::vector<uint8_t> given;  // dernier manifeste donné au HLE
  if (!called || hr != 0 || empty || (refresh && manifest == given)) {
    if (refresh) g_manifest_refresh.fetch_sub(1);  // pas encore écrit : nouvelle tentative à la prochaine lecture (bornée)
    return;
  }
  profile->AddSetting(std::make_unique<runtime::system::xam::UserProfile::BinarySetting>(kSetting, manifest));
  given = manifest;
  if (refresh) g_manifest_refresh.store(0);
}

void NoteAvatarManifestChanged(uint32_t hr) {
  if (static_cast<int32_t>(hr) < 0) return;
  g_manifest_refresh.store(20);
  // Les notifications de XAM recompilé n'atteignent pas l'écouteur du Dashboard (même cause que XN_SYS_SIGNINCHANGED plus haut) :
  // XN_SYS_PROFILESETTINGCHANGED (0xE), utilisateur 0, pour que le hub relise le manifeste.
  if (auto* ks = g_ks.load(); ks && !XamNotifications()) {
    ks->BroadcastNotification(runtime::system::XNotificationID(0x0000000E), 1);
  }
}

bool WaitConfiguredForTitle(uint32_t lr);
void RefuseTitleImport(const char* name, PPCContext& ctx);

// Trame de squelettes du Kinect vue par dash.xex (sub_9216F930 : XamNuiSkeletonScoreUpdate(trame, …), r3 = copie de la trame de
// NuiSkeletonGetNextFrame). Disposition lue dans XAM (sub_81B3F7F0, cœur de XamNuiSkeletonScoreUpdate) : 6 squelettes de 448 octets
// à partir de +0x30, état de suivi en +0 (2 = suivi ; 0 non suivi, 1 position seule), identifiant de suivi en +4. Les mots +8/+12
// sont journalisés bruts (numéro et drapeaux supposés, non vérifiés). Journal toujours actif et borné : la première trame, puis à chaque changement
// du nombre de squelettes suivis (64 lignes au plus), et toutes les 60 s. La vue Kinect du menu (cadre en bas à droite) et le panneau
// caméra du Kinect Tuner ne montrent que les joueurs suivis : ce journal dit si le capteur réel en suit un (Steam Deck, 1er/12).
// Seuil d'un trait du coucou (dashnui sub_9E6E96F8) : un trait (sub_9E6E9240) est compté quand la main va dans le même sens
// horizontal pendant [9E7F9D78] = 3.0 trames de squelette de suite (compteur +440, remis à 1 au changement de sens) ; réglé pour
// 30 trames/s (~100 ms de mouvement). dashnui soumet une étape GPU par image de dash et en compte 4 par trame (mesuré, banc 5/12) :
// 15 trames/s au plus à 60 i/s (Deck : 9-13/s) → un trait de coucou (2-3 trames) n'atteint plus 3. Seuil ramené à la même durée :
// ceil(3 × cadence / 30), au moins 2. DASH_NUI_WAVE_FRAMES=n : seuil fixe ; =0 : valeur d'origine.
void AdaptWaveStroke(double frames_per_s, uint8_t* base) {
  constexpr uint32_t kStrokeFrames = 0x9E7F9D78;  // flottant de dashnui, lu par fctiwz
  static const int forced = [] { const char* e = std::getenv("DASH_NUI_WAVE_FRAMES"); return e ? std::atoi(e) : -1; }();
  if (forced == 0 || frames_per_s <= 0.5) return;
  auto* cell = reinterpret_cast<uint32_t*>(base + kStrokeFrames);
  uint32_t bits = __builtin_bswap32(*cell);
  float current;
  std::memcpy(&current, &bits, 4);
  static float original = 0.0f;
  if (original == 0.0f) {
    if (current != 3.0f) {  // dashnui absent ou autre version : rien
      static bool warned = false;
      if (!warned) RTLOG_WARN("[nui] seuil du trait de coucou [{:08X}] = {} (3 attendu) : non adapté", kStrokeFrames, current);
      warned = true;
      return;
    }
    original = current;
  }
  const float wanted = forced > 0 ? float(forced) : std::max(2.0f, std::min(original, std::ceil(float(original * frames_per_s / 30.0))));
  if (wanted == current) return;
  std::memcpy(&bits, &wanted, 4);
  *cell = __builtin_bswap32(bits);
  RTLOG_INFO("[nui] seuil du trait de coucou : {} -> {} trames ({:.1f} trames/s ; 3 à 30/s)", current, wanted, frames_per_s);
}

void LogSkeletonFrame(uint32_t frame, uint8_t* base) {
  if (!frame) return;
  static std::mutex mu;
  static int last_tracked = -1, lines = 0;
  static int64_t last_ms = 0;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  auto rd = [base](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + a)); };
  int tracked = 0, positioned = 0;
  std::string states;
  for (uint32_t i = 0; i < 6; ++i) {
    const uint32_t st = rd(frame + 0x30 + 448 * i);
    tracked += st == 2;
    positioned += st == 1;
    states += fmt::format("{}{}/{:X}", i ? " " : "", st, rd(frame + 0x34 + 448 * i));
  }
  std::lock_guard<std::mutex> lock(mu);
  // Joueur engagé vu par XAM ([[81BFB4B0]+280], ce que rend XamNuiHudGetEngagedTrackingID ; mesuré au banc 6/12) : chaque changement,
  // avec les identifiants des squelettes suivis (Sign in Kinect vide si 0 ou si l'identifiant ne correspond à aucun squelette).
  {
    static uint32_t last_engaged = 0xFFFFFFFFu;
    static int engaged_lines = 0;
    const uint32_t obj = rd(0x81BFB4B0u);
    const uint32_t engaged = obj ? rd(obj + 280) : 0;
    if (engaged != last_engaged && engaged_lines < 200) {
      ++engaged_lines;
      std::string ids;
      for (uint32_t i = 0; i < 6; ++i)
        if (rd(frame + 0x30 + 448 * i) == 2) ids += fmt::format("{}{:X}", ids.empty() ? "" : " ", rd(frame + 0x34 + 448 * i));
      RTLOG_INFO("[nui] joueur engagé (XAM) : {:X} -> {:X} ; squelettes suivis [{}]", last_engaged, engaged, ids);
      last_engaged = engaged;
    }
  }
  // Articulations du 1er squelette suivi toutes les 2 s (300 lignes au plus) : squelette de 448 o à +0x30 ; position +0x10,
  // SkeletonPositions[20] (x, y, z, w flottants) à +0x20, états [20] à +0x160 (0 absent, 1 déduite, 2 suivie). Indices NUI :
  // 1 colonne, 2 centre des épaules, 4/8 épaules, 5/9 coudes, 6/10 poignets, 7/11 mains (gauche/droite). Sert aux défauts de
  // classification signalés sur le Deck (« troisième main » sur le torse : une main posée sur la colonne ?).
  static int64_t joints_ms = 0;
  static int joint_lines = 0;
  if (tracked && now - joints_ms >= 2000 && joint_lines < 300) {
    joints_ms = now;
    ++joint_lines;
    for (uint32_t i = 0; i < 6; ++i) {
      const uint32_t sk = frame + 0x30 + 448 * i;
      if (rd(sk) != 2) continue;
      auto f = [&](uint32_t a) { const uint32_t b = rd(a); float v; std::memcpy(&v, &b, 4); return v; };
      static constexpr int kJoints[] = {1, 2, 4, 5, 6, 7, 8, 9, 10, 11};
      static constexpr const char* kNames[] = {"colonne", "épaules", "épauleG", "coudeG", "poignetG", "mainG", "épauleD", "coudeD", "poignetD", "mainD"};
      std::string js;
      for (int k = 0; k < 10; ++k) {
        const uint32_t j = sk + 0x20 + 16 * kJoints[k];
        js += fmt::format("{}{} {:.2f},{:.2f},{:.2f}/{}", k ? " ; " : "", kNames[k], f(j), f(j + 4), f(j + 8), rd(sk + 0x160 + 4 * kJoints[k]));
      }
      RTLOG_INFO("[nui] articulations (x,y,z m/état) id {:X} : {}", rd(sk + 4), js);
      break;
    }
  }
  // Cadence (toutes les 10 s) : appels, trames au contenu changé (somme des 448 octets du 1er squelette suivi ou de l'en-tête de
  // pose), part des appels avec un joueur suivi. Le reconnaisseur de coucou (dashnui 9E6E96F8) compte 3 changements de sens de la
  // vitesse horizontale de la main : une cadence de squelettes faible le rend aveugle (rejeu lavapipe ~2,6/s : 1 coucou sur 4).
  static int64_t rate_ms = 0;
  static uint32_t n_calls = 0, n_new = 0, n_tracked = 0, last_sum = 0;
  static long swaps0 = 0;
  uint32_t sum = 0;
  for (uint32_t o = 0; o < 6 * 448; o += 4) sum = sum * 31u + rd(frame + 0x30 + o);
  ++n_calls;
  n_new += sum != last_sum;
  n_tracked += tracked > 0;
  last_sum = sum;
  if (!rate_ms) rate_ms = now;
  if (now - rate_ms >= 10000) {
    const double secs = (now - rate_ms) / 1000.0;
    const long swaps = dash::VdSwapCount ? dash::VdSwapCount() : 0;
    RTLOG_INFO("[nui] cadence des squelettes vus par dash : {:.1f} appels/s, {:.1f} trames nouvelles/s, joueur suivi {:.0f} %, {:.1f} presentations/s",
                n_calls / secs, n_new / secs, 100.0 * n_tracked / n_calls, (swaps - swaps0) / secs);
    swaps0 = swaps;
    AdaptWaveStroke(n_new / secs, base);
    rate_ms = now;
    n_calls = n_new = n_tracked = 0;
  }
  if ((tracked != last_tracked && lines < 64) || now - last_ms >= 60000) {
    ++lines;
    last_tracked = tracked;
    last_ms = now;
    std::string head;
    for (uint32_t o = 0; o < 0x30; o += 4) head += fmt::format("{}{:08X}", o ? " " : "", rd(frame + o));
    RTLOG_INFO("[nui] trame de squelettes 0x{:08X} (en-tête +0..+2F : {}) : {} suivi(s), {} en position seule, état/identifiant [{}]",
                frame, head, tracked, positioned, states);
  }
}

void DispatchImpl(Slot& s, PPCContext& ctx, uint8_t* base) {
  PPCFunc* fn = s.guest.load();
  // Mode titre : tous les imports xam.xex du titre vont à XAM recompilé (Configure les lie tous) ; jamais au HLE du runtime.
  if (!fn && dash::xamrt::TitleMode()) {
    WaitConfiguredForTitle(static_cast<uint32_t>(ctx.lr));
    fn = s.guest.load();
    if (!fn) {
      RefuseTitleImport(s.name, ctx);
      return;
    }
  }
  const uint64_t n = s.calls.fetch_add(1) + 1;
  if (n == 1 || n % 1000 == 0) {
    RTLOG_INFO("[xamredir] {} : appel {} par {}", s.name, n, fn ? "XAM recompilé" : "HLE");
  }
  // Connexion/déconnexion demandée par le Dashboard (XamUserLogon(XUID[4], drapeaux, overlapped)) : chaque appel, avec l'appelant et
  // les XUID (tous nuls = déconnexion de tous). Rare ; sert à remonter au chemin du hub qui déconnecte un profil.
  if (std::string_view(s.name) == "XamUserLogon" || std::string_view(s.name) == "XamUserLogonEx") {
    const uint32_t xuids = ctx.r3.u32;
    std::string list;
    char b[24];
    for (uint32_t i = 0; xuids && i < 4; ++i) {
      std::snprintf(b, sizeof b, "%s%016llX", i ? " " : "",
                    (unsigned long long)__builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + xuids + 8 * i)));
      list += b;
    }
    RTLOG_INFO("[xamredir] {}([{}], drapeaux {:08X}, overlapped {:08X}) lr={:08X}", s.name, list, ctx.r4.u32, ctx.r5.u32,
                static_cast<uint32_t>(ctx.lr));
  }
  if (std::string_view(s.name) == "XamNuiSkeletonScoreUpdate") LogSkeletonFrame(ctx.r3.u32, base);
  // Joueur engagé (Sign in Kinect : signin.xex lit XamNuiHudGetEngagedTrackingID, vide si 0) : chaque changement demandé par dash.
  if (std::string_view(s.name) == "XamNuiHudSetEngagedTrackingID") {
    static uint32_t last = 0xFFFFFFFFu;
    static int lines = 0;
    if (ctx.r3.u32 != last && lines < 200) {
      ++lines;
      RTLOG_INFO("[nui] joueur engagé demandé par dash : {:X} (avant {:X}) lr={:08X}", ctx.r3.u32, last, static_cast<uint32_t>(ctx.lr));
    }
    last = ctx.r3.u32;
  }
  if (fn && std::string_view(s.name) == "XNotifyQueueUI") {  // message système posté à la file de tâches de XAM (SetTitleCall)
    dash::xamrt::SetTitleCall(true);
    fn(ctx, base);
    dash::xamrt::SetTitleCall(false);
    return;
  }
  if (fn) {
    fn(ctx, base);
    return;
  }
  PPCFunc* hle = s.hle.load();
  if (!hle) {
    const std::string sym = std::string("__imp__") + s.name;
    hle = FindHle(sym);
    if (!hle) {
      RTLOG_WARN("[xamredir] {} : ni HLE ni XAM recompilé, retour 0", s.name);
      ctx.r3.u64 = 0;
      return;
    }
    s.hle.store(hle);
  }
  hle(ctx, base);
}

// XAM recompilé (Configure) : sert aux imports des modules recompilés (CallModuleImport).
std::atomic<runtime::system::UserModule*> g_xam{nullptr};
std::atomic<bool> g_configured{false};  // Configure a lié les imports redirigés (XAM recompilé chargé de façon asynchrone)
std::atomic<runtime::exec::ExportResolver*> g_resolver{nullptr};

// Sur console XAM lance lui-même le titre et diffuse le message système 0x80000002 (« titre chargé ») à ses applications
// (sub_81878C10 -> sub_81894848, XAM 13604). En mode titre l'hôte lance l'exécutable : sans ce message XGI ignore l'identifiant
// du titre et XamUserWriteProfileSettings échoue (0x8007065B), aucun réglage du jeu n'est écrit dans le profil.
void NotifyTitleLoaded(runtime::system::KernelState* ks) {
  constexpr uint32_t kBroadcastToApps = 0x81894848, kMsgTitleLoaded = 0x80000002, kXgiApp = 0x81BFBB10;
  constexpr uint32_t kCreateTitleHeap = 0x818BAFE8;
  auto* ts = runtime::exec::ThreadState::Get();
  PPCFunc* fn = ks->function_dispatcher()->GetFunction(kBroadcastToApps);
  PPCFunc* heap = ks->function_dispatcher()->GetFunction(kCreateTitleHeap);
  if (!ts || !fn || !heap) {
    RTLOG_ERROR("[xamredir] mode titre : XAM non prévenu du titre chargé (diffusion 0x{:08X} absente)", kBroadcastToApps);
    return;
  }
  // XAM enregistre ses applications sur un autre fil, quelques millisecondes après DllMain : diffusé trop tôt, le message ne
  // touche personne. Entrée de XGI (application 0xFB) dans la table : fonction en +8, drapeau actif en +16.
  uint8_t* base = ks->memory()->virtual_membase();
  auto word = [base](uint32_t a) { return *reinterpret_cast<volatile uint32_t*>(base + a); };
  for (int i = 0; i < 500 && !(word(kXgiApp + 8) && word(kXgiApp + 16)); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
  if (!(word(kXgiApp + 8) && word(kXgiApp + 16))) {
    RTLOG_ERROR("[xamredir] mode titre : XGI non enregistré après 5 s : réglages du titre non enregistrables dans le profil");
    return;
  }
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
  ctx.r3.u64 = kMsgTitleLoaded;
  ctx.r4.u64 = 0;
  ctx.r5.u64 = 0;
  // Le tas « titre » de XAM (le premier de sa table) n'est créé qu'au lancement d'un titre, avant cette annonce : XGI y alloue
  // ses données de titre et plante sans lui.
  PPCContext heap_ctx = ctx;
  heap(heap_ctx, base);
  if (heap_ctx.r3.u32) {
    RTLOG_ERROR("[xamredir] mode titre : tas « titre » de XAM non créé (0x{:08X}) : titre non annoncé", heap_ctx.r3.u32);
    return;
  }
  fn(ctx, base);
  RTLOG_INFO("[xamredir] mode titre : titre chargé annoncé aux applications de XAM");
}

// Mode titre (jeu hébergeant XAM) : un appel du TITRE (adresse de retour hors de l'image de XAM et de ses modules XUI) attend que XAM
// recompilé soit lié (chargement asynchrone, dash_xam_host.cpp) ; sur la console XAM est prêt avant le premier appel d'un titre.
// Borné : DASH_XAM_TITLE_WAIT_MS (60 s par défaut). Les appels de XAM lui-même (pendant son DllMain) ne sont jamais retenus.
bool WaitConfiguredForTitle(uint32_t lr) {
  if (g_configured.load()) return true;
  if (!dash::xamrt::TitleMode() || dash::xamrt::InXamImage(lr)) return false;
  static const int limit_ms = [] {
    const char* e = std::getenv("DASH_XAM_TITLE_WAIT_MS");
    return e && *e ? std::atoi(e) : 60000;
  }();
  static std::atomic<bool> gave_up{false};
  if (gave_up.load()) return false;
  const auto t0 = std::chrono::steady_clock::now();
  while (!g_configured.load()) {
    if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(limit_ms)) {
      gave_up.store(true);
      RTLOG_ERROR("[xamredir] mode titre : XAM recompilé toujours pas lié après {} ms : les imports du titre sont REFUSÉS", limit_ms);
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  static std::atomic<bool> logged{false};
  if (!logged.exchange(true))
    RTLOG_INFO("[xamredir] mode titre : premier appel du titre (lr=0x{:08X}) retenu {} ms, le temps que XAM recompilé soit lié", lr,
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
  return true;
}

// Mode titre, repli : aucun export de XAM recompilé pour cet import (ou XAM absent). Le HLE du runtime n'est PAS appelé (il simulerait un
// succès) : l'appel est refusé avec E_FAIL (0x80004005, non nul pour les deux conventions de retour de XAM : code Win32 et HRESULT) et
// le refus est journalisé une fois par import.
void RefuseTitleImport(const char* name, PPCContext& ctx) {
  static std::mutex mu;
  static std::vector<std::string> seen;
  {
    std::lock_guard lock(mu);
    if (std::find(seen.begin(), seen.end(), name) == seen.end()) {
      seen.emplace_back(name);
      RTLOG_ERROR("[xamredir] mode titre : {} refusé (lr=0x{:08X}) : XAM recompilé {} ; aucun repli HLE (E_FAIL)", name,
                   static_cast<uint32_t>(ctx.lr), g_xam.load() ? "n'a pas cet export" : "n'est pas chargé");
    }
  }
  ctx.r3.u64 = 0x80004005u;
}

// Ordinal d'un export de XAM (table « xam.xex » du runtime, mêmes ordinaux que la console). 0 si absent.
uint16_t FindOrdinal(runtime::exec::ExportResolver* resolver, std::string_view name) {
  if (!resolver) return 0;
  for (const auto& table : resolver->tables()) {
    if (table.module_name() != "xam.xex" && table.module_name() != "xam") continue;
    for (const runtime::exec::Export* e : table.exports_by_name()) {
      if (e->type == runtime::exec::Export::Type::kFunction && name == e->name) return e->ordinal;
    }
  }
  return 0;
}

std::vector<std::string> SplitList(const char* text) {
  std::vector<std::string> out;
  std::string cur;
  auto flush = [&] {
    size_t b = cur.find_first_not_of(" \t"), e = cur.find_last_not_of(" \t");
    if (b != std::string::npos) out.push_back(cur.substr(b, e - b + 1));
    cur.clear();
  };
  for (const char* p = text; *p; ++p) {
    if (*p == ',') flush();
    else cur.push_back(*p);
  }
  flush();
  return out;
}

// DASH_TEST_PEEK=<adresse invitée hexadécimale> : journalise 64 mots de la mémoire invitée avant l'appel de test (diagnostic).
void PeekGuest(uint8_t* base) {
  if (const char* d = std::getenv("DASH_TEST_PEEK"); d && *d) {
    const uint32_t ea = static_cast<uint32_t>(std::strtoul(d, nullptr, 16));
    std::string line;
    for (uint32_t k = 0; k < 64; ++k) {
      char b[16];
      std::snprintf(b, sizeof b, " %08X", __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + ea + k * 4)));
      line += b;
      if (k % 8 == 7) { RTLOG_INFO("[xamredir] peek {:08X}:{}", ea + (k - 7) * 4, line); line.clear(); }
    }
  }
}

// Test : XamShowMessageBoxUI appelé comme le ferait le Dashboard (hook -> Dispatch), depuis un thread titre.
// Appel asynchrone (XOVERLAPPED fourni) : le retour est immédiat, XAM complète l'overlapped plus tard.
// DASH_TEST_MSGBOX_WAIT = durée d'attente de la fermeture en secondes (60).
void RunMessageBoxTest(runtime::system::KernelState* ks) {
  const char* w = std::getenv("DASH_TEST_MSGBOX_WAIT");
  const int wait_ms = (w && *w ? std::atoi(w) : 60) * 1000;
  const char16_t* buttons[] = {u"OK", u"Annuler"};
  uint32_t choice = 0xFFFFFFFF;
  RTLOG_INFO("[xamredir] test XamShowMessageBoxUI : appel");
  if (ShowXamMessageBox(u"Xenondash", u"XamShowMessageBoxUI : test de redirection vers XAM recompilé", buttons, 2, 0, 0,
                        &choice, wait_ms)) {
    RTLOG_INFO("[xamredir] test XamShowMessageBoxUI : TERMINÉ, bouton choisi={} (0xFFFFFFFF = aucun)", choice);
  }
}

// Attend la fin d'une requête asynchrone (XOVERLAPPED : InternalLow à +0 vaut 0x3E5 tant qu'elle est en cours). Renvoie vrai si
// elle s'est terminée avant `wait_ms`.
bool WaitOverlapped(uint8_t* base, uint32_t overlapped, int wait_ms, const char* label = "test") {
  auto word = [&](uint32_t ea) { return __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(base + ea)); };
  for (int t = 0; t < wait_ms; t += 50) {
    if (word(overlapped) != 0x3E5) {
      RTLOG_INFO("[xamredir] {} : TERMINÉ après {} ms, overlapped.InternalLow=0x{:08X}, erreur étendue=0x{:08X}", label,
                  t, word(overlapped), word(overlapped + 0x18));
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  RTLOG_WARN("[xamredir] {} : NON terminé après {} ms (overlapped.InternalLow=0x{:08X})", label, wait_ms,
              word(overlapped));
  return false;
}

// Texte UTF-16 big-endian de la mémoire invitée, en UTF-8 approximatif (ASCII ; les autres caractères en \uXXXX).
std::string ReadWide(uint8_t* base, uint32_t ea, uint32_t max_chars) {
  std::string out;
  for (uint32_t i = 0; i < max_chars; ++i) {
    const uint16_t c = __builtin_bswap16(*reinterpret_cast<volatile uint16_t*>(base + ea + i * 2));
    if (!c) break;
    if (c < 0x80) out.push_back(static_cast<char>(c));
    else { char b[8]; std::snprintf(b, sizeof b, "\\u%04X", c); out += b; }
  }
  return out;
}

// Test : XamShowKeyboardUI (clavier virtuel du HUD, vk.xex) appelé comme le ferait un titre, depuis un thread titre.
// Huit arguments, tous en registres : utilisateur, drapeaux, texte par défaut, titre, description, tampon résultat, taille
// du tampon (en caractères), XOVERLAPPED. DASH_TEST_KEYBOARD_WAIT = durée d'attente en secondes (60). Le texte saisi est
// journalisé à la fin.
void RunKeyboardTest(runtime::system::KernelState* ks) {
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts) {
    RTLOG_WARN("[xamredir] test XamShowKeyboardUI : pas de thread invité");
    return;
  }
  Slot* slot = FindSlot("XamShowKeyboardUI");
  if (!slot) return;
  uint8_t* base = ks->memory()->virtual_membase();
  PPCContext& tc = *ts->context();

  const uint32_t def_text = PutWide(u"Xenondash");
  const uint32_t title = PutWide(u"Clavier virtuel");
  const uint32_t desc = PutWide(u"Saisissez un texte de test");
  constexpr uint32_t kChars = 64;
  const uint32_t result = RT_KERNEL_MEMORY()->SystemHeapAlloc(kChars * 2);
  std::memset(base + result, 0, kChars * 2);
  const uint32_t overlapped = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x20);
  std::memset(base + overlapped, 0, 0x20);

  PPCContext ctx = tc;
  ctx.r1.u64 = static_cast<uint32_t>(tc.r1.u64) - 0x100;
  ctx.r3.u64 = 0;           // utilisateur 0
  ctx.r4.u64 = 0;           // drapeaux : clavier par défaut
  ctx.r5.u64 = def_text;
  ctx.r6.u64 = title;
  ctx.r7.u64 = desc;
  ctx.r8.u64 = result;
  ctx.r9.u64 = kChars;
  ctx.r10.u64 = overlapped;
  RTLOG_INFO("[xamredir] test XamShowKeyboardUI : appel");
  Dispatch(*slot, ctx, base);
  RTLOG_INFO("[xamredir] test XamShowKeyboardUI : retour r3=0x{:08X}", static_cast<uint32_t>(ctx.r3.u64));
  if (static_cast<uint32_t>(ctx.r3.u64) != 0x3E5) return;
  const char* w = std::getenv("DASH_TEST_KEYBOARD_WAIT");
  const int wait_ms = (w && *w ? std::atoi(w) : 60) * 1000;
  if (WaitOverlapped(base, overlapped, wait_ms)) {
    RTLOG_INFO("[xamredir] test XamShowKeyboardUI : texte renvoyé = \"{}\"", ReadWide(base, result, kChars));
  }
}

// Test : appel direct (arguments en registres, sans XOVERLAPPED) d'une interface du HUD par un thread titre, comme le ferait le
// Dashboard : XamShowSigninUI(nombre de volets, drapeaux), XamShowCreateProfileUI(utilisateur, drapeaux). La requête est
// envoyée à l'application XAM 254 (HUD) qui charge le module XUI correspondant ; le retour n'attend pas la fin de l'interface.
void RunUiCallTest(runtime::system::KernelState* ks, const char* name, uint32_t a3, uint32_t a4) {
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts) {
    RTLOG_WARN("[xamredir] test {} : pas de thread invité", name);
    return;
  }
  Slot* slot = FindSlot(name);
  if (!slot) return;
  uint8_t* base = ks->memory()->virtual_membase();
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
  ctx.r3.u64 = a3;
  ctx.r4.u64 = a4;
  PeekGuest(base);
  RTLOG_INFO("[xamredir] test {}({}, {}) : appel", name, a3, a4);
  Dispatch(*slot, ctx, base);
  RTLOG_INFO("[xamredir] test {} : retour r3=0x{:08X}", name, static_cast<uint32_t>(ctx.r3.u64));
}

// DASH_TEST_UI=<secondes> + DASH_TEST_UI_CALL="<Import>:<arg>,<arg>,..." : appelle un import d'interface du Dashboard (hook de ce fichier)
// depuis un thread titre, comme le ferait dash.xex ; chaque argument (r3, r4...) est un entier (0x… accepté) ou « w:texte » (chaîne UTF-16
// invitée). Plusieurs appels : séparés par « ; » (pause d'une seconde entre deux).
void RunUiCallEnv(runtime::system::KernelState* ks) {
  const char* spec = std::getenv("DASH_TEST_UI_CALL");
  auto* ts = runtime::exec::ThreadState::Get();
  if (!spec || !ts) return;
  uint8_t* base = ks->memory()->virtual_membase();
  std::string all = spec;
  size_t pos = 0;
  while (pos <= all.size()) {
    size_t end = all.find(';', pos);
    if (end == std::string::npos) end = all.size();
    const std::string call = all.substr(pos, end - pos);
    pos = end + 1;
    if (call.empty()) continue;
    const size_t colon = call.find(':');
    const std::string name = call.substr(0, colon);
    Slot* slot = FindSlot(name);
    if (!slot) {
      RTLOG_WARN("[xamredir] test {} : pas de hook", name);
      continue;
    }
    PPCContext ctx = *ts->context();
    ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
    PPCRegister* regs[] = {&ctx.r3, &ctx.r4, &ctx.r5, &ctx.r6, &ctx.r7, &ctx.r8, &ctx.r9, &ctx.r10};
    size_t n = 0;
    if (colon != std::string::npos) {
      const std::string args = call.substr(colon + 1);
      size_t a = 0;
      while (a <= args.size() && n < 8) {
        size_t b = args.find(',', a);
        if (b == std::string::npos) b = args.size();
        const std::string tok = args.substr(a, b - a);
        a = b + 1;
        if (tok.rfind("w:", 0) == 0) {
          std::u16string w;
          for (char c : tok.substr(2)) w.push_back(static_cast<char16_t>(static_cast<unsigned char>(c)));
          regs[n++]->u64 = PutWide(w.c_str());
        } else {
          regs[n++]->u64 = std::strtoull(tok.c_str(), nullptr, 0);
        }
      }
    }
    RTLOG_INFO("[xamredir] test {} : appel ({} arguments)", name, n);
    Dispatch(*slot, ctx, base);
    RTLOG_INFO("[xamredir] test {} : retour r3=0x{:08X}", name, static_cast<uint32_t>(ctx.r3.u64));
    std::this_thread::sleep_for(std::chrono::seconds(1));
  }
}

// DASH_TEST_ACHIEVEMENT=<secondes>:<id>[,<id>...] (DIAGNOSTIC, mode titre) : débloque des succès du jeu en cours comme le fait sa
// bibliothèque (XUserWriteAchievements) : XMsgStartIORequest(XGI 0xFB, 0x000B0008, XOVERLAPPED, {nombre, liste {utilisateur, id}}, 8), par
// l'import du jeu et depuis un fil titre. Un appel par succès, 6 s entre deux (durée d'une notification) ; « 31+32 » = les deux dans le même appel.
void RunAchievementTest(runtime::system::KernelState* ks) {
  const char* e = std::getenv("DASH_TEST_ACHIEVEMENT");
  const char* ids = e ? std::strchr(e, ':') : nullptr;
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ids || !ts) return;
  uint8_t* base = ks->memory()->virtual_membase();
  const uint32_t data = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x100);  // +0 demande, +0x20 XOVERLAPPED, +0x40 succès
  auto put = [&](uint32_t at, uint32_t v) { *reinterpret_cast<uint32_t*>(base + data + at) = __builtin_bswap32(v); };
  for (const std::string& id : SplitList(ids + 1)) {
    std::memset(base + data, 0, 0x100);
    uint32_t count = 0;
    for (const char* p = id.c_str(); p && count < 16; ++count) {
      put(0x44 + 8 * count, static_cast<uint32_t>(std::strtoul(p, nullptr, 0)));  // {utilisateur 0, succès}
      p = std::strchr(p, '+');
      if (p) ++p;
    }
    put(0, count);
    put(4, data + 0x40);
    PPCContext ctx = *ts->context();
    ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
    ctx.r3.u64 = 0xFB;
    ctx.r4.u64 = 0x000B0008;
    ctx.r5.u64 = data + 0x20;
    ctx.r6.u64 = data;
    ctx.r7.u64 = 8;
    __imp__XMsgStartIORequest(ctx, base);
    const uint32_t started = ctx.r3.u32;
    WaitOverlapped(base, data + 0x20, 10000, "succès");
    RTLOG_INFO("[succes] test : succès {} -> 0x{:08X}, terminé 0x{:08X} (étendu 0x{:08X})", id, started,
                __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(base + data + 0x20)),
                __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(base + data + 0x38)));
    std::this_thread::sleep_for(std::chrono::seconds(6));
  }
}

// DASH_TEST_NUIHUB=<secondes> (ou « boot », voir XamLoaderGetLaunchData) : déclencheur de DIAGNOSTIC (désactivé par défaut) du Kinect Hub recompilé. Fait ce que dash.xex fait à son
// initialisation quand ses données de lancement portent la commande 0x41 (sub_9216B740 -> sub_9216B190 : commande en +4 de la structure) :
// appelle sub_9216B190 avec une structure {?, 0x41, ...} (sub_9224F430(0) puis sub_9216E270 : charge dash.nuihub.xex par
// XdfLoadXexFromCache, crée l'application). L'appel doit se faire sur le fil principal du Dashboard (celui qui exécute ses messages) : un
// autre fil exécutait l'initialisation du Hub en parallèle du fil principal (mesuré : STOP 0xF5 de la bibliothèque D3D). Il est donc fait
// dans le crochet de XamIsUIActive (appelé par la boucle principale), une seule fois, `secondes` après la configuration. Ne force aucun
// autre état. Aucun geste réel ne déclenche ce chemin aujourd'hui (work/notes/nui_hub.md).
std::atomic<int64_t> g_nuihub_due_ms{0};  // 0 : désarmé
int64_t NuiHubNowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
void ArmNuiHubTest() {
  const char* e = std::getenv("DASH_TEST_NUIHUB");
  if (!e || !*e || std::string_view(e) == "boot") return;  // « boot » : voir XamLoaderGetLaunchData
  g_nuihub_due_ms.store(NuiHubNowMs() + std::atoi(e) * 1000LL);
}
void MaybeRunNuiHubTest(PPCContext& caller, uint8_t* base) {
  const int64_t due = g_nuihub_due_ms.load(std::memory_order_relaxed);
  if (!due || NuiHubNowMs() < due) return;
  int64_t expected = due;
  if (!g_nuihub_due_ms.compare_exchange_strong(expected, 0)) return;
  auto* ks = g_ks.load();
  auto* fn = ks ? ks->function_dispatcher()->GetFunction(0x9216B190) : nullptr;
  if (!fn) {
    RTLOG_WARN("[nuihub] test : sub_9216B190 absente de dash.xex recompilé");
    return;
  }
  const uint32_t data = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x100);
  std::memset(base + data, 0, 0x100);
  *reinterpret_cast<uint32_t*>(base + data + 4) = __builtin_bswap32(0x41);
  PPCContext ctx = caller;
  ctx.r1.u64 = (static_cast<uint32_t>(caller.r1.u64) - 0x400) & ~0xFull;
  ctx.r3.u64 = data;
  ctx.r4.u64 = 0;
  ctx.r5.u64 = 0;
  RTLOG_INFO("[nuihub] test : sub_9216B190(commande 0x41) appelée sur le fil principal (DASH_TEST_NUIHUB, lr=0x{:08X})",
              static_cast<uint32_t>(caller.lr));
  (*fn)(ctx, base);
  RTLOG_INFO("[nuihub] test : retour r3=0x{:08X}", static_cast<uint32_t>(ctx.r3.u64));
}

// DASH_TEST_EC=<secondes>:<commande>[:<paramètre>] : DIAGNOSTIC (désactivé par défaut), exécute une commande de tuile de dash.xex comme le
// fait un appui (sub_92305AE0, table des 41 noms à 9202BBA0) sans la main que le Kinect Hub exige. Ex. : 90:EcShowNuiAchievementsUI,
// 90:EcLaunchFromSystemPackage:AvatarEditor.xex. Fil principal, une fois, `secondes` après la configuration.
std::atomic<int64_t> g_ec_due_ms{0};  // 0 : désarmé
std::string g_ec_cmd, g_ec_param;     // écrits avant l'armement
void ArmEcTest() {
  const char* e = std::getenv("DASH_TEST_EC");
  const char* c = e ? std::strchr(e, ':') : nullptr;
  if (!c || !c[1]) return;
  g_ec_cmd = c + 1;
  if (const size_t p = g_ec_cmd.find(':'); p != std::string::npos) {
    g_ec_param = g_ec_cmd.substr(p + 1);
    g_ec_cmd.resize(p);
  }
  g_ec_due_ms.store(NuiHubNowMs() + std::atoi(e) * 1000LL);
}
void MaybeRunEcTest(PPCContext& caller, uint8_t* base) {
  const int64_t due = g_ec_due_ms.load();
  if (!due || NuiHubNowMs() < due) return;
  int64_t expected = due;
  if (!g_ec_due_ms.compare_exchange_strong(expected, 0)) return;
  auto* ks = g_ks.load();
  auto* fn = ks ? ks->function_dispatcher()->GetFunction(0x92305AE0) : nullptr;
  if (!fn || g_ec_cmd.size() > 63 || g_ec_param.size() > 127) {
    RTLOG_WARN("[tuile] test : commande {} impossible", g_ec_cmd);
    return;
  }
  // Commande : {?, nom, paramètres 1 à 7}, chaînes UTF-16.
  const uint32_t data = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x200);
  std::memset(base + data, 0, 0x200);
  auto wide = [&](uint32_t field, uint32_t at, const std::string& v) {
    if (v.empty()) return;
    for (size_t i = 0; i < v.size(); ++i) base[data + at + 2 * i + 1] = static_cast<uint8_t>(v[i]);
    *reinterpret_cast<uint32_t*>(base + data + field) = __builtin_bswap32(data + at);
  };
  wide(4, 0x40, g_ec_cmd);
  wide(8, 0xC0, g_ec_param);
  PPCContext ctx = caller;
  ctx.r1.u64 = (static_cast<uint32_t>(caller.r1.u64) - 0x400) & ~0xFull;
  ctx.r3.u64 = 0;
  ctx.r4.u64 = 0;
  ctx.r5.u64 = data;
  ctx.r6.u64 = 0;
  RTLOG_INFO("[tuile] test : {}({})", g_ec_cmd, g_ec_param);
  (*fn)(ctx, base);
  RTLOG_INFO("[tuile] test : retour r3=0x{:08X}", ctx.r3.u32);
}

void StartTestThread(runtime::system::KernelState* ks, const char* env, const char* thread_name,
                     std::function<void(runtime::system::KernelState*)> body) {
  const char* test = std::getenv(env);
  if (!test || !*test) return;
  const int seconds = std::atoi(test);
  std::thread([ks, seconds, thread_name, body] {
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
    static std::vector<runtime::system::object_ref<runtime::system::XHostThread>> hosts;  // tests : vivent jusqu'à la fin du processus
    hosts.emplace_back(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks, body] {
      body(ks);
      return 0;
    }));
    hosts.back()->set_name(thread_name);
    hosts.back()->Create();
  }).detach();
}

}  // namespace

// Palier N5 : boîte de message Xbox du HUD de XAM (XamShowMessageBoxUI redirigé), appelée depuis l'hôte — socle de
// dash_xam_hud_ui.cpp (progression de construction). À appeler depuis un thread invité (XHostThread) : la fonction
// invité lit le 9e argument sur la pile de l'appelant et XAM reçoit les frappes de ce thread. Renvoie faux si XAM
// recompilé n'est pas chargé/redirigé ou si la requête est refusée. wait_ms > 0 : attend la fermeture (borne) et écrit
// le bouton choisi dans *choice (0xFFFFFFFF = aucun). Mémoire invitée non libérée : les boîtes sont rares (comme les
// tests ci-dessus).
bool ShowXamMessageBox(const char16_t* title, const char16_t* text, const char16_t* const* buttons, size_t button_count,
                       uint32_t active_button, uint32_t flags, uint32_t* choice, int wait_ms) {
  Slot* slot = FindSlot("XamShowMessageBoxUI");
  if (!slot || !slot->guest.load()) {
    RTLOG_WARN("[xamredir] boîte de message : XAM recompilé non chargé ou non redirigé");
    return false;
  }
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts) {
    RTLOG_WARN("[xamredir] boîte de message : pas de thread invité");
    return false;
  }
  auto* ks = g_ks.load();
  if (!ks) return false;
  uint8_t* base = ks->memory()->virtual_membase();

  const uint32_t t = PutWide(title), x = PutWide(text);
  const uint32_t button_array = RT_KERNEL_MEMORY()->SystemHeapAlloc(static_cast<uint32_t>(button_count * 4));
  for (size_t i = 0; i < button_count; ++i) {
    *reinterpret_cast<uint32_t*>(base + button_array + i * 4) = __builtin_bswap32(PutWide(buttons[i]));
  }
  const uint32_t result = RT_KERNEL_MEMORY()->SystemHeapAlloc(4);
  *reinterpret_cast<uint32_t*>(base + result) = __builtin_bswap32(0xFFFFFFFFu);
  // XOVERLAPPED (0x20 octets, à zéro) : XAM refuse overlapped nul avec pResult non nul (chemin d'erreur 87).
  const uint32_t overlapped = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x20);
  std::memset(base + overlapped, 0, 0x20);

  // Neuf arguments : le 9e (overlapped) est sur la pile, à r1 + 0x54 de l'appelant. XAM le lit à 1412(r1) après un
  // stwu de 1328 octets : 1412 - 1328 = 0x54 (convention du runtime, FunctionDispatcher::Execute).
  PPCContext ctx = *ts->context();
  const uint32_t sp = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
  *reinterpret_cast<uint32_t*>(base + sp + 0x54) = __builtin_bswap32(overlapped);
  ctx.r1.u64 = sp;
  ctx.r3.u64 = 0;  // utilisateur 0
  ctx.r4.u64 = t;
  ctx.r5.u64 = x;
  ctx.r6.u64 = button_count;
  ctx.r7.u64 = button_array;
  ctx.r8.u64 = active_button;
  ctx.r9.u64 = flags;
  ctx.r10.u64 = result;

  Dispatch(*slot, ctx, base);
  if (static_cast<uint32_t>(ctx.r3.u64) != 0x3E5) {
    RTLOG_WARN("[xamredir] boîte de message : requête refusée, r3=0x{:08X}", static_cast<uint32_t>(ctx.r3.u64));
    return false;
  }
  if (wait_ms > 0 && WaitOverlapped(base, overlapped, wait_ms, "boîte de message")) {
    if (choice) *choice = __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + result));
  }
  return true;
}

// Notification (toast) Xbox du HUD : XNotifyQueueUI de XAM recompilé, appelée depuis l'hôte (même contrat de thread que
// ShowXamMessageBox). Non bloquante : XAM met le message en file pour la fenêtre de notification. Mêmes arguments que
// le test de DASH_TEST_UI qui l'a validée (type 34, tous utilisateurs, zone 2, texte, sans paramètre).
bool ShowXamToast(const char16_t* text) {
  Slot* slot = FindSlot("XNotifyQueueUI");
  if (!slot || !slot->guest.load()) {
    RTLOG_WARN("[xamredir] notification : XAM recompilé non chargé ou XNotifyQueueUI non redirigé");
    return false;
  }
  auto* ts = runtime::exec::ThreadState::Get();
  auto* ks = g_ks.load();
  if (!ts || !ks) return false;
  uint8_t* base = ks->memory()->virtual_membase();
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
  ctx.r3.u64 = 34;
  ctx.r4.u64 = 255;
  ctx.r5.u64 = 2;
  ctx.r6.u64 = PutWide(text);
  ctx.r7.u64 = 0;
  Dispatch(*slot, ctx, base);
  return static_cast<uint32_t>(ctx.r3.u64) == 0;
}

// Guide de la console : XamShowGuideUI(utilisateur, overlapped). Signature XDK : la fonction prend l'index
// d'utilisateur et un XOVERLAPPED optionnel ; elle ne rend la main qu'à la fermeture quand l'overlapped est nul.
// On lui en fournit toujours un, pour pouvoir borner l'attente sans bloquer le fil appelant indéfiniment.
bool ShowXamGuide(uint32_t user_index, int wait_ms) {
  Slot* slot = FindSlot("XamShowGuideUI");
  if (!slot || !slot->guest.load()) {
    RTLOG_WARN("[guide] XamShowGuideUI : XAM recompilé non chargé ou non redirigé (redirections : "
                "mode profil XAM, ou DASH_XAM_REDIRECT=XamShowGuideUI)");
    return false;
  }
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts) {
    RTLOG_WARN("[guide] XamShowGuideUI : pas de thread invité");
    return false;
  }
  auto* ks = g_ks.load();
  if (!ks) return false;
  uint8_t* base = ks->memory()->virtual_membase();

  // XOVERLAPPED à zéro (0x20 octets) : XAM refuse un overlapped nul quand il doit rendre un résultat.
  const uint32_t overlapped = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x20);
  std::memset(base + overlapped, 0, 0x20);

  // XamShowGuideUI(DWORD dwUserIndex) : un SEUL argument. Etabli en desassemblant la fonction de
  // XAM recompilé (ordinal 772 -> 0x81898630) : elle lit r3, le pose dans une structure locale de
  // 12 octets, appelle le portier sub_8189F0D0, et renvoie 5 (ERROR_ACCESS_DENIED) si ce portier
  // échoue. Rien d'autre n'est lu : ni drapeaux, ni overlapped. Les deux essais précédents
  // (overlapped en r4, puis drapeaux en r4) recevaient donc 5 pour la même raison — le portier,
  // pas la signature.
  PPCContext ctx = *ts->context();
  ctx.r3.u64 = user_index;
  ctx.r4.u64 = 0;
  ctx.r5.u64 = 0;
  ctx.r6.u64 = 0;

  // Diagnostic : le portier de XamShowGuideUI (sub_8189F0D0) teste un drapeau global a
  // 0x81BFCB8C (lis 0xFFFF81C0, -13592 + 164). Sans lui, XAM renvoie 5 (ERROR_ACCESS_DENIED).
  // Cause etablie par la mesure (2026-11-20) : le portier sub_8189F0D0 de XamShowGuideUI teste le
  // mot a 0x81BFCAE8 (registre r31 du code genere) et refuse (r3=5, ERROR_ACCESS_DENIED) si ce mot
  // est non nul. Sur notre execution il vaut 4 — un compteur d'« interfaces systeme actives » que
  // XAM incremente pour chaque interface qu'il croit affichee, et que rien ne decremente ici (les
  // interfaces qui l'incrementent ne sont jamais fermees dans notre environnement).
  // Le Guide ne peut donc pas s'ouvrir : XAM le refuse, en toute logique, parce qu'il croit
  // qu'une interface systeme est deja a l'ecran.
  //
  // On remet ce compteur a zero le temps de l'appel, puis on restaure la valeur : c'est declarer
  // a XAM qu'aucune interface systeme n'est affichee, ce qui est le cas devant le Dashboard.
  // (Ne pas confondre avec 0x81BFCB8C, le mot passe dans le message : deux mots distincts, et mes
  // premiers essais portaient sur le mauvais.)
  const uint32_t counter_addr = 0x81BFCAE8u;
  auto* counter = reinterpret_cast<uint32_t*>(base + counter_addr);
  const uint32_t counter_before = __builtin_bswap32(*counter);
  // Toujours nécessaire (mesure du 2026-11-23, banc Xvfb, DASH_TEST_GUIDE=65) : compteur à 4 au moment de l'appel ;
  // remis à 0, XamShowGuideUI renvoie 0 et le Guide s'affiche sur le XMB ; laissé à 4, le portier refuse (r3=5) et le
  // XMB reste seul à l'écran.
  *counter = 0;
  RTLOG_INFO("[guide] compteur « interfaces systeme actives » (0x{:08X}) : {} -> 0 le temps de l'appel",
              counter_addr, counter_before);
  // Plus de message 0x80000012 envoyé à la main ni de +172 forcé : avec XeKeysGetStatus=0x4, le fil du HUD de XAM
  // (sub_818A2F90 -> sub_818A2C98) pose lui-même +172/+176 (mesure du 2026-11-22).
  RTLOG_INFO("[guide] XamShowGuideUI appelle (utilisateur {})", user_index);
  Dispatch(*slot, ctx, base);
  if (counter_before != 0) *counter = __builtin_bswap32(counter_before);
  // NOTE (banc 2026-11-21, nuit) : après le chargement réussi de la scène du Guide, la scène ne
  // prend pas la présentation. Deux pistes ÉCARTÉES par la mesure : (a) le rappel de l'objet de
  // requête ([0x402E9B80+48], appelé par la pompe UI sub_818905B0) n'est JAMAIS écrit — mais la
  // pompe SAUTE ces items (état 2, zéro [trap]) : comportement normal, pas le blocage ; (b) forcer
  // la cellule « app active » (0x817E4B64) à 254 ne change rien à l'affichage — ce n'est pas le
  // sélecteur de rendu. Le prochain chantier : qui fait présenter la scène chargée par XAM (boucle
  // de rendu des apps UI, +8=3002B000) et sur quoi le compositeur base la bascule.
  const uint32_t r = static_cast<uint32_t>(ctx.r3.u64);
  RTLOG_INFO("[guide] XamShowGuideUI : r3=0x{:08X} (compteur restaure a {})", r, counter_before);
  if (r != 0 && r != 0x3E5) {
    RTLOG_WARN("[guide] XamShowGuideUI : refusé, r3=0x{:08X}", r);
    return false;
  }
  RTLOG_INFO("[guide] XamShowGuideUI : accepté (r3=0x{:08X})", r);
  // DASH_GUIDE_TRACE=1 : diagnostic table des apps système (sub_81893EE0 : ctx(app) = 0x81C06F78 - app*184 ; validé par
  // sub_818941B0 qui enregistre l'app 254 avec la magie 0xAAAABBBB à +8 et son id à +4). Le message
  // du Guide part vers l'app 254 ; le répartiteur du système UI ne délivre qu'à l'app ACTIVE
  // (cellule 0x817E4B64). Le champ +4 de chaque contexte est l'id auto-déclaré à l'enregistrement.
  static const bool trace = [] {
    const char* e = std::getenv("DASH_GUIDE_TRACE");
    return e && *e && *e != '0';
  }();
  if (trace) {
    const uint32_t aa = __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(base + 0x817E4B64));
    for (int app = 246; app <= 258; ++app) {
      const uint32_t ctxa = 0x81C06F78u - static_cast<uint32_t>(app) * 184u;
      auto* c = reinterpret_cast<const uint32_t*>(base + ctxa);
      const uint32_t w4 = __builtin_bswap32(c[1]), w8 = __builtin_bswap32(c[2]), w16 = __builtin_bswap32(c[4]);
      RTLOG_INFO("[guide] app {:3d} ctx={:08X} +4(id)={:08X} +8={:08X} +16={:08X}{}",
                  app, ctxa, w4, w8, w16, app == static_cast<int>(aa) ? "  <- app active" : "");
    }
    RTLOG_INFO("[guide] cellule app active (0x817E4B64) = {}", aa);
    // Champs de la structure d'etat UI testes par le chargeur de scenes (sub_818A21B0) :
    // gardes sur +164/+172/+176 (+164 = le mot que lit aussi le portier) et +216.
    auto* st = reinterpret_cast<const uint32_t*>(base + 0x81BFCAE8u);
    RTLOG_INFO("[guide] etat UI 0x81BFCAE8 : +0={:08X} +56={:08X} +164={:08X} +172={:08X} +176={:08X} +216={:08X}",
                __builtin_bswap32(st[0]), __builtin_bswap32(st[14]), __builtin_bswap32(st[41]),
                __builtin_bswap32(st[43]), __builtin_bswap32(st[44]), __builtin_bswap32(st[54]));
  }
  (void)overlapped;  // la fonction ne le prend pas ; gardé pour un usage futur (attente bornée)
  if (wait_ms > 0) {
    WaitOverlapped(base, overlapped, wait_ms, "guide");
  }
  return true;
}

// Mesure du 2026-11-23 (profil sans avatar, Sign In depuis le XMB) : avant XamAppUnloadStack la pile vaut 2 (boot + signin) ;
// juste après, 0 ; le Guide ouvert ensuite n'en fait que 1. Avec un repos figé à 1, le Guide restait masqué par le compositeur.
bool XamSceneAboveRest(const uint8_t* base) {
  static std::atomic<bool> seen_scene{false};
  static std::atomic<uint32_t> rest{1};
  const uint32_t depth = __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + 0x81BFCAE8u + 36));
  if (depth) seen_scene.store(true);
  else if (seen_scene.load()) rest.store(0);
  return depth > rest.load();
}

bool XamSceneShown() {
  auto* ks = g_ks.load();
  if (!ks || !g_xam.load()) return false;
  const uint8_t* base = ks->memory()->virtual_membase();
  if (BootErrorBoxPending(base)) return false;
  // Même critère que le gestionnaire du bouton Guide de XAM (sub_818C3628 -> 8189C358 : mot +164 de l'état UI). La pile +36 reste à 1
  // sans aucune scène visible dès que le HUD est rechargé (repos appris retombé à 0) : avec un capteur, le bouton Guide demandait
  // sans fin une fermeture refusée (0x80004005) au lieu d'ouvrir le Guide (banc du 2026-12-23). Mode titre : +164 vaut 1 au repos
  // (scène de boot de l'application 252), la pile reste le critère.
  if (dash::xamrt::TitleMode()) return XamSceneAboveRest(base);
  return __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + 0x81BFCAE8u + 164)) != 0;
}

bool CloseXamScenes() {
  auto* ts = runtime::exec::ThreadState::Get();
  auto* ks = g_ks.load();
  if (!ts || !ks) return false;
  PPCContext ctx = *ts->context();
  ctx.r3.u64 = 1;
  if (!CallXamExport("XamAppUnloadStack", ctx, ks->memory()->virtual_membase())) return false;
  RTLOG_INFO("[guide] XamAppUnloadStack(1) = 0x{:08X}", ctx.r3.u32);
  return static_cast<int32_t>(ctx.r3.u32) >= 0;
}

// Détecteur de boucle d'attente (journal toujours actif, borné à 16 signalements) : dash.xex appelle XamIsUIActive à chaque image depuis
// plusieurs points ; sa mise à jour principale (ex. 0x9216F4C8) s'arrête quand il entre dans une boucle qui ne fait qu'attendre une
// interface de XAM en redessinant (connexion par le hub, sub_92316428 : 0x923165D8 « attendre ouverte », 0x923165F4 « attendre
// fermée »). L'écran semble alors figé alors que les images continuent d'être présentées (Steam Deck, 1er/12). Un point d'appel
// « régulier » (≥ 10 appels/s sur 3 s) muet depuis 8 s pendant que d'autres appellent encore est signalé, avec l'état de
// l'interface de XAM, puis sa reprise.
void WatchModalWait(uint32_t lr, uint32_t answer, uint8_t* base) {
  struct LrStat {
    int64_t first = 0, last = 0;
    uint64_t calls = 0;
    bool regular = false, reported = false;
  };
  static std::mutex mu;
  static std::unordered_map<uint32_t, LrStat> stats;
  static int reports = 0;
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  auto ui = [base](uint32_t off) {
    return __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + 0x81BFCAE8u + off));
  };
  std::lock_guard<std::mutex> lock(mu);
  // DASH_UIACTIVE_TRACE=1 : chaque changement de (réponse, masque +0, pile +36, export +164), avec l'appelant.
  static const bool trace = [] {
    const char* e = std::getenv("DASH_UIACTIVE_TRACE");
    return e && *e && *e != '0';
  }();
  if (trace) {
    static uint64_t prev = ~0ull;
    const uint32_t m0 = ui(0), d = ui(36), e = ui(164);
    const uint64_t key = (uint64_t(answer) << 48) ^ (uint64_t(m0) << 16) ^ ((d & 0xFF) << 8) ^ (e & 0xFF);
    if (key != prev) {
      prev = key;
      RTLOG_INFO("[uiactive] lr {:08X} -> {} ; masque +0 {:08X}, pile +36 {}, export +164 {}", lr, answer, m0, d, e);
    }
  }
  LrStat& st = stats[lr];
  if (st.reported) {
    RTLOG_INFO("[gel] reprise : dash.xex rappelle XamIsUIActive depuis lr {:08X} après {} s", lr, (now - st.last) / 1000);
    st.reported = false;
  }
  if (!st.calls || now - st.last > 2000) {  // série interrompue : on recommence la mesure de régularité
    st.first = now;
    st.calls = 0;
  }
  ++st.calls;
  st.last = now;
  if (!st.regular && now - st.first >= 3000 && st.calls * 1000 >= 10 * static_cast<uint64_t>(now - st.first)) st.regular = true;
  if (reports >= 16) return;
  for (auto& [where, o] : stats) {
    if (where == lr || !o.regular || o.reported || now - o.last < 8000) continue;
    o.reported = true;
    ++reports;
    RTLOG_WARN("[gel] dash.xex n'appelle plus XamIsUIActive depuis lr {:08X} (appel régulier) depuis {} s, mais encore depuis lr {:08X} "
                "(réponse {}) : boucle d'attente d'une interface de XAM ? XAM : masque +0 = {:08X}, pile de scènes +36 = {}, "
                "export XamIsUIActive (+164) = {}",
                where, (now - o.last) / 1000, lr, answer, ui(0), ui(36), ui(164));
  }
}

// XamIsUIActive du Dashboard = export de XAM recompilé (mot 0x81BFCB8C, +164 de l'état UI : posé au chargement d'une application
// système d'interface, remis à 0 à son déchargement), plus les boîtes propres au HLE (xam_dialogs_shown_).
// Après XamShowSigninUIp, dash.xex attend « interface active » puis « interface fermée » (sub_92316428 : boucles en 0x923165D8 et
// 0x923165F4, puis XNotifyBroadcast 0x80040016) ; avec le HLE seul (0 en permanence) il restait dans la première boucle (mesure du
// 2026-11-23). La correction d'alors (« pile de scènes +36 au-dessus du repos ») figeait la seconde : le repos, appris au démarrage,
// tombe à 0 quand la boîte d'erreur de démarrage du HUD se ferme, puis le HUD rechargé remet la pile à 1 : XamIsUIActive valait 1 en
// permanence, et après une connexion par le hub (Sign In > profil : signin.xex sans scène visible, question Xbox LIVE répondue Non)
// dash.xex attendait sans fin la fermeture (« freeze après la connexion au profil », Steam Deck du 1er/12, reproduit au banc).
// Mesure (DASH_UIACTIVE_TRACE=1) : l'export vaut 0 au repos, 1 de 0,35 s après XamShowSigninUIp au déchargement de signin.xex.
// DASH_UIACTIVE_SCENES=1 rétablit l'ancien critère (diagnostic).
void IsUIActive(Slot& s, PPCContext& ctx, uint8_t* base) {
  MaybeRunNuiHubTest(ctx, base);  // DASH_TEST_NUIHUB (diagnostic, désarmé par défaut)
  MaybeRunEcTest(ctx, base);      // DASH_TEST_EC (idem)
  // Mode titre : l'export de XAM (+164 de l'état UI) vaut 1 au repos (scène de boot de l'application 252 toujours empilée, voir plus
  // haut) : le titre se croirait sous une interface système en permanence. L'état réel est la pile de scènes au-dessus du repos.
  if (dash::xamrt::TitleMode()) {
    WaitConfiguredForTitle(static_cast<uint32_t>(ctx.lr));
    ctx.r3.u64 = (g_xam.load() && XamSceneAboveRest(base)) ? 1 : 0;
    return;
  }
  static const bool scenes = [] {
    const char* e = std::getenv("DASH_UIACTIVE_SCENES");
    return e && *e && *e != '0';
  }();
  static const bool hle_or_word = [] {
    const char* e = std::getenv("DASH_UIACTIVE_HLE");
    return e && *e && *e != '0';
  }();
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  // Défaut (palier C) : l'export de XAM seul. Mesuré (17/12, DASH_UIACTIVE_TRACE=1, suite « menus » + hub Sign In > profil, lr 9216F4C8,
  // 923165D8, 923165F4) : réponse de l'export = mot 81BFCB8C+164 à chaque changement, le HLE vaut 0 partout (en mode profil XAM toutes
  // les interfaces XamShow* vont à XAM, le compteur de boîtes du HLE ne bouge pas).
  if (!scenes && !hle_or_word && g_xam.load() && g_configured.load() && CallXamExport("XamIsUIActive", ctx, base)) {
    WatchModalWait(lr, ctx.r3.u32, base);
    return;
  }
  // Repli : XAM pas encore lié, export absent, ou DASH_UIACTIVE_HLE=1 / DASH_UIACTIVE_SCENES=1 (anciens critères).
  Dispatch(s, ctx, base);
  if (ctx.r3.u32 == 0 && g_xam.load() && g_configured.load()) {
    const bool xam_ui = scenes ? XamSceneAboveRest(base)
                               : __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + 0x81BFCB8Cu)) != 0;
    if (xam_ui) ctx.r3.u64 = 1;
  }
  WatchModalWait(lr, ctx.r3.u32, base);
}

// Avatar du hub : dash.xex lie sa propre bibliothèque d'avatar (rendu 3D par le Dashboard) et ne demande à XAM que l'état
// (XamAvatarInitialize, sub_923C4A4C) puis manifeste, assets et animations. Le HLE du runtime fait échouer XamAvatarInitialize
// (~0, xam_avatar.cpp) : l'octet « avatar prêt » 0x929BBAE4 reste nul, XAvatarGetManifestLocalUser (sub_923C5890) renvoie
// 0x8000FFFF sans appeler XAM, et le hub affiche l'avatar gris par défaut au lieu de l'avatar du profil. En mode profil XAM, ces
// imports sont servis par XAM recompilé (kAvatarImports, liste de base de Configure) : XAM lit les paquets système d'avatar
// (FFFE07DF0000000x, kernel_stfs.cpp) et le manifeste du profil (réglage 0x63E80044 du GPD). Hors mode profil XAM : HLE.
// Journal borné des appels, avec l'octet « avatar prêt » et, pour un manifeste, ses 16 premiers octets.
constexpr const char* kAvatarImports =
    "XamAvatarInitialize,XamAvatarShutdown,XamAvatarGetManifestLocalUser,XamAvatarGetManifestsByXuid,"
    "XamAvatarGetAssetsResultSize,XamAvatarGetAssets,XamAvatarGenerateMipMaps,XamAvatarSetCustomAsset,"
    "XamAvatarLoadAnimation,XamAvatarManifestGetBodyType,XamAvatarGetMetadataRandom";
// Capteur Kinect : statut, suivi du HUD, micro de discussion : servis par XAM recompilé (machine d'état du capteur, alimentée par le
// HLE noyau de kernel_kinect.cpp) et non par les stubs du runtime. XamNuiIsDeviceReady et XamIsNuiAutomationEnabled restent aux
// accroches de kernel_stubs.cpp (retour 0) : à rediriger quand ces deux accroches y seront retirées.
constexpr const char* kNuiImports =
    "XamNuiGetDeviceStatus,XamNuiHudGetEngagedTrackingID,XamNuiHudSetEngagedTrackingID,"
    "XamNuiPlayerEngagementUpdate,XamNuiSkeletonGetBestSkeletonIndex,XamNuiSkeletonScoreUpdate,XamNuiSetForceDeviceOff,"
    "XamNuiGetSupportString,XamNuiEnableChatMic,XamNuiIsChatMicEnabled,XamNuiIsDeviceReady,XamIsNuiAutomationEnabled";
bool ProfileModeXam();
void AvatarCall(Slot& s, PPCContext& ctx, uint8_t* base) {
  const uint32_t a3 = ctx.r3.u32, a4 = ctx.r4.u32, a5 = ctx.r5.u32;
  // XAM recompilé se charge en parallèle du Dashboard (dash_app_base.cpp) : un XamAvatarInitialize appelé avant Configure partait
  // au HLE (échec, puis XamAvatarShutdown ; mesuré au redémarrage, 2026-11-23). En mode profil XAM, on attend la liaison (15 s au plus,
  // une seule fois : si XAM n'est toujours pas lié, les appels suivants partent au HLE sans attendre).
  static std::atomic<bool> gave_up{false};
  if (!g_configured.load() && !gave_up.load() && ProfileModeXam()) {
    const auto t0 = std::chrono::steady_clock::now();
    while (!g_configured.load() && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(15))
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    if (!g_configured.load()) gave_up.store(true);
    RTLOG_INFO("[avatar] {} : attente du chargement de XAM recompilé ({} ms)", s.name,
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
  }
  const PPCContext in = ctx;
  Dispatch(s, ctx, base);
  // XamAvatarInitialize de XAM recompilé envoie le message 0x600001 à l'application système d'avatar (242, sub_8187B648) ; tant que
  // XAM n'a pas fini d'installer cette application, il renvoie E_INVALIDARG (0x80070057) et libère l'application (sub_81894AC8) : le
  // Dashboard appelle alors XamAvatarShutdown et garde l'avatar gris (2 démarrages sur 6, 2026-11-23). On redemande, 5 s au plus.
  if (std::string_view(s.name) == "XamAvatarInitialize" && s.guest.load() && ctx.r3.u32 == 0x80070057u) {
    const auto t0 = std::chrono::steady_clock::now();
    int tries = 1;
    while (ctx.r3.u32 == 0x80070057u && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5)) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
      ctx = in;
      Dispatch(s, ctx, base);
      ++tries;
    }
    RTLOG_INFO("[avatar] XamAvatarInitialize : E_INVALIDARG (application d'avatar de XAM pas prête), {} essais en {} ms -> 0x{:08X}",
                tries,
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count(), ctx.r3.u32);
  }
  // Journal borné : 8 XamAvatarLoadAnimation (une trentaine au démarrage), 128 appels des autres imports.
  static std::atomic<int> logged_anim{0}, logged{0};
  const bool anim = std::string_view(s.name) == "XamAvatarLoadAnimation";
  if (anim ? logged_anim.fetch_add(1) < 8 : logged.fetch_add(1) < 128) {
    std::string manifest;
    if (std::string_view(s.name) == "XamAvatarGetManifestLocalUser" && a4)
      for (int i = 0; i < 16; ++i) manifest += fmt::format("{:02X}", base[a4 + i]);
    RTLOG_INFO("[avatar] {}({:08X}, {:08X}, {:08X}) -> 0x{:08X} par {} ; avatar prêt (0x929BBAE4) = {}{}{}", s.name, a3, a4, a5,
                ctx.r3.u32, s.guest.load() ? "XAM recompilé" : "HLE", base[0x929BBAE4u], manifest.empty() ? "" : " ; manifeste ",
                manifest);
  }
}

bool ProfileModeXam() {
  static const bool on = [] {
    const char* m = std::getenv("DASH_PROFILE_MODE");
    return m && std::string_view(m) == "xam" && std::getenv("DASH_XAM_MODULE");
  }();
  return on;
}

std::atomic<bool> g_xam_navigate_pending{false};
void MarkXamNavigate() { g_xam_navigate_pending.store(true); }

bool XamNotifications() {
  static const bool on = [] {
    const auto hle = [](const char* var) {
      const char* e = std::getenv(var);
      return e && std::string_view(e) == "hle";
    };
    return dash::xamrt::TitleMode() || (ProfileModeXam() && !hle("DASH_XAM_NOTIFY") && !hle("DASH_XAM_IMPORTS"));
  }();
  return on;
}

namespace {
bool FamilyViaXam(const char* var) {
  const auto hle = [](const char* v) {
    const char* e = std::getenv(v);
    return e && std::string_view(e) == "hle";
  };
  return dash::xamrt::TitleMode() || (ProfileModeXam() && !hle(var) && !hle("DASH_XAM_IMPORTS"));
}
}  // namespace

bool ContentViaXam() {
  static const bool on = FamilyViaXam("DASH_XAM_CONTENT");
  return on;
}

bool GamesViaXam() {
  static const bool on = FamilyViaXam("DASH_XAM_GAMES");
  return on;
}

bool WaitXam() {
  const auto t0 = std::chrono::steady_clock::now();
  while (!g_configured.load()) {
    if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(15)) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}

void Notify(uint32_t id, uint32_t param) {
  runtime::system::KernelState* ks = RT_KERNEL_STATE();
  if (!ks) return;
  if (!XamNotifications()) {
    ks->BroadcastNotification(runtime::system::XNotificationID(id), param);
    return;
  }
  static std::mutex mu;
  static std::condition_variable cv;
  static std::deque<std::pair<uint32_t, uint32_t>> queue;
  static runtime::system::object_ref<runtime::system::XHostThread> thread;  // vit jusqu'à la fin du processus
  std::lock_guard<std::mutex> lock(mu);
  queue.emplace_back(id, param);
  cv.notify_one();
  if (thread) return;
  thread = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [] {
    if (!WaitXam()) RTLOG_ERROR("[notify] XAM recompilé non lié : diffusions de l'hôte perdues");
    for (;;) {
      std::pair<uint32_t, uint32_t> n;
      {
        std::unique_lock<std::mutex> l(mu);
        cv.wait(l, [] { return !queue.empty(); });
        n = queue.front();
        queue.pop_front();
      }
      auto* ts = runtime::exec::ThreadState::Get();
      if (!ts) continue;
      PPCContext ctx = *ts->context();
      ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
      ctx.r3.u64 = n.first;
      ctx.r4.u64 = n.second;
      const bool ok = CallXamExport("XNotifyBroadcast", ctx, RT_KERNEL_STATE()->memory()->virtual_membase());
      RTLOG_INFO("[notify] hôte : {:08X} paramètre {:08X} diffusée par XAM recompilé{}", n.first, n.second, ok ? "" : " (absent)");
    }
    return 0;
  }));
  thread->set_name("notifications hote");
  thread->Create();
}

bool CallTitleExport(const char* name, PPCContext& ctx, uint8_t* base) {
  WaitConfiguredForTitle(static_cast<uint32_t>(ctx.lr));
  if (!CallXamExport(name, ctx, base)) RefuseTitleImport(name, ctx);
  return true;
}

bool TitleXamProcedureAddress(PPCContext& ctx, uint8_t* base) {
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  if (!dash::xamrt::TitleMode() || dash::xamrt::InXamImage(lr) || !ctx.r3.u32 || !ctx.r4.u32 || !ctx.r5.u32) return false;
  runtime::system::KernelState* ks = RT_KERNEL_STATE();
  auto module = ks ? runtime::system::XModule::GetFromHModule(ks, base + ctx.r3.u32) : nullptr;
  if (!module || module->module_type() != runtime::system::XModule::ModuleType::kKernelModule || !module->Matches("xam.xex")) return false;
  WaitConfiguredForTitle(lr);
  runtime::system::UserModule* xam = g_xam.load();
  const uint32_t what = ctx.r4.u32;
  const bool by_name = (what & 0xFFFF0000u) != 0;
  const std::string name = by_name ? std::string(reinterpret_cast<const char*>(base + what)) : std::string();
  const uint32_t addr = !xam ? 0 : by_name ? xam->GetProcAddressByName(name) : xam->GetProcAddressByOrdinal(static_cast<uint16_t>(what));
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 32) {
    RTLOG_INFO("[xamredir] mode titre : XexGetProcedureAddress(xam.xex, {}) par le titre (lr=0x{:08X}) -> XAM recompilé 0x{:08X}",
                by_name ? name : std::to_string(what), lr, addr);
  }
  if (!addr) return false;   // export absent de XAM recompilé : comportement du noyau du runtime
  const uint32_t value = __builtin_bswap32(addr);
  std::memcpy(base + ctx.r5.u32, &value, 4);
  ctx.r3.u64 = 0;   // X_STATUS_SUCCESS
  return true;
}

bool CallXamExport(const char* name, PPCContext& ctx, uint8_t* base) {
  // Mode titre : un appel du titre attend la liaison de XAM (sinon le cache ci-dessous retiendrait « absent » pour toujours).
  WaitConfiguredForTitle(static_cast<uint32_t>(ctx.lr));
  if (!g_configured.load() && dash::xamrt::TitleMode()) return false;
  // XAM se charge en parallèle du titre : avant cela, ne rien mémoriser (« absent » resterait toute la session).
  if (!g_ks.load() || !g_xam.load() || !g_resolver.load()) return false;
  static std::mutex mu;
  static std::unordered_map<std::string, PPCFunc*> cache;
  PPCFunc* fn = nullptr;
  {
    std::lock_guard<std::mutex> lock(mu);
    auto it = cache.find(name);
    if (it == cache.end()) {
      runtime::system::KernelState* ks = g_ks.load();
      runtime::system::UserModule* xam = g_xam.load();
      const uint16_t ordinal = FindOrdinal(g_resolver.load(), name);
      const uint32_t addr = (ks && xam && ordinal) ? xam->GetProcAddressByOrdinal(ordinal) : 0;
      fn = addr ? ks->function_dispatcher()->GetFunction(addr) : nullptr;
      if (fn) RTLOG_INFO("[xamredir] {} (ordinal {}) -> XAM recompilé 0x{:08X} (mode profil XAM)", name, ordinal, addr);
      else RTLOG_WARN("[xamredir] {} : export absent de XAM recompilé, HLE", name);
      it = cache.emplace(name, fn).first;
    }
    fn = it->second;
  }
  if (!fn) return false;
  fn(ctx, base);
  return true;
}

// Contexte du Dashboard (XamSetDashContext / XamGetDashContext, kernel_stubs.cpp) : tenu par XAM recompilé en mode profil XAM, dès
// qu'il est lié ; sinon la copie locale.
bool DashContextViaXam() {
  static const bool off = [] { const char* e = std::getenv("DASH_DASHCTX_XAM"); return e && e[0] == '0'; }();  // diagnostic : ancienne copie locale
  return !off && g_configured.load() && ProfileModeXam();
}

// Vrai si l'adresse invitée (lr d'un appelant) appartient au module chargé de ce nom (ex. "hud.xex").
bool CallerInModule(uint32_t address, std::string_view module_name) {
  runtime::system::KernelState* ks = g_ks.load();
  if (!ks) return false;
  auto module = ks->GetModule(module_name, true);
  if (!module) return false;
  auto* user = static_cast<runtime::system::UserModule*>(module.get());
  return user->xex_module() && user->xex_module()->ContainsAddress(address);
}

// Question Xbox LIVE de signin.xex à la connexion d'un profil qui a un XUID en ligne : « An update may be required to connect to
// Xbox LIVE. [...] Do you want to sign in to Xbox LIVE? » (Yes/No, chaîne 0x1D de sa table ; sub_90109110, XamShowMessageBox
// au retour 0x9010917C). signin ne la pose que si le bit 0x4 de XCONFIG_USER_RETAIL_FLAGS (3/0x000C) est nul ; Oui pose ce bit
// (et 0x10000000) et XAM tente alors une connexion Xbox LIVE, qui échoue hors ligne (« One or more profiles aren't valid »,
// mesure du banc du 2026-11-27) ; Non connecte le profil hors ligne. Retour du Steam Deck du 2026-11-27 : boîte à chaque connexion.
// Ici la boîte n'est pas affichée : son rappel (r9, sub_90109078) est appelé tout de suite avec la réponse Non (bouton 1),
// comme si l'utilisateur l'avait choisie ; signin enchaîne la connexion hors ligne. DASH_LIVE_PROMPT=1 garde la question.
bool LivePromptAnsweredNo(ModuleImport& imp, PPCContext& ctx, uint8_t* base) {
  constexpr uint32_t kSigninLivePromptLr = 0x9010917Cu;
  static const bool keep = [] {
    const char* v = std::getenv("DASH_LIVE_PROMPT");
    return v && *v && *v != '0';
  }();
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  if (keep || lr != kSigninLivePromptLr || std::string_view(imp.name) != "XamShowMessageBox" ||
      !CallerInModule(lr, "signin.xex"))
    return false;
  runtime::system::KernelState* ks = g_ks.load();
  const uint32_t callback = ctx.r9.u32;
  PPCFunc* fn = (ks && callback) ? ks->function_dispatcher()->GetFunction(callback) : nullptr;
  if (!fn) {
    RTLOG_WARN("[xamredir] question Xbox LIVE de signin : rappel {:08X} introuvable, boîte affichée", callback);
    return false;
  }
  RTLOG_INFO("[xamredir] question Xbox LIVE de signin (lr {:08X}) : réponse Non donnée sans boîte (DASH_LIVE_PROMPT=1 la montre)", lr);
  PPCContext tmp = ctx;
  tmp.r1.u64 = ctx.r1.u32 - 0x100;
  tmp.r3.u64 = 1;  // bouton 1 = No
  tmp.lr = lr;
  fn(tmp, base);
  ctx.r3.u64 = 0;
  return true;
}

// Boîte d'erreur de démarrage du HUD en attente de fermeture (voir NoteBootErrorBox) : instant du signalement (0 = aucune),
// A déjà reçu par le HUD, prochain appui à donner.
std::atomic<int64_t> g_boot_box_ms{0}, g_boot_box_next_a{0};
std::atomic<bool> g_boot_box_pressed{false}, g_boot_box_down{false};
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void NoteBootErrorBox() {
  g_boot_box_pressed.store(false);
  g_boot_box_down.store(false);
  g_boot_box_next_a.store(NowMs() + 300);
  g_boot_box_ms.store(NowMs());
  RTLOG_INFO("[xamredir] boîte d'erreur de démarrage du HUD (ProcessDump.Xex absent) : masquée, fermeture par A au HUD");
}

bool BootErrorBoxPending(const uint8_t* base) {
  const int64_t at = g_boot_box_ms.load();
  if (!at) return false;
  // Fermée : le HUD a reçu un A (appui relâché depuis 300 ms au moins) et la pile de scènes de XAM (+36) est revenue à
  // la seule scène de boot. La profondeur seule ne suffit pas : elle vaut 2 puis 1 au démarrage, avant la boîte.
  const uint32_t depth = __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + 0x81BFCAE8u + 36));
  const bool closed = depth <= 1 && g_boot_box_pressed.load() && NowMs() >= g_boot_box_next_a.load() - 200;
  if (!closed && NowMs() - at < 15000) return true;
  g_boot_box_ms.store(0);
  RTLOG_INFO("[xamredir] boîte d'erreur de démarrage du HUD : {}", closed ? "fermée" : "toujours là après 15 s, abandon");
  return false;
}

// ---------------------------------------------------------------------------------------------------------------------
// PERSONNALISATION DE L'AVATAR : OPTION 2 (point d'appel unique, à remplacer par l'option 1 plus tard).
//
// XamLaunchAvatarEditor (ordinal 2011) relance le titre AvatarEditor.xex (\sep\20352400, 15 Mo), qui n'est pas recompilé :
// XexLoadExecutable le refuse (0xC0050005) et la personnalisation n'aboutit pas. Appelants : signin.xex (sub_901047C0,
// après XamAppUnloadStack), createprofile.xex (sub_90106500, idem), gamerprofile.xex (« Avatar » d'Edit Profile,
// sub_9010D2D0), hud.xex (0x913E7A70) et le MiniCreator lui-même (touche Y, sub_90102990 puis XamAppUnloadStack).
//
// Option 2 (ici) : l'écran de choix d'avatar (Guide.AvatarMiniCreator.xex, recompilé) s'ouvre à la place, par l'export
// XamShowAvatarMiniCreatorUI (ordinal 1700) de XAM recompilé, mode 2 (celui de signin.xex). Aucun changement de titre.
// Si XAM refuse l'ouverture (ERROR_ACCESS_DENIED : une interface système se ferme encore), elle est réessayée depuis un fil
// invité de l'hôte (ReopenAvatarChooserLater). Depuis le MiniCreator (touche Y, suivie de son XamAppUnloadStack), elle
// attend en plus que le module soit déchargé : ouvert avant, le nouvel écran serait vidé avec la pile (mesure du
// 2026-11-23 : appel synchrone après XamAppUnloadStack -> 5). Pas de boucle : le MiniCreator n'appelle
// XamLaunchAvatarEditor que sur Y.
//
// Option 1 (à venir, AvatarEditor.xex recompilé) : supprimer l'appel à AvatarEditorOption2 dans CallModuleImport ;
// l'import retombe sur l'export 2011 de XAM recompilé (relance du titre AvatarEditor).
// ---------------------------------------------------------------------------------------------------------------------
constexpr std::string_view kAvatarMiniCreator = "Guide.AvatarMiniCreator.xex";
constexpr uint32_t kErrorAccessDenied = 5;

// XamShowAvatarMiniCreatorUI(utilisateur, 2) ; renvoie le code Win32 de XAM (0 : écran demandé).
uint32_t ShowAvatarChooser(uint32_t user, PPCContext& ctx, uint8_t* base) {
  static ModuleImport show{"XamShowAvatarMiniCreatorUI", 1700};
  ctx.r3.u64 = user;
  ctx.r4.u64 = 2;
  CallModuleImport(show, ctx, base);
  RTLOG_INFO("[avatar] option 2 : XamShowAvatarMiniCreatorUI(utilisateur {}, 2) -> {}", user, ctx.r3.u32);
  return ctx.r3.u32;
}

// Ouverture différée, depuis un fil invité de l'hôte : attend que le MiniCreator soit déchargé, puis réessaie tant que XAM
// répond ERROR_ACCESS_DENIED (borne : 5 s).
void ReopenAvatarChooserLater(uint32_t user) {
  runtime::system::KernelState* ks = g_ks.load();
  if (!ks) return;
  static std::mutex mu;
  static std::vector<runtime::system::object_ref<runtime::system::XHostThread>> hosts;  // un fil par demande (rare), gardé
  std::lock_guard<std::mutex> lock(mu);
  hosts.emplace_back(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks, user] {
    auto* ts = runtime::exec::ThreadState::Get();
    if (!ts) return 0;
    uint8_t* base = ks->memory()->virtual_membase();
    for (int i = 0; i < 50; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      if (ks->GetModule(kAvatarMiniCreator, true)) continue;  // MiniCreator encore chargé : la pile se vide
      PPCContext ctx = *ts->context();
      ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
      if (ShowAvatarChooser(user, ctx, base) != kErrorAccessDenied) return 0;
    }
    RTLOG_WARN("[avatar] option 2 : choix d'avatar non rouvert (XAM occupé après 5 s)");
    return 0;
  }));
  hosts.back()->set_name("XAM choix d'avatar");
  hosts.back()->Create();
}

// Données de lancement de XamLaunchAvatarEditor (XAM 13604, 0x818B7C20) : 268 octets (0x10C) gros-boutiste, +0 'EPIX', +4 indice de
// l'utilisateur (r3), +8 r4, +12 chaîne large optionnelle (r5, 127 caractères au plus). Elles passent à l'éditeur, qui les lit par
// XamLoaderGetLaunchData (0x920C9A88), avec les comptes connectés (session). Vrai si l'éditeur est lancé (ne revient pas).
bool LaunchAvatarEditorProcess(uint32_t user, PPCContext& ctx, uint8_t* base) {
  if (!dash::launch::EditorInProcess() && dash::launch::AvatarEditorExe().empty()) return false;
  dash::session::Session s;
  s.xuid = dash::session::SignedInXuids(ctx, base);
  s.launch.assign(0x10C, 0);
  auto put32 = [&](size_t off, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.launch[off + i] = uint8_t(v >> (24 - 8 * i));
  };
  put32(0, 0x45504958u);  // 'EPIX'
  put32(4, user);
  put32(8, ctx.r4.u32);
  if (ctx.r5.u32) {
    const auto* src = reinterpret_cast<const uint16_t*>(base + ctx.r5.u32);  // déjà gros-boutiste en mémoire invitée
    for (size_t i = 0; i < 127 && src[i]; ++i) std::memcpy(&s.launch[12 + 2 * i], &src[i], 2);
  }
  if (dash::launch::EditorInProcess()) {  // même processus : XAM résident garde les comptes, les données passent par son chargeur
    dash::launch::SetXamLaunchData(s.launch);
    return dash::launch::LaunchAvatarEditor();
  }
  dash::session::Write(s);
  RTLOG_INFO("[avatar] XamLaunchAvatarEditor(utilisateur {}) : lancement de l'éditeur d'avatar (exécutable séparé)", user);
  return dash::launch::LaunchAvatarEditor();
}

// Variante de XdfLaunchNewImageFromCache : dash.xex fournit déjà les données de lancement 'EPIX' (0x10C octets).
bool LaunchAvatarEditorWithData(const uint8_t* data, uint32_t size, PPCContext& ctx, uint8_t* base) {
  if (!dash::launch::EditorInProcess() && dash::launch::AvatarEditorExe().empty()) return false;
  dash::session::Session s;
  s.xuid = dash::session::SignedInXuids(ctx, base);
  s.launch.assign(data, data + size);
  if (dash::launch::EditorInProcess()) {
    dash::launch::SetXamLaunchData(s.launch);
    return dash::launch::LaunchAvatarEditor();
  }
  dash::session::Write(s);
  RTLOG_INFO("[avatar] XdfLaunchNewImageFromCache(AvatarEditor.xex) : lancement de l'éditeur d'avatar (exécutable séparé)");
  return dash::launch::LaunchAvatarEditor();
}

// « Kinect ID » du Kinect Hub : même lancement (données 'EPIX' de dash.xex), titre BiometricSetup.xex = exécutable `biometric`.
bool LaunchBiometricWithData(const uint8_t* data, uint32_t size, PPCContext& ctx, uint8_t* base) {
  if (dash::launch::BiometricSetupExe().empty()) return false;
  dash::session::Session s;
  s.xuid = dash::session::SignedInXuids(ctx, base);
  s.launch.assign(data, data + size);
  dash::session::Write(s);
  RTLOG_INFO("[nui] XdfLaunchNewImageFromCache(BiometricSetup.xex) : lancement de Kinect ID (exécutable séparé)");
  return dash::launch::LaunchBiometricSetup();
}

// Vrai si l'import a été servi ici (XamLaunchAvatarEditor).
bool AvatarEditorOption2(ModuleImport& imp, PPCContext& ctx, uint8_t* base) {
  if (std::string_view(imp.name) != "XamLaunchAvatarEditor") return false;
  const uint32_t user = ctx.r3.u32;
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  if (CallerInModule(lr, kAvatarMiniCreator)) {
    // « Customize » (Y) : l'éditeur réel ; sans lui, le choix d'avatar est rouvert.
    if (LaunchAvatarEditorProcess(user, ctx, base)) {
      ctx.r3.u64 = 0;
      return true;
    }
    RTLOG_INFO("[avatar] XamLaunchAvatarEditor(utilisateur {}) depuis le MiniCreator lr={:08X} : choix rouvert après "
                "son déchargement (option 2)", user, lr);
    ReopenAvatarChooserLater(user);
    ctx.r3.u64 = 0;
    return true;
  }
  // Éditeur réel (exécutable séparé) pour « Customize Avatar » et « Avatar » d'Edit Profile ; les flux de signin.xex (profil sans avatar) et de
  // createprofile.xex gardent l'écran de choix du MiniCreator (option 2).
  const bool old_flow = CallerInModule(lr, "signin.xex") || CallerInModule(lr, "createprofile.xex");
  if (!old_flow && LaunchAvatarEditorProcess(user, ctx, base)) {  // ne revient pas : le Dashboard cède la place à l'éditeur
    ctx.r3.u64 = 0;
    return true;
  }
  if (old_flow)
    RTLOG_INFO("[avatar] XamLaunchAvatarEditor(utilisateur {}) lr={:08X} : flux signin/createprofile -> choix d'avatar du MiniCreator (option 2)", user, lr);
  else
    RTLOG_WARN("[avatar] XamLaunchAvatarEditor(utilisateur {}) lr={:08X} : exécutable `avatar` absent ou lancement refusé, REPLI sur le "
                "choix d'avatar du MiniCreator (option 2)", user, lr);
  const uint32_t err = ShowAvatarChooser(user, ctx, base);
  if (err == kErrorAccessDenied) {
    ReopenAvatarChooserLater(user);
    ctx.r3.u64 = 0;
    return true;
  }
  // Code Win32 positif converti en HRESULT, comme createprofile.xex (sub_90106480) : les appelants testent r3 < 0.
  if (ctx.r3.s32 > 0) ctx.r3.u64 = 0x80070000u | (err & 0xFFFFu);
  return true;
}

struct LaunchCopy {
  std::mutex mu;
  std::vector<uint8_t> data;
};
LaunchCopy& ModuleLaunchData() {
  static LaunchCopy* c = new LaunchCopy;
  return *c;
}

// Choix du périphérique de sauvegarde demandé par un jeu Kinect (r3 squelette, r4 joueur, r5 type, r6 drapeaux, r7 octets, r8 périphérique
// rendu, r9 XOVERLAPPED) : arguments, retour et résultat asynchrone. Kinect Adventures! affiche « NO STORAGE DEVICE » sur tout échec.
std::atomic<uint32_t> g_selector_overlapped{0}, g_selector_device{0};
void LogDeviceSelectorResult(const uint8_t* base) {
  const uint32_t overlapped = g_selector_overlapped.load(std::memory_order_relaxed);
  if (!overlapped) return;
  const auto rd = [base](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const volatile uint32_t*>(base + a)); };
  const uint32_t status = rd(overlapped);
  if (status == 997) return;  // ERROR_IO_PENDING
  uint32_t expected = overlapped;
  if (!g_selector_overlapped.compare_exchange_strong(expected, 0)) return;
  RTLOG_INFO("[stockage] sélecteur de périphérique : résultat {:08X}, erreur étendue {:08X}, périphérique {:08X}", status, rd(overlapped + 24),
             rd(g_selector_device.load()));
}
void CallDeviceSelector(PPCFunc* fn, PPCContext& ctx, uint8_t* base) {
  const uint32_t skeleton = ctx.r3.u32, user = ctx.r4.u32, type = ctx.r5.u32, flags = ctx.r6.u32, device = ctx.r8.u32, overlapped = ctx.r9.u32;
  const uint64_t bytes = ctx.r7.u64;
  fn(ctx, base);
  RTLOG_INFO("[stockage] sélecteur de périphérique (Kinect) : squelette {:X}, joueur {}, type {}, drapeaux {:08X}, {} octets -> {}", skeleton,
             user, type, flags, bytes, ctx.r3.u32);
  if (ctx.r3.u32 != 997 && ctx.r3.u32 != 0) {
    // Refus immédiat : 5 si XamNuiHudIsEnabled (81882C18) dit non (pas d'objet HUD, octet +80 nul, ou bit 1 du masque absent) ou si la
    // place de l'interface (81BFCAE8) est prise ; 0x65B si le HUD refuse le squelette (81882B88).
    const auto word = [&](uint32_t at) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + at)); };
    const uint32_t hud = word(0x81BFB4B0);
    RTLOG_WARN("[stockage] sélecteur refusé : HUD Kinect {:08X} (actif {}, +81 = {}), masque {:08X}, place de l'interface {:X}, {:X}", hud,
               hud ? base[hud + 80] : 0, hud ? base[hud + 81] : 0, word(0x81C2B2AC), word(0x81BFCAE8), word(0x81BFCB8C));
  }
  if (ctx.r3.u32 == 997 && overlapped && device) {
    g_selector_device.store(device);
    g_selector_overlapped.store(overlapped);
  }
}

void CallModuleImport(ModuleImport& imp, PPCContext& ctx, uint8_t* base) {
  PPCFunc* fn = imp.fn.load();
  if (!fn) {
    WaitConfiguredForTitle(static_cast<uint32_t>(ctx.lr));  // mode titre : appel du titre retenu jusqu'à la liaison de XAM
    runtime::system::KernelState* ks = g_ks.load();
    runtime::system::UserModule* xam = g_xam.load();
    uint32_t addr = 0;
    if (ks && xam) {
      addr = xam->GetProcAddressByOrdinal(imp.ordinal);
      fn = addr ? ks->function_dispatcher()->GetFunction(addr) : nullptr;
    }
    bool cacheable = true;
    if (fn) {
      imp.guest.store(true);
    } else if (dash::xamrt::TitleMode() && (g_configured.load() || !dash::xamrt::InXamImage(static_cast<uint32_t>(ctx.lr)))) {
      // Mode titre : pas de repli HLE (voir RefuseTitleImport). Seuls les appels de XAM lui-même avant sa liaison (DllMain) gardent le
      // repli ci-dessous, comme dans le Dashboard.
      RefuseTitleImport(imp.name, ctx);
      return;
    } else {
      // Repli : HLE du runtime via RTLD_NEXT (FindHle). dlsym(RTLD_DEFAULT) renverrait le hook de l'exécutable lui-même
      // (récursion infinie). Tant que XAM recompilé n'est pas chargé, le repli n'est pas mémorisé (nouvelle tentative).
      cacheable = ks && xam;
      fn = FindHle(std::string("__imp__") + imp.name);
      if (cacheable) {
        RTLOG_WARN("[xamredir] module : {} (ordinal {}) absent de XAM recompilé, repli {}", imp.name, imp.ordinal,
                    fn ? "HLE" : "aucun (retour 0)");
      }
      if (!fn) {
        ctx.r3.u64 = 0;
        return;
      }
    }
    if (cacheable) {
      imp.fn.store(fn);
    }
  }
  if (std::string_view(imp.name) == "XamProfileCreate") g_profile_created.store(true);
  const uint64_t n = imp.calls.fetch_add(1) + 1;
  if (n == 1) {
    RTLOG_INFO("[xamredir] module : {} (ordinal {}) : appel 1 par {}, lr={:08X}", imp.name, imp.ordinal,
                imp.guest.load() ? "XAM recompilé" : "HLE", static_cast<uint32_t>(ctx.lr));
  }
  LogDeviceSelectorResult(base);
  if (std::string_view(imp.name) == "XamShowNuiDeviceSelectorUI") {
    CallDeviceSelector(fn, ctx, base);
    return;
  }
  if (AvatarEditorOption2(imp, ctx, base)) return;  // personnalisation de l'avatar : option 2 (voir plus haut)
  if (LivePromptAnsweredNo(imp, ctx, base)) return;  // question « sign in to Xbox LIVE? » de signin.xex : Non (voir plus haut)
  if (std::string_view(imp.name) == "XamAppUnloadSelf")
    RTLOG_INFO("[xamredir] XamAppUnloadSelf lr={:08X}", (uint32_t)ctx.lr);  // 0x913EC1A4 : sub_913EC0C8 (+92 = 0) ; sinon sub_913EA4C0
  // Données de lancement d'une application système (Kinect Tuner, sub_9010F3F0 : {+4 = 0x3F} puis XNotifyBroadcast 0x80040016 et
  // XamAppUnloadStack) : copie gardée pour la relecture de dash (XamLoaderGetLaunchData). Mesuré Deck 6/12 : l'état du chargeur de XAM
  // ne les a plus à la relecture (décharge de la pile entre-temps ?) -> 0x490 et retour au menu principal au lieu de la calibration audio.
  if (std::string_view(imp.name) == "XamLoaderSetLaunchData" && ctx.r3.u32 && ctx.r4.u32 && ctx.r4.u32 <= 0x1000) {
    std::lock_guard<std::mutex> l(ModuleLaunchData().mu);
    ModuleLaunchData().data.assign(base + ctx.r3.u32, base + ctx.r3.u32 + ctx.r4.u32);
    RTLOG_INFO("[launch] XamLoaderSetLaunchData par un module ({} o, commande +4 = {:08X}, lr {:08X}) : copie gardée", ctx.r4.u32,
                ctx.r4.u32 >= 8 ? __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + ctx.r3.u32 + 4)) : 0u, (uint32_t)ctx.lr);
  }
  // Frappes données au HUD (XamInputGetKeystrokeHud(utilisateur, X_INPUT_KEYSTROKE*)) : journal de chaque réponse non vide.
  if (std::string_view(imp.name) == "XamInputGetKeystrokeHud") {
    const uint32_t user = ctx.r3.u32, out = ctx.r4.u32;
    // Boîte d'erreur de démarrage en attente (masquée par le compositeur) : A enfoncé puis relâché, redonné tant qu'elle
    // reste empilée (un appui donné avant que la scène soit prête est perdu). DASH_HUD_MSGBOX_KEEP=1 la laisse ouverte.
    if (out && BootErrorBoxPending(base) && NowMs() >= g_boot_box_next_a.load() && !std::getenv("DASH_HUD_MSGBOX_KEEP")) {
      const bool down = !g_boot_box_down.load();
      g_boot_box_down.store(down);
      if (!down) {
        g_boot_box_next_a.store(NowMs() + 500);
        g_boot_box_pressed.store(true);
      }
      uint8_t* k = base + out;
      k[0] = 0x58; k[1] = 0x00; k[2] = 0; k[3] = 0;  // VK_PAD_A
      k[4] = 0; k[5] = down ? 0x01 : 0x02;           // XINPUT_KEYSTROKE_KEYDOWN / KEYUP
      k[6] = static_cast<uint8_t>(user); k[7] = 0;
      ctx.r3.u64 = 0;
      RTLOG_INFO("[xamredir] boîte de démarrage du HUD : A {}", down ? "enfoncé" : "relâché");
      return;
    }
    fn(ctx, base);
    if (ctx.r3.u32 != 0x10D2 && out) {
      const uint8_t* k = base + out;
      RTLOG_INFO("[xamredir] XamInputGetKeystrokeHud(utilisateur {}) = 0x{:X} : VirtualKey=0x{:04X} unicode=0x{:04X} "
                  "flags=0x{:04X} utilisateur={} hid=0x{:02X}",
                  user, ctx.r3.u32, (k[0] << 8) | k[1], (k[2] << 8) | k[3], (k[4] << 8) | k[5], k[6], k[7]);
    }
    return;
  }
  // Choix d'un avatar (MiniCreator, XamAvatarSetManifest) : XAM écrit le manifeste dans le GPD du profil ; le HLE garde l'ancien
  // (ou aucun : silhouette grise dans My Xbox). La copie donnée au HLE est relue aux prochaines lectures du réglage.
  if (std::string_view(imp.name) == "XamAvatarSetManifest") {
    fn(ctx, base);
    NoteAvatarManifestChanged(ctx.r3.u32);
    return;
  }
  // DASH_XAM_TRACE_MODULE=<n> : journalise les n premiers appels de module (arguments r3..r6, retour r3), diagnostic.
  static const long trace_max = [] {
    const char* e = std::getenv("DASH_XAM_TRACE_MODULE");
    return e && *e ? std::atol(e) : 0L;
  }();
  static std::atomic<long> trace_n{0};
  if (trace_max > 0 && trace_n.fetch_add(1) < trace_max) {
    const uint32_t a3 = ctx.r3.u32, a4 = ctx.r4.u32, a5 = ctx.r5.u32, a6 = ctx.r6.u32;
    fn(ctx, base);
    RTLOG_INFO("[xamtrace] {}({:08X}, {:08X}, {:08X}, {:08X}) -> {:08X}", imp.name, a3, a4, a5, a6, ctx.r3.u32);
    return;
  }
  fn(ctx, base);
}

// Imports de dash.xex sans accroche de common/ (dash_xam_imports.cpp, produit par tools/gen_title_xam_imports.py --dashboard) : en mode
// profil XAM ils vont à XAM recompilé, comme sur la console ; sinon (Dashboard sans XAM) et pour les noms de DASH_XAM_NOREDIRECT (ou tous
// avec DASH_XAM_IMPORTS=hle, comparaison) au HLE du runtime. Un appel du Dashboard qui précède la liaison de XAM (chargement
// asynchrone) l'attend, 15 s au plus : une poignée créée par le HLE ne doit pas arriver ensuite à XAM.
void CallDashImport(ModuleImport& imp, PPCContext& ctx, uint8_t* base) {
  static const bool all_hle = [] {
    const char* e = std::getenv("DASH_XAM_IMPORTS");
    return !ProfileModeXam() || (e && std::string_view(e) == "hle");
  }();
  static const std::vector<std::string> off = [] {
    const char* e = std::getenv("DASH_XAM_NOREDIRECT");
    return e ? SplitList(e) : std::vector<std::string>{};
  }();
  if (all_hle || (!off.empty() && std::find(off.begin(), off.end(), imp.name) != off.end())) {
    PPCFunc* hle = imp.fn.load();
    if (!hle) {
      hle = FindHle(std::string("__imp__") + imp.name);
      if (!hle) {
        ctx.r3.u64 = 0;
        return;
      }
      imp.fn.store(hle);
    }
    hle(ctx, base);
    return;
  }
  if (!g_configured.load() && !dash::xamrt::InXamImage(static_cast<uint32_t>(ctx.lr))) {
    static std::atomic<bool> gave_up{false};
    const auto t0 = std::chrono::steady_clock::now();
    while (!gave_up.load() && !g_configured.load()) {
      if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(15)) {
        gave_up.store(true);
        RTLOG_ERROR("[xamredir] XAM recompilé toujours pas lié après 15 s : imports du Dashboard au HLE ({})", imp.name);
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  const bool first = imp.calls.load() == 0;
  const uint32_t a3 = ctx.r3.u32, a4 = ctx.r4.u32, a5 = ctx.r5.u32;
  CallModuleImport(imp, ctx, base);
  // Premier appel de chaque import : arguments et retour, pour comparer avec le HLE.
  if (first) RTLOG_INFO("[xamdash] {}({:08X}, {:08X}, {:08X}) -> {:08X}", imp.name, a3, a4, a5, ctx.r3.u32);
}

void Configure(runtime::system::KernelState* ks, runtime::exec::ExportResolver* resolver,
               runtime::system::UserModule* xam) {
  g_ks.store(ks);
  g_xam.store(xam);
  g_resolver.store(resolver);
  // Mode profil XAM : les imports de session utilisateur du Dashboard sont servis par XAM recompilé (en plus de DASH_XAM_REDIRECT).
  // Palier N5 : hors mode profil, la boîte de message du HUD est quand même redirigée dès que XAM recompilé est chargé
  // (fonction purement d'interface, sans sémantique de profil — socle de dash_xam_hud_ui.cpp).
  static std::string redirect_list;
  if (dash::xamrt::TitleMode()) {
    // Mode titre (jeu hébergeant XAM) : TOUS les imports à accroche de common/ vont à XAM recompilé ; les autres imports xam.xex du titre
    // sont routés par le fichier généré du jeu (tools/gen_title_xam_imports.py, CallModuleImport).
    redirect_list.clear();
    for (Slot* slot : Slots()) {
      if (!redirect_list.empty()) redirect_list += ",";
      redirect_list += slot->name;
    }
    RTLOG_INFO("[xamredir] mode titre : {} imports à accroche de common/ redirigés vers XAM recompilé", Slots().size());
  } else if (ProfileModeXam()) {
    redirect_list = "XGetVideoMode,XamUserGetXUID,XamUserGetSigninState,XamUserLogon,XamUserLogonEx,XamUserCheckPrivilege,XamUserIsOnlineEnabled,"
                    "XamShowMessageBoxUI,XamShowMessageBoxUIEx,"
                    "XamShowKeyboardUI,XamShowSigninUI,XamShowSigninUIp,XamShowCreateProfileUI,XamShowDeviceSelectorUI,"
                    "XamShowGamerCardUIForXUID,XamShowGuideUI,"
                    "XamShowAchievementsUIEx,XamShowGamerCardUI,XNotifyQueueUI,"
                    // Kinect Tuner des réglages du Dashboard (sub_92305A70 : mode 0x840000, sub_92267068 : 0x40000) : XAM charge
                    // Guide.NuiTroubleshooter.xex (recompilé) ; le HLE du runtime rendait 0 sans rien afficher (Deck, 1er/12).
                    "XamShowNuiTroubleshooterUI,"
                    // Guide Kinect (geste du bras gauche à 45°) : XAM diffuse 0x6001A (relayée vers le HLE, xam_notify_patch.cpp), dash
                    // (sub_92172D30) appelle XamShowNuiGuideUI ; le runtime n'en a qu'un bouchon (rien d'affiché, Deck 5/12).
                    "XamShowNuiGuideUI,"
                    // « Sign in » du Kinect Hub (dash.nuihub) : XamShowNuiSigninUI partait au bouchon du runtime (rien, Deck 5/12).
                    "XamShowNuiSigninUI,"
                    "XamAppUnloadStack,XamFormatDateString,XamFormatTimeString,"
                    "XGetLanguage,"  // runtime : toujours l'anglais ; XAM lit XConfig 3/0x0009 (réglage Language, persisté)
                    // Famille des tâches : XamTask{GetAttributes,GetCurrentTask,Modify} vont à XAM (dash_xam_imports.cpp).
                    "XamTaskCloseHandle,"
                    // Manettes : XAM lit et fait vibrer par XInputd* (kernel_xinputd.cpp).
                    "XamInputGetState,XamInputGetKeystrokeEx,XamInputGetCapabilities,XamInputSetState,"
                    "XGetAVPack,XGetVideoStandard,"
                    "XamLoaderGetDvdTrayState,XamLoaderSetLaunchData,XamLoaderTerminateTitle,"
                    "XamUserAreUsersFriends,XamUserReadProfileSettings,XamUserReadProfileSettingsEx,XamWriteGamerTile,"
                    "XamVoiceCreate,XamVoiceClose,XamVoiceHeadsetPresent,XamVoiceSubmitPacket,"
                    // Interfaces Live / amis / invitations : hors ligne, XAM rend un code de refus sans ouvrir de fenêtre.
                    "XamResumeUpdaterUI,XamShowFriendRequestUI,XamShowGamesUI,XamShowGoldUpgradeUI,XamShowJoinPartyUI,"
                    "XamShowJoinSessionInProgressUI,XamShowLiveSignupUI,XamShowLiveUpsellUI,XamShowMarketplaceUI,"
                    "XamShowMarketplaceUIEx,XamShowMessageComposeUI,XamShowMessagesUI,XamShowNuiFriendsUI,XamShowNuiGamesUI,"
                    "XamShowNuiHardwareRequiredUI,XamShowNuiMessageBoxUI,XamShowPasscodeVerifyUI,XamShowPasscodeVerifyUIEx,"
                    "XamShowPrivateChatInviteUI,XamShowVideoChatInviteUI,";
    redirect_list += kAvatarImports;
    redirect_list += std::string(",") + kNuiImports;
    if (XamNotifications()) redirect_list += ",XNotifyGetNext";
    if (ContentViaXam())
      redirect_list += ",XamContentCreate,XamContentCreateDeviceEnumerator,XamContentDelete,XamContentGetDeviceState";
    if (const char* e = std::getenv("DASH_XAM_REDIRECT"); e && *e) redirect_list += std::string(",") + e;
    RTLOG_INFO("[xamredir] DASH_PROFILE_MODE=xam : redirections {}", redirect_list);
  } else {
    redirect_list = "XamShowMessageBoxUI,XamShowMessageBoxUIEx";
    if (const char* e = std::getenv("DASH_XAM_REDIRECT"); e && *e) redirect_list += std::string(",") + e;
    RTLOG_INFO("[xamredir] redirections de base (boîte de message du HUD) + DASH_XAM_REDIRECT : {}", redirect_list);
  }
  // DASH_XAM_NOREDIRECT=<nom>[,<nom>...] : retire des redirections, pour mesurer l'effet d'une
  // seule d'entre elles. Sert au diagnostic (ex. XamShowMessageBoxUI, bloquante : si XAM ne
  // l'affiche pas, le Dashboard l'attend indefiniment et n'atteint jamais son propre XUI).
  if (const char* nr = std::getenv("DASH_XAM_NOREDIRECT"); nr && *nr) {
    std::string kept;
    for (const std::string& name : SplitList(redirect_list.c_str())) {
      bool drop = false;
      for (const std::string& skip : SplitList(nr))
        if (skip == name) drop = true;
      if (drop) {
        RTLOG_INFO("[xamredir] {} : redirection RETIREE (DASH_XAM_NOREDIRECT)", name);
        continue;
      }
      if (!kept.empty()) kept += ",";
      kept += name;
    }
    redirect_list = kept;
  }
  const char* env = redirect_list.c_str();
  if (!xam) {
    RTLOG_WARN("[xamredir] module XAM absent : aucune redirection");
  } else {
    for (const std::string& name : SplitList(env)) {
      Slot* s = FindSlot(name);
      if (!s) {
        RTLOG_WARN("[xamredir] {} : pas de hook dans common/src/dash_xam_redirect.cpp", name);
        continue;
      }
      const uint16_t ordinal = FindOrdinal(resolver, name);
      const uint32_t addr = ordinal ? xam->GetProcAddressByOrdinal(ordinal) : 0;
      PPCFunc* fn = addr ? ks->function_dispatcher()->GetFunction(addr) : nullptr;
      if (!fn) {
        RTLOG_WARN("[xamredir] {} (ordinal {}) : export absent de XAM recompilé", name, ordinal);
        continue;
      }
      s->guest_addr.store(addr);
      s->guest.store(fn);
      RTLOG_INFO("[xamredir] {} (ordinal {}) -> XAM recompilé 0x{:08X}", name, ordinal, addr);
    }
  }
  // Avant de libérer les appels du titre : XAM doit savoir qu'un titre est chargé.
  if (dash::xamrt::TitleMode() && xam) NotifyTitleLoaded(ks);
  g_configured.store(true);

  // DASH_XAM_EXPORTS=<ordinal,...> : journalise l'adresse invitée de ces exports de XAM recompilé (diagnostic, désassemblage).
  if (const char* e = std::getenv("DASH_XAM_EXPORTS"); e && *e && xam) {
    for (const std::string& o : SplitList(e)) {
      const uint16_t ordinal = static_cast<uint16_t>(std::atoi(o.c_str()));
      RTLOG_INFO("[xamredir] export XAM ordinal {} = 0x{:08X}", ordinal, xam->GetProcAddressByOrdinal(ordinal));
    }
  }

  StartTestThread(ks, "DASH_TEST_SIGNIN", "XAM test signin",
                  [](runtime::system::KernelState* k) { RunUiCallTest(k, "XamShowSigninUI", 1, 0); });
  StartTestThread(ks, "DASH_TEST_UI", "XAM test ui", [](runtime::system::KernelState* k) { RunUiCallEnv(k); });
  StartTestThread(ks, "DASH_TEST_ACHIEVEMENT", "XAM test succes", RunAchievementTest);
  // DASH_TEST_NAV=<secondes> + DASH_TEST_NAV_PARAM=<hex> (DIAGNOSTIC) : diffuse au Dashboard 0x80040016 (navigation demandée par XAM :
  // Guide > bibliothèques 0x2F, Kinect Tuner du Guide 0x3F) comme xam_notify_patch.cpp.
  StartTestThread(ks, "DASH_TEST_NAV", "XAM test nav", [](runtime::system::KernelState* k) {
    const char* p = std::getenv("DASH_TEST_NAV_PARAM");
    const uint32_t param = p ? static_cast<uint32_t>(std::strtoul(p, nullptr, 16)) : 0x3F;
    // Données de lancement {+4 = paramètre} déposées dans XAM recompilé, comme le Kinect Tuner du Guide (sub_9010F3F0).
    if (auto* ts = runtime::exec::ThreadState::Get()) {
      uint8_t* base = k->memory()->virtual_membase();
      const uint32_t data = RT_KERNEL_MEMORY()->SystemHeapAlloc(1020);
      std::memset(base + data, 0, 1020);
      *reinterpret_cast<uint32_t*>(base + data + 4) = __builtin_bswap32(param & 0xFFFF);
      // DASH_TEST_NAV_LEX=<module> : champs du Tuner pour la commande 0x3F (Guide.NuiTroubleshooter.xex) : +12 nom du module (64 o),
      // +76 taille = 16, +80 "XDASHLAUNCHDATA" ; sans eux sub_9216B740 échoue (0x80070057) et dash montre l'accueil.
      if (const char* lex = std::getenv("DASH_TEST_NAV_LEX"); lex && *lex) {
        std::strncpy(reinterpret_cast<char*>(base + data + 12), lex, 63);
        *reinterpret_cast<uint32_t*>(base + data + 76) = __builtin_bswap32(16);
        std::memcpy(base + data + 80, "XDASHLAUNCHDATA", 16);
      }
      PPCContext ctx = *ts->context();
      ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
      ctx.r3.u64 = data;
      ctx.r4.u64 = 1020;
      const bool ok = CallXamExport("XamLoaderSetLaunchData", ctx, base);
      RTLOG_INFO("[nav] test : XamLoaderSetLaunchData de XAM recompilé {} -> {:08X}", ok ? "appelé" : "absent", ctx.r3.u32);
    }
    RTLOG_INFO("[nav] test : XNotifyBroadcast 80040016 paramètre {:08X}", param);
    // XAM natif : le drapeau est posé par la diffusion elle-même (xam_notify_patch.cpp), comme pour le vrai Tuner.
    if (!XamNotifications()) MarkXamNavigate();
    Notify(0x80040016u, param);
  });
  // DASH_TEST_XNOTIFY=<secondes> + DASH_TEST_XNOTIFY_ID=<hex> [+ _PARAM] (DIAGNOSTIC) : XNotifyBroadcast de XAM recompilé, comme
  // une diffusion de XAM (Guide Kinect : 6001A, fin du geste du bras ; relais vers dash : xam_notify_patch.cpp).
  StartTestThread(ks, "DASH_TEST_XNOTIFY", "XAM test xnotify", [](runtime::system::KernelState* k) {
    const char* i = std::getenv("DASH_TEST_XNOTIFY_ID");
    const char* p = std::getenv("DASH_TEST_XNOTIFY_PARAM");
    const uint32_t id = i ? static_cast<uint32_t>(std::strtoul(i, nullptr, 16)) : 0x6001Au;
    const uint32_t param = p ? static_cast<uint32_t>(std::strtoul(p, nullptr, 16)) : 0;
    // DASH_TEST_XNOTIFY_HOST=1 : diffusion par le runtime (écouteurs de dash.xex) au lieu de XAM recompilé.
    if (std::getenv("DASH_TEST_XNOTIFY_HOST")) {   // ID = liste « a,b,c » : une diffusion toutes les 6 s
      for (const char* q = i; q && *q;) {
        char* end = nullptr;
        const uint32_t one = static_cast<uint32_t>(std::strtoul(q, &end, 16));
        RTLOG_INFO("[notify] test : {:08X} paramètre {:08X} diffusée au Dashboard", one, param);
        k->BroadcastNotification(runtime::system::XNotificationID(one), param);
        q = *end == ',' ? end + 1 : nullptr;
        std::this_thread::sleep_for(std::chrono::seconds(6));
      }
      return;
    }
    if (auto* ts = runtime::exec::ThreadState::Get()) {
      PPCContext ctx = *ts->context();
      ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
      ctx.r3.u64 = id;
      ctx.r4.u64 = param;
      const bool ok = CallXamExport("XNotifyBroadcast", ctx, k->memory()->virtual_membase());
      RTLOG_INFO("[notify] test : XNotifyBroadcast {:08X} paramètre {:08X} de XAM recompilé {}", id, param, ok ? "appelé" : "absent");
    }
  });
  ArmNuiHubTest();
  ArmEcTest();
  StartTestThread(ks, "DASH_TEST_CREATEPROFILE", "XAM test createprofile",
                  [](runtime::system::KernelState* k) { RunUiCallTest(k, "XamShowCreateProfileUI", 0, 0); });

  // DASH_WATCH_APPS=1 : surveille la cellule « app active » (0x817E4B64) et le contexte de l'app
  // 254 (le systeme UI, destinataire du Guide). Journalise sur changement : si l'app active ne
  // quitte jamais 252 (boot/loading), les scenes du Guide ne s'activent jamais.
  if (const char* w = std::getenv("DASH_WATCH_APPS"); w && *w && xam) {
    std::thread([ks] {
      auto* k = ks;
      uint8_t* base = k->memory()->virtual_membase();
      auto rd = [base](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(base + a)); };
      uint32_t prev_app = 0xFFFFFFFF, prev_8 = 0xFFFFFFFF, prev_16 = 0xFFFFFFFF, prev_12 = 0xFFFFFFFF;
      bool prev_game = true, prev_root = true;
      for (int i = 0; i < 1200; ++i) {  // 2 min a 100 ms
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const uint32_t app = rd(0x817E4B64);
        const uint32_t c8 = rd(0x81BFB8E8 + 8), c16 = rd(0x81BFB8E8 + 16), c12 = rd(0x81BFB8E8 + 12);
        const bool game = RT_KERNEL_FS()->ResolvePath("game:\\flash\\hud.xex") != nullptr;
        const bool root = RT_KERNEL_FS()->ResolvePath("\\SystemRoot\\hud.xex") != nullptr;
        if (app != prev_app || c8 != prev_8 || c16 != prev_16 || c12 != prev_12) {
          RTLOG_INFO("[watch] t={:4.1f}s app_active={:08X} | app254: +8={:08X} +12={:08X} +16={:08X}",
                      i * 0.1, app, c8, c12, c16);
          prev_app = app; prev_8 = c8; prev_16 = c16; prev_12 = c12;
        }
        if (game != prev_game || root != prev_root) {
          RTLOG_INFO("[watch] t={:4.1f}s VFS : game:\\flash\\hud.xex = {}, \\SystemRoot\\hud.xex = {}",
                      i * 0.1, game ? "OK" : "ECHEC", root ? "OK" : "ECHEC");
          if (!game) {
            RT_KERNEL_FS()->DumpState();
          }
          prev_game = game; prev_root = root;
        }
        // Provider de chaines localisees (0x81BFDA4C) : journaliser les changements.
        {
          const uint32_t prov = rd(0x81BFDA4C);
          static uint32_t prev_prov = 0xFFFFFFFF;
          if (prov != prev_prov) {
            RTLOG_INFO("[watch] t={:4.1f}s provider de chaines (0x81BFDA4C) = {:08X}", i * 0.1, prov);
            if (prov) {
              // Entete du provider et du bloc de langue source (0x301BC000) : le parse a-t-il
              // produit une table non vide ?
              std::string hp, hb;
              for (int k = 0; k < 8; ++k) {
                hp += fmt::format(" {:08X}", rd(prov + 4 * k));
                hb += fmt::format(" {:08X}", rd(0x301BC000u + 4 * k));
              }
              RTLOG_INFO("[watch]   provider @{:08X} :{}", prov, hp);
              RTLOG_INFO("[watch]   bloc langue 0x301BC000 :{}", hb);
            }
            prev_prov = prov;
          }
        }
        // Profondeur d'interfaces (etat UI 0x81BFCAE8+0) : chronologie — quand passe-t-elle a 4 ?
        {
          const uint32_t depth = rd(0x81BFCAE8);
          static uint32_t prev_depth = 0xFFFFFFFF;
          if (depth != prev_depth) {
            RTLOG_INFO("[watch] t={:4.1f}s profondeur interfaces (0x81BFCAE8) = {}", i * 0.1, depth);
            prev_depth = depth;
          }
        }
      }
    }).detach();
  }

  if (const char* test = std::getenv("DASH_TEST_KEYBOARD"); test && *test) {
    const int seconds = std::atoi(test);
    std::thread([ks, seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      static runtime::system::object_ref<runtime::system::XHostThread> host;  // test : vit jusqu'à la fin du processus
      host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(
          ks, 256 * 1024, 0, [ks] {
            RunKeyboardTest(ks);
            return 0;
          }));
      host->set_name("XAM test keyboard");
      host->Create();
    }).detach();
  }

  if (const char* test = std::getenv("DASH_TEST_MSGBOX"); test && *test) {
    const int seconds = std::atoi(test);
    std::thread([ks, seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      static runtime::system::object_ref<runtime::system::XHostThread> host;  // test : vit jusqu'à la fin du processus
      host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(
          ks, 256 * 1024, 0, [ks] {
            RunMessageBoxTest(ks);
            return 0;
          }));
      host->set_name("XAM test msgbox");
      host->Create();
    }).detach();
  }
}

uint64_t UserXuid(const PPCContext& ctx, uint8_t* base, uint32_t user) { return XamXuidOfUser(ctx, base, user); }

}  // namespace dash::xamredir

// Un hook par import XAM du Dashboard (table d'imports de dash.xex, ordinaux de work/dash_imports.tsv).
// Exclus, déjà remplacés ailleurs dans common/ : XamShowAchievementsUI (dash_xam_ui.cpp), XamLoaderLaunchTitle
// (dash_launch.cpp), XamNotifyCreateListener (dash_disc.cpp), XamContentClose (dash_library.cpp),
// XamContentCreateEnumerator (dash_content.cpp), XamUserGetName (dash_profile.cpp).
#define DASH_XAM_REDIRECT_HOOK(fn)                       \
  static dash::xamredir::Slot g_slot_##fn{#fn};          \
  RT_HOOK_RAW(__imp__##fn) { dash::xamredir::Dispatch(g_slot_##fn, ctx, base); }

DASH_XAM_REDIRECT_HOOK(XamInputGetCapabilities)
DASH_XAM_REDIRECT_HOOK(XamInputGetState)
DASH_XAM_REDIRECT_HOOK(XamInputSetState)
DASH_XAM_REDIRECT_HOOK(XamInputGetKeystrokeEx)
DASH_XAM_REDIRECT_HOOK(XamLoaderSetLaunchData)
// XamLoaderGetLaunchData : DASH_TEST_NUIHUB=boot (diagnostic, désactivé par défaut) donne au Dashboard, une seule fois et au démarrage,
// des données de lancement dont la commande (+4) est 0x41 : dash.xex charge alors dash.nuihub.xex par sa propre chaîne d'initialisation
// (sub_92174AA8 -> sub_9216B740 -> sub_9216B190), comme s'il était lancé pour le Kinect Hub. Rien d'autre n'est forcé.
static dash::xamredir::Slot g_slot_XamLoaderGetLaunchData{"XamLoaderGetLaunchData"};
RT_HOOK_RAW(__imp__XamLoaderGetLaunchData) {
  const uint32_t buf = ctx.r3.u32, size = ctx.r4.u32, lr = static_cast<uint32_t>(ctx.lr);
  dash::xamredir::Dispatch(g_slot_XamLoaderGetLaunchData, ctx, base);
  // Données absentes du HLE (0x490) : celles déposées par une application système de XAM recompilé (Kinect Tuner du Guide :
  // XamLoaderSetLaunchData {+4 = 0x3F} puis XNotifyBroadcast 0x80040016, sub_9010F3F0 ; dash.xex relit à la notification, lr 9216F058).
  // Mesuré Deck 5/12 : Tuner du Guide fermé, rien ouvert (HLE -> 0x490). Repli sur l'export de XAM recompilé.
  // XAM recompilé n'exporte pas XamLoaderGetLaunchData : lecture de l'état du chargeur (XamLoaderSetLaunchData 81878D78 ->
  // sub_81877E78 : état *(0x81BFAA24), tampon *(état+4), +632 = 1 posé). Seulement juste après une navigation de
  // XAM (MarkXamNavigate) : sinon d'anciennes données rouvriraient la même page à la navigation suivante.
  if (ctx.r3.u32 == 0x490 && buf && size && dash::xamredir::g_xam_navigate_pending.exchange(false)) {
    auto r32 = [base](uint32_t a) { return __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + a)); };
    const uint32_t st = r32(0x81BFAA24);
    const uint32_t obj = st ? r32(st + 4) : 0;  // tampon (sub_81874998) : +0 capacité, +4 taille, +8 données, +12 section critique
    const uint32_t len = obj ? r32(obj + 4) : 0, data = obj ? r32(obj + 8) : 0;
    if (data && len && r32(st + 632) == 1) {
      std::memset(base + buf, 0, size);
      std::memcpy(base + buf, base + data, std::min(size, len));
      ctx.r3.u64 = 0;
    } else {  // état du chargeur vidé : copie prise à l'appel du module (CallModuleImport)
      auto& c = dash::xamredir::ModuleLaunchData();
      std::lock_guard<std::mutex> l(c.mu);
      if (!c.data.empty()) {
        std::memset(base + buf, 0, size);
        std::memcpy(base + buf, c.data.data(), std::min<size_t>(size, c.data.size()));
        c.data.clear();
        ctx.r3.u64 = 0;
        RTLOG_INFO("[launch] données du module servies à dash (état du chargeur de XAM vide : +632={}, taille {})", st ? r32(st + 632) : 0, len);
      }
    }
  }
  static std::atomic<int> nlog{0};
  if (nlog.fetch_add(1) < 20)
    RTLOG_INFO("[launch] XamLoaderGetLaunchData(taille {}) -> {:08X}, commande +4 = {:08X} (lr {:08X})", size, ctx.r3.u32,
                buf && size >= 8 && ctx.r3.u32 == 0 ? __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + buf + 4)) : 0u, lr);
  static std::atomic<bool> done{false};
  static const bool boot = [] {
    const char* e = std::getenv("DASH_TEST_NUIHUB");
    return e && std::string_view(e) == "boot";
  }();
  if (boot && buf && size >= 8 && lr >= 0x92000000u && lr < 0x93000000u && !done.exchange(true)) {
    std::memset(base + buf, 0, size);
    *reinterpret_cast<uint32_t*>(base + buf + 4) = __builtin_bswap32(0x41);
    ctx.r3.u64 = 0;
    RTLOG_INFO("[nuihub] test : données de lancement {{commande 0x41}} données à dash.xex (DASH_TEST_NUIHUB=boot, lr=0x{:08X})", lr);
  }
}
DASH_XAM_REDIRECT_HOOK(XamLoaderTerminateTitle)
DASH_XAM_REDIRECT_HOOK(XamLoaderGetDvdTrayState)
DASH_XAM_REDIRECT_HOOK(XamTaskCloseHandle)
// ---- Lecteur multimédia de XAM (application 0xFA, XMP) ----
// Les messages XMsg du Dashboard destinés à XMP vont à XAM recompilé : son application XMP est enregistrée (table des
// applications de XAM, 0x81C06F78 - 0xB8 * id) et initialisée (objet du lecteur en 0x81C07688), alors que le HLE du runtime
// (xmp_app.cpp, repris de Xenia) ne connaît que les messages des jeux. Mesure du 2026-11-26 : la Video Library
// (EcNavToVideoLibrary, scène MediaSourceSelection.xur) envoie 0x0007002B pendant le chargement de sa scène ; le HLE rendait
// X_E_FAIL, la scène échouait (0x8007065B) et le Dashboard revenait au canal Welcome. Les autres applications (0xFB, 0xFC,
// 0xFE) restent au HLE. Une requête asynchrone confiée à XAM s'annule chez XAM : le HLE d'XMsgCancelIORequest n'annule rien
// (il attend l'événement, que XAM ne signalerait peut-être jamais). Sans XAM recompilé, CallModuleImport se replie sur le
// HLE. DASH_XMP_HLE=1 : XMP au HLE (comparaison).
namespace {
constexpr uint32_t kAppXmp = 0xFA, kAppNui = 0xFE;
std::atomic<bool> g_nui_to_xam{false};  // dash::xamredir::RouteNuiMessagesToXam
std::mutex g_xmp_mutex;
std::vector<uint32_t> g_xmp_requests;  // XOVERLAPPED des requêtes asynchrones confiées à XAM

bool XmpToXam(uint32_t app) {
  // Mode titre : toutes les applications de XAM (0xFA lecteur multimédia, 0xFB, 0xFC, 0xFE...) reçoivent les messages du titre.
  if (dash::xamrt::TitleMode()) return true;
  if (app == kAppNui) return g_nui_to_xam.load(std::memory_order_relaxed);
  static const bool hle = std::getenv("DASH_XMP_HLE") != nullptr;
  return app == kAppXmp && !hle;
}

// Mémorise (xam = true) ou oublie la requête asynchrone de ce XOVERLAPPED : une adresse réutilisée pour une requête du HLE
// ne doit plus être annulée chez XAM. La voie est relevée après l'appel (imp.guest) : avant le chargement de XAM recompilé,
// CallModuleImport sert la requête par le HLE, et son annulation doit alors rester au HLE.
void NoteXmpRequest(uint32_t overlapped, bool xam) {
  if (!overlapped) return;
  std::lock_guard lock(g_xmp_mutex);
  auto it = std::find(g_xmp_requests.begin(), g_xmp_requests.end(), overlapped);
  if (xam && it == g_xmp_requests.end()) g_xmp_requests.push_back(overlapped);
  if (!xam && it != g_xmp_requests.end()) g_xmp_requests.erase(it);
}

bool TakeXmpRequest(uint32_t overlapped) {
  std::lock_guard lock(g_xmp_mutex);
  auto it = std::find(g_xmp_requests.begin(), g_xmp_requests.end(), overlapped);
  if (it == g_xmp_requests.end()) return false;
  g_xmp_requests.erase(it);
  return true;
}

// Journal : les 16 premiers messages XMP (tous avec DASH_XMP_LOG=1), puis chaque message en échec une fois.
void LogXmp(const char* fn, uint32_t app, uint32_t message, uint32_t result, bool xam) {
  static std::atomic<int> n{0};
  static std::mutex m;
  static std::vector<uint32_t> failed;
  static const bool all = std::getenv("DASH_XMP_LOG") != nullptr;  // DASH_XMP_LOG=1 : tous les messages XMP
  bool log = n.fetch_add(1) < 16 || all;
  if (!log && int32_t(result) < 0) {
    std::lock_guard lock(m);
    if (std::find(failed.begin(), failed.end(), message) == failed.end()) {
      failed.push_back(message);
      log = true;
    }
  }
  if (log)
    RTLOG_INFO("[xmp] {}(0x{:02X}, 0x{:08X}) -> 0x{:08X} par {}", fn, app, message, result,
                xam ? "XAM recompilé" : "HLE (XAM absent)");
}
}  // namespace

void dash::xamredir::RouteNuiMessagesToXam() { g_nui_to_xam = true; }

#define DASH_XMP_XMSG_HOOK(fn, ordinal, overlapped_expr)                \
  RT_HOOK_RAW(__imp__##fn) {                                           \
    const uint32_t overlapped = (overlapped_expr), message = ctx.r4.u32; \
    const uint32_t app = ctx.r3.u32;                                    \
    if (XmpToXam(app)) {                                                \
      static dash::xamredir::ModuleImport imp{#fn, ordinal};            \
      dash::xamredir::CallModuleImport(imp, ctx, base);                 \
      NoteXmpRequest(overlapped, imp.guest.load());                     \
      LogXmp(#fn, app, message, ctx.r3.u32, imp.guest.load());          \
      return;                                                           \
    }                                                                   \
    NoteXmpRequest(overlapped, false);                                  \
    static PPCFunc* const hle = dash::xamredir::FindHle("__imp__" #fn); \
    if (hle) {                                                          \
      hle(ctx, base);                                                   \
    } else {                                                            \
      ctx.r3.u64 = 0x80004005u;                                         \
    }                                                                   \
  }
DASH_XMP_XMSG_HOOK(XMsgInProcessCall, 500, 0u)
DASH_XMP_XMSG_HOOK(XMsgSystemProcessCall, 502, 0u)
DASH_XMP_XMSG_HOOK(XMsgStartIORequest, 503, ctx.r5.u32)
DASH_XMP_XMSG_HOOK(XMsgStartIORequestEx, 508, ctx.r5.u32)
#undef DASH_XMP_XMSG_HOOK

static dash::xamredir::Slot g_slot_XMsgCancelIORequest{"XMsgCancelIORequest"};
RT_HOOK_RAW(__imp__XMsgCancelIORequest) {
  if (TakeXmpRequest(ctx.r3.u32)) {  // requête confiée à XAM (XMP) : annulée chez XAM
    static dash::xamredir::ModuleImport imp{"XMsgCancelIORequest", 504};
    dash::xamredir::CallModuleImport(imp, ctx, base);
    return;
  }
  dash::xamredir::Dispatch(g_slot_XMsgCancelIORequest, ctx, base);
}
DASH_XAM_REDIRECT_HOOK(XamUserGetXUID)
DASH_XAM_REDIRECT_HOOK(XamUserLogon)
DASH_XAM_REDIRECT_HOOK(XamUserLogonEx)  // ordinal 548 : appelée par dash.xex avant XamShowSigninUIp
DASH_XAM_REDIRECT_HOOK(XamUserGetSigninState)
DASH_XAM_REDIRECT_HOOK(XamUserReadProfileSettings)
DASH_XAM_REDIRECT_HOOK(XamUserReadProfileSettingsEx)
DASH_XAM_REDIRECT_HOOK(XamUserCheckPrivilege)
DASH_XAM_REDIRECT_HOOK(XamUserIsOnlineEnabled)
DASH_XAM_REDIRECT_HOOK(XamUserAreUsersFriends)
// XamEnumerate(poignée, ...) : commun à tous les énumérateurs. La poignée dit qui l'a créée : un XEnumerator du runtime (accroches de
// common/) est lu par le HLE, tout autre objet est un énumérateur de XAM recompilé. LookupObject<T> rend vide si le type diffère.
static dash::xamredir::Slot g_slot_XamEnumerate{"XamEnumerate"};
RT_HOOK_RAW(__imp__XamEnumerate) {
  if (!dash::xamrt::TitleMode() && dash::xamredir::ProfileModeXam()) {
    if (RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XEnumerator>(ctx.r3.u32)) {
      static PPCFunc* const hle = dash::xamredir::FindHle("__imp__XamEnumerate");
      if (hle) return hle(ctx, base);
    }
    if (dash::xamredir::WaitXam() && dash::xamredir::CallXamExport("XamEnumerate", ctx, base)) return;
  }
  dash::xamredir::Dispatch(g_slot_XamEnumerate, ctx, base);
}
DASH_XAM_REDIRECT_HOOK(XamContentCreate)
DASH_XAM_REDIRECT_HOOK(XamContentDelete)
DASH_XAM_REDIRECT_HOOK(XamContentCreateDeviceEnumerator)
DASH_XAM_REDIRECT_HOOK(XamContentGetDeviceState)
DASH_XAM_REDIRECT_HOOK(XNotifyGetNext)
DASH_XAM_REDIRECT_HOOK(XamShowSigninUI)
DASH_XAM_REDIRECT_HOOK(XamShowSigninUIp)
DASH_XAM_REDIRECT_HOOK(XamShowKeyboardUI)
static thread_local int64_t tl_dismiss_box_until = 0;  // NowMs() limite, 0 = rien à refermer
void dash::xamredir::DismissNextMessageBox() { tl_dismiss_box_until = dash::xamredir::NowMs() + 5000; }
static dash::xamredir::Slot g_slot_XamShowMessageBoxUI{"XamShowMessageBoxUI"};
RT_HOOK_RAW(__imp__XamShowMessageBoxUI) {
  if (dash::xamredir::NowMs() >= tl_dismiss_box_until) {
    dash::xamredir::Dispatch(g_slot_XamShowMessageBoxUI, ctx, base);
    return;
  }
  tl_dismiss_box_until = 0;
  // Réponse immédiate « bouton 0 » : pResult = r10, XOVERLAPPED = 9e argument, sur la pile de l'appelant (r1 + 0x54).
  const uint32_t result = ctx.r10.u32;
  const uint32_t overlapped = __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + ctx.r1.u32 + 0x54));
  if (result) *reinterpret_cast<uint32_t*>(base + result) = 0;
  if (overlapped) runtime::system::kernel_state()->CompleteOverlappedImmediate(overlapped, 0);
  ctx.r3.u64 = overlapped ? 0x3E5 : 0;  // ERROR_IO_PENDING
  RTLOG_INFO("[dash] boîte d'erreur de lancement du Dashboard refermée sans affichage (lr={:08X})",
              static_cast<uint32_t>(ctx.lr));
}
DASH_XAM_REDIRECT_HOOK(XamShowDeviceSelectorUI)
DASH_XAM_REDIRECT_HOOK(XamShowCreateProfileUI)
DASH_XAM_REDIRECT_HOOK(XamShowGamerCardUIForXUID)
DASH_XAM_REDIRECT_HOOK(XamShowMessageBoxUIEx)
DASH_XAM_REDIRECT_HOOK(XamShowGuideUI)
DASH_XAM_REDIRECT_HOOK(XamAppUnloadStack)
DASH_XAM_REDIRECT_HOOK(XamFormatDateString)
DASH_XAM_REDIRECT_HOOK(XamFormatTimeString)
// Imports de l'éditeur d'avatar (AvatarEditor.xex, dashboards/2.0.13604.0/avatar) : hooks sans redirection par défaut (le Dashboard ne les
// importe pas), activés par DASH_XAM_REDIRECT dans le main de l'éditeur. Sans eux le HLE du runtime les laisse en stubs : XamAvatarEnumAssets
// rendait sans rien écrire et l'éditeur le rappelait en boucle (12 millions de lignes de journal en 50 s, un cœur à 100 %).
DASH_XAM_REDIRECT_HOOK(XamAvatarBeginEnumAssets)
DASH_XAM_REDIRECT_HOOK(XamAvatarEnumAssets)
DASH_XAM_REDIRECT_HOOK(XamAvatarEndEnumAssets)
DASH_XAM_REDIRECT_HOOK(XamAvatarGetAssetBinary)
DASH_XAM_REDIRECT_HOOK(XamAvatarGetAssetIcon)
DASH_XAM_REDIRECT_HOOK(XamAvatarGetInstalledAssetPackageDescription)
DASH_XAM_REDIRECT_HOOK(XamAvatarSetManifest)
DASH_XAM_REDIRECT_HOOK(XamUserCreateAvatarAssetEnumerator)
DASH_XAM_REDIRECT_HOOK(XamUserValidateAvatarManifest)
DASH_XAM_REDIRECT_HOOK(XamPngDecode)
DASH_XAM_REDIRECT_HOOK(XamPngEncodeEx)
DASH_XAM_REDIRECT_HOOK(XamWriteGamerTile)
DASH_XAM_REDIRECT_HOOK(XamWriteGamerTileEx)
DASH_XAM_REDIRECT_HOOK(XamWriteTile)
DASH_XAM_REDIRECT_HOOK(XamUserProfileSync)  // « Save and Exit » : le stub du runtime rendait un résidu de r3 (« Can't save your avatar »)
// Autres imports d'interface du Dashboard (inventaire docs/xam_recompile.md) : hooks sans redirection par défaut, pour mesurer les appels
// ([xamredir] <nom> : appel 1 par HLE) ; ajoutés à la liste de Configure quand ils sont redirigés.
DASH_XAM_REDIRECT_HOOK(XamShowAchievementsUIEx)
DASH_XAM_REDIRECT_HOOK(XamShowGamerCardUI)
DASH_XAM_REDIRECT_HOOK(XamShowMarketplaceUI)
DASH_XAM_REDIRECT_HOOK(XamShowMarketplaceUIEx)
DASH_XAM_REDIRECT_HOOK(XamShowFriendRequestUI)
DASH_XAM_REDIRECT_HOOK(XamShowMessagesUI)
DASH_XAM_REDIRECT_HOOK(XamShowMessageComposeUI)
DASH_XAM_REDIRECT_HOOK(XamShowGamesUI)
DASH_XAM_REDIRECT_HOOK(XamShowJoinPartyUI)
DASH_XAM_REDIRECT_HOOK(XamShowJoinSessionInProgressUI)
DASH_XAM_REDIRECT_HOOK(XamShowPrivateChatInviteUI)
DASH_XAM_REDIRECT_HOOK(XamShowVideoChatInviteUI)
DASH_XAM_REDIRECT_HOOK(XamShowGoldUpgradeUI)
DASH_XAM_REDIRECT_HOOK(XamShowLiveSignupUI)
DASH_XAM_REDIRECT_HOOK(XamShowLiveUpsellUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiFriendsUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiGamesUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiGuideUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiHardwareRequiredUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiMessageBoxUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiSigninUI)
DASH_XAM_REDIRECT_HOOK(XamShowNuiTroubleshooterUI)
DASH_XAM_REDIRECT_HOOK(XamShowPasscodeVerifyUI)
DASH_XAM_REDIRECT_HOOK(XamShowPasscodeVerifyUIEx)
DASH_XAM_REDIRECT_HOOK(XamResumeUpdaterUI)
DASH_XAM_REDIRECT_HOOK(XNotifyQueueUI)
static dash::xamredir::Slot g_slot_XamIsUIActive{"XamIsUIActive"};
RT_HOOK_RAW(__imp__XamIsUIActive) {
  dash::xamredir::IsUIActive(g_slot_XamIsUIActive, ctx, base);
}
// « Customize Avatar » de dash.xex (sub_9231DC28) : même point que les modules (AvatarEditorOption2, via CallModuleImport).
// dash.xex ne l'appelle que si XamPackageManagerGetExperienceMode a le bit 0x2 et si XamPackageManagerGetFileSize trouve
// l’éditeur : les deux sont servis par XAM recompilé (voir plus bas).
RT_HOOK_RAW(__imp__XamLaunchAvatarEditor) {
  DASH_XAM_TITLE(XamLaunchAvatarEditor);
  static dash::xamredir::ModuleImport imp{"XamLaunchAvatarEditor", 2011};
  dash::xamredir::CallModuleImport(imp, ctx, base);
}
// « Customize Avatar » de dash.xex depuis que la version 13604 est annoncée : XdfLaunchNewImageFromCache(chemin, données de
// lancement 'EPIX', taille) au lieu de XamLaunchAvatarEditor. XAM recompilé demanderait à charger AvatarEditor.xex (refusé,
// non recompilé) : l'éditeur est l'exécutable séparé, comme BiometricSetup.xex (« Kinect ID »). Autres images : XAM recompilé.
RT_HOOK_RAW(__imp__XdfLaunchNewImageFromCache) {
  DASH_XAM_TITLE(XdfLaunchNewImageFromCache);
  if (ctx.r3.u32 && ctx.r4.u32 && ctx.r5.u32 == 0x10C) {  // taille fixe dans dash.xex (sub_922F5050)
    const char* path = reinterpret_cast<const char*>(base + ctx.r3.u32);
    const uint8_t* data = base + ctx.r4.u32;
    if ((std::strstr(path, "AvatarEditor") && dash::xamredir::LaunchAvatarEditorWithData(data, ctx.r5.u32, ctx, base)) ||
        (std::strstr(path, "BiometricSetup") && dash::xamredir::LaunchBiometricWithData(data, ctx.r5.u32, ctx, base))) {
      ctx.r3.u64 = 0;
      return;
    }
  }
  static dash::xamredir::ModuleImport imp{"XdfLaunchNewImageFromCache", 1625};
  dash::xamredir::CallModuleImport(imp, ctx, base);
}
// XamIsIptvEnabled (ordinal 1301) : export réel de XAM recompilé (0x818B86E0, bit 0x1000 de RETAIL_FLAGS 3/0x000C lu par
// ExGetXConfigSetting), repli sur le HLE du runtime (même règle) sans XAM recompilé. Condition EcoMediaroomEnabled de dash.xex
// (sub_922FA490, cas 7) : le stub du runtime n'écrivait pas r3 (resté = adresse de l'objet condition, lue comme un succès) et My Xbox
// montrait un emplacement Mediaroom vide (mesure du 2026-11-26).
RT_HOOK_RAW(__imp__XamIsIptvEnabled) {
  DASH_XAM_TITLE(XamIsIptvEnabled);
  static dash::xamredir::ModuleImport imp{"XamIsIptvEnabled", 1301};
  dash::xamredir::CallModuleImport(imp, ctx, base);
}
// Gestionnaire de paquets (XamPackageManagerGetExperienceMode, GetFileSize) : XAM recompilé sur tous les sites de dash.xex.
// DASH_XAM_PACKAGES=hle : ancien filtrage par adresse de retour (XAM pour « Customize Avatar », le NUI et le premier usage seuls).
static bool PackagesHle() {
  static const bool hle = [] {
    const char* e = std::getenv("DASH_XAM_PACKAGES");
    const bool on = e && std::string_view(e) == "hle";
    if (on) RTLOG_INFO("[xamredir] DASH_XAM_PACKAGES=hle : gestionnaire de paquets au HLE hors sites filtrés");
    return on;
  }();
  return hle;
}
// XamPackageManagerGetExperienceMode (ordinal 1606) : XAM rend le « mode d'expérience » du paquet courant (sub_818BC250, mode 2 =
// Kinect) ; le HLE du runtime rend 0 sans écrire *pMode, et dash lit alors un reste de pile. Aucune valeur forcée. Les deux sites
// liés au capteur (NUI, premier usage) gardent leur garde ci-dessous.
RT_HOOK_RAW(__imp__XamPackageManagerGetExperienceMode) {
  DASH_XAM_TITLE(XamPackageManagerGetExperienceMode);
  static dash::xamredir::ModuleImport imp{"XamPackageManagerGetExperienceMode", 1606};
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  // Chargement du runtime NUI (sub_92172590, retour 0x921725B0 : `mode & 2` = expérience Kinect, puis XexLoadImage("dashnui.xex")) :
  // il doit suivre la présence du capteur. Capteur présent : valeur de XAM recompilé (bit 0x2 vérifié par le journal) ; absent
  // (DASH_KINECT=0, libusb inutilisable, rien de branché) : r3 = 0 et *pMode non écrit, comportement inchangé.
  if (lr == 0x921725B0u && dash::kinect_hle::SensorPresent()) {
    // Ce fil est le travailleur d'initialisation du NUI (sub_92172AB8), pas le fil de l'interface : il attend que XAM ait un capteur
    // prêt (sinon sub_92172590 lit XamNuiGetDeviceStatus « pas prêt » une seule fois et crée un hôte NUI vide).
    const auto t0 = std::chrono::steady_clock::now();
    const bool ready = dash::kinect_hle::WaitXamReady(20000);
    RTLOG_INFO("[nui] attente du capteur prêt de XAM : {} après {} ms", ready ? "prêt" : "NON prêt (délai)",
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    const uint32_t out = ctx.r3.u32;
    dash::xamredir::CallModuleImport(imp, ctx, base);
    uint32_t mode = 0;
    std::memcpy(&mode, base + out, 4);
    mode = __builtin_bswap32(mode);
    RTLOG_INFO("[nui] XamPackageManagerGetExperienceMode (sub_92172590) : capteur présent, XAM rend r3=0x{:08X}, mode=0x{:X}", ctx.r3.u32, mode);
    return;
  }
  // « Premier usage du Kinect à faire » (sub_92321690, retour 0x923216B0) : `mode & 2` = expérience Kinect, puis RETAIL_FLAGS 3/0x000C bit
  // 0x20000000 (posé par dash.NuiFirstUse.xex à la fin du parcours) et état du capteur. Non posé : OOBE Kinect (« Welcome », « Kinect
  // Sensor »), comme sur une console dont le capteur n'a jamais été configuré.
  if (lr == 0x923216B0u && dash::kinect_hle::SensorPresent() && !dash::xamrt::FirstUseSkipped()) {
    // Appeler le gestionnaire de paquets de XAM pendant son démarrage fait parfois rester la machine d'état du capteur à l'état 1
    // (étape système == 1, mesuré 7 essais sur 12) : même attente que pour le travailleur NUI ci-dessus.
    const auto t0 = std::chrono::steady_clock::now();
    const bool ready = dash::kinect_hle::WaitXamReady(20000);
    static std::atomic<int> logged{0};
    if (logged.fetch_add(1) == 0)
      RTLOG_INFO("[nui] premier usage Kinect : attente de XAM prêt : {} après {} ms", ready ? "prêt" : "NON prêt (délai)",
                  std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
    dash::xamredir::CallModuleImport(imp, ctx, base);
    return;
  }
  // Sans capteur (et premier usage écarté par DASH_FIRSTUSE=0), NUI et premier usage : r3 = 0 et *pMode non écrit (le runtime NUI ne
  // doit pas être chargé).
  const bool sensor_site = lr == 0x921725B0u || lr == 0x923216B0u;
  if (sensor_site || (PackagesHle() && lr != 0x9231DC44u)) {  // 0x9231DC44 : « Customize Avatar » (sub_9231DC28)
    ctx.r3.u64 = 0;
    return;
  }
  dash::xamredir::CallModuleImport(imp, ctx, base);
}
// XamPackageManagerGetFileSize (ordinal 1608) : taille d'un fichier de l'index des paquets (system.manifest), 0 si absent.
// Le HLE du runtime n'écrit pas r3 (resté = pointeur du nom) : sub_9223B910 l'allouait comme une taille.
RT_HOOK_RAW(__imp__XamPackageManagerGetFileSize) {
  DASH_XAM_TITLE(XamPackageManagerGetFileSize);
  static PPCFunc* const hle = dash::xamredir::FindHle("__imp__XamPackageManagerGetFileSize");
  static dash::xamredir::ModuleImport imp{"XamPackageManagerGetFileSize", 1608};
  if (PackagesHle() && static_cast<uint32_t>(ctx.lr) != 0x9231DC64u) {
    if (hle) hle(ctx, base); else ctx.r3.u64 = 0;
    return;
  }
  const std::string name = ctx.r3.u32 ? reinterpret_cast<const char*>(base + ctx.r3.u32) : "";
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  dash::xamredir::CallModuleImport(imp, ctx, base);
  RTLOG_INFO("[xamredir] XamPackageManagerGetFileSize(\"{}\") lr=0x{:08X} -> {}", name, lr, ctx.r3.u32);
}
// XamPackageManagerFindPackageContainingIndexedXEX (ordinal 1600) : sub_92177218 (init du NUI, par dash.xex) cherche « database.gmsodf »
// du paquet NUIPACK (FFFE07DF00000008) par cet appel puis l'ouvre (XamContentOpenFile) ; le stub du runtime laissait r3 = pointeur du nom, lu
// comme erreur (mesuré le 2026-11-28 : sub_92177218 rend 0x92003AB4). Avec le capteur : export de XAM recompilé (index de system.manifest) ;
// sans capteur : HLE du runtime comme avant (le NUI n'est pas initialisé).
RT_HOOK_RAW(__imp__XamPackageManagerFindPackageContainingIndexedXEX) {
  DASH_XAM_TITLE(XamPackageManagerFindPackageContainingIndexedXEX);
  static PPCFunc* const hle = dash::xamredir::FindHle("__imp__XamPackageManagerFindPackageContainingIndexedXEX");
  static dash::xamredir::ModuleImport imp{"XamPackageManagerFindPackageContainingIndexedXEX", 1600};
  if (!dash::kinect_hle::SensorPresent()) {
    if (hle) hle(ctx, base);
    ctx.r3.u64 = 0x80070490u;  // ? HRESULT_FROM_WIN32(ERROR_NOT_FOUND), non mesuré : le HLE du runtime laissait r3 (pointeur du nom) ; paquet absent, déterministe
    return;
  }
  const std::string name = ctx.r3.u32 ? reinterpret_cast<const char*>(base + ctx.r3.u32) : "";
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  const uint32_t out = ctx.r4.u32;
  dash::xamredir::CallModuleImport(imp, ctx, base);
  RTLOG_INFO("[nui] XamPackageManagerFindPackageContainingIndexedXEX(\"{}\") lr=0x{:08X} -> 0x{:08X}, chemin \"{}\"", name, lr, ctx.r3.u32,
              out ? std::string(reinterpret_cast<const char*>(base + out), strnlen(reinterpret_cast<const char*>(base + out), 260)) : "");
}
// XamContentOpenFile (ordinal 617) : le runtime rend ERROR_FILE_NOT_FOUND (« arguments assumed »). sub_92177218 monte le paquet NUIPACK
// sous la racine « NUIPACK » avec le chemin rendu par XamPackageManagerFindPackageContainingIndexedXEX : XAM recompilé
// (XamContentOpenFileInternal) fait le montage. Seulement avec le capteur et pour cette racine ; le reste reste au runtime.
RT_HOOK_RAW(__imp__XamContentOpenFile) {
  DASH_XAM_TITLE(XamContentOpenFile);
  static PPCFunc* const hle = dash::xamredir::FindHle("__imp__XamContentOpenFile");
  static dash::xamredir::ModuleImport imp{"XamContentOpenFile", 617};
  if (ctx.r4.u32 && std::strcmp(reinterpret_cast<const char*>(base + ctx.r4.u32), "NUIPACK") == 0 &&
      dash::kinect_hle::SensorPresent()) {
    const std::string path = ctx.r5.u32 ? reinterpret_cast<const char*>(base + ctx.r5.u32) : "";
    dash::xamredir::CallModuleImport(imp, ctx, base);
    RTLOG_INFO("[nui] XamContentOpenFile(NUIPACK, \"{}\") -> 0x{:08X}", path, ctx.r3.u32);
    return;
  }
  if (hle) hle(ctx, base);
}
#define DASH_XAM_AVATAR_HOOK(fn)                         \
  static dash::xamredir::Slot g_slot_##fn{#fn};          \
  RT_HOOK_RAW(__imp__##fn) { dash::xamredir::AvatarCall(g_slot_##fn, ctx, base); }
DASH_XAM_AVATAR_HOOK(XamAvatarInitialize)
DASH_XAM_AVATAR_HOOK(XamAvatarShutdown)
DASH_XAM_AVATAR_HOOK(XamAvatarGetManifestLocalUser)
DASH_XAM_AVATAR_HOOK(XamAvatarGetManifestsByXuid)
DASH_XAM_AVATAR_HOOK(XamAvatarGetAssetsResultSize)
DASH_XAM_AVATAR_HOOK(XamAvatarGetAssets)
DASH_XAM_AVATAR_HOOK(XamAvatarGenerateMipMaps)
DASH_XAM_AVATAR_HOOK(XamAvatarSetCustomAsset)
DASH_XAM_AVATAR_HOOK(XamAvatarLoadAnimation)
DASH_XAM_AVATAR_HOOK(XamAvatarManifestGetBodyType)
DASH_XAM_AVATAR_HOOK(XamAvatarGetMetadataRandom)
DASH_XAM_REDIRECT_HOOK(XamVoiceCreate)
DASH_XAM_REDIRECT_HOOK(XamVoiceHeadsetPresent)
DASH_XAM_REDIRECT_HOOK(XamVoiceSubmitPacket)
DASH_XAM_REDIRECT_HOOK(XamVoiceClose)
DASH_XAM_REDIRECT_HOOK(XGetAVPack)
DASH_XAM_REDIRECT_HOOK(XGetLanguage)
DASH_XAM_REDIRECT_HOOK(XGetVideoStandard)
DASH_XAM_REDIRECT_HOOK(XGetVideoMode)
DASH_XAM_REDIRECT_HOOK(XamNuiGetDeviceStatus)
DASH_XAM_REDIRECT_HOOK(XamNuiHudGetEngagedTrackingID)
DASH_XAM_REDIRECT_HOOK(XamNuiHudSetEngagedTrackingID)
DASH_XAM_REDIRECT_HOOK(XamNuiPlayerEngagementUpdate)
DASH_XAM_REDIRECT_HOOK(XamNuiSkeletonGetBestSkeletonIndex)
DASH_XAM_REDIRECT_HOOK(XamNuiSkeletonScoreUpdate)
DASH_XAM_REDIRECT_HOOK(XamNuiSetForceDeviceOff)
DASH_XAM_REDIRECT_HOOK(XamNuiGetSupportString)
DASH_XAM_REDIRECT_HOOK(XamNuiEnableChatMic)
DASH_XAM_REDIRECT_HOOK(XamNuiIsChatMicEnabled)
// Le runtime n'a pour ces deux-là qu'un RT_EXPORT_STUB (r3 inchangé, lu comme « vrai ») : sans XAM recompilé, 0 (pas de Kinect,
// pas d'automatisation). Avec XAM : l'état réel de sa machine d'état du capteur (kernel_kinect.cpp).
#define DASH_XAM_REDIRECT_HOOK_OR_ZERO(fn)                                    \
  static dash::xamredir::Slot g_slot_##fn{#fn};                               \
  RT_HOOK_RAW(__imp__##fn) {                                                 \
    if (g_slot_##fn.guest.load() || dash::xamrt::TitleMode()) {               \
      dash::xamredir::Dispatch(g_slot_##fn, ctx, base);                       \
    } else {                                                                  \
      ctx.r3.u64 = 0;                                                         \
    }                                                                         \
  }
DASH_XAM_REDIRECT_HOOK_OR_ZERO(XamNuiIsDeviceReady)
DASH_XAM_REDIRECT_HOOK_OR_ZERO(XamIsNuiAutomationEnabled)
#undef DASH_XAM_REDIRECT_HOOK_OR_ZERO
