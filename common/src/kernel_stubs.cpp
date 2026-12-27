// xenondash common - imports noyau/XAM manquants dans le runtime Runtime.
//
// - XUsbcam* : xboxkrnl_usbcam.cpp est exclu de la compilation du runtime
//   (src/kernel/CMakeLists.txt). On reprend son comportement (d'après Xenia) :
//   Create réussit, GetState indique "pas de caméra", le reste échoue proprement.
// (sub_92739D9C, spécifique à 6770, est dans dashboards/2.0.6770.0/src/version_stubs.cpp.)

#include <atomic>
#include <chrono>
#include <mutex>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/types.h>

#include "kernel_runtime_fn.h"
#include <runtime/system/kernel_state.h>
#include <runtime/system/util/string_utils.h>
#include <runtime/system/xobject.h>
#include "dash_xam_redirect.h"
#include "kernel_usbmass.h"

namespace dash::stubs {

constexpr u32 kErrorDeviceNotConnected = 0x48F;  // ERROR_DEVICE_NOT_CONNECTED

u32 XUsbcamCreate_entry(u32 buffer, u32 buffer_size, u32 unk) {
  (void)buffer; (void)buffer_size; (void)unk;
  return 0;  // X_STATUS_SUCCESS
}

u32 XUsbcamGetState_entry() {
  return 0;  // 0 = non connectée
}

// KeGetImagePageTableEntry : le Dashboard Metro (17559) valide ses pointeurs de code avec le bit 0 (« page valide »)
// de l'entrée de table de pages ; l'implémentation du runtime y met l'indice de page (bit 0 aléatoire) -> KeBugCheck(0xF7).
// On renvoie une entrée valide pour toute adresse d'image XEX (0x80000000-0x9FFFFFFF).
u32 KeGetImagePageTableEntry_entry(u32 address) {
  if (address < 0x80000000u || address > 0x9FFFFFFFu) return 0;
  return (0x40000000u | ((address >> 12) << 1) | 1u) & 0x400FFFFFu;
}

// KeQueryInterruptTime : temps depuis le démarrage en unités de 100 ns. Le runtime en fait un stub (0) : le Dashboard Metro
// 17559 boucle alors indéfiniment sur son horloge (sub_921AFF68).
u64 KeQueryInterruptTime_entry() {
  using namespace std::chrono;
  return static_cast<u64>(duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count() / 100);
}

// Fonctions XAM que le runtime laisse en « STUB » (r3 inchangé = valeur de retour aléatoire). Le Dashboard Metro (17559)
// les interroge en boucle (état Kinect, contexte du Dashboard, langue) : on renvoie des valeurs saines.
std::atomic<u32> g_dash_context{0};

}  // namespace dash::stubs

// XamGetLanguage() : langue du système, réglage XConfig 3/0x0009 (kernel_xconfig.cpp : persisté, 1 = anglais par défaut). Le Dashboard
// l'appelle en une dizaine d'endroits (chaînes, polices) : une valeur fixe laissait l'interface en anglais après un changement de langue.
namespace dash::xconfig {
uint32_t Language();
}
RT_HOOK_RAW(__imp__XamGetLanguage) {
  DASH_XAM_FWD(XamGetLanguage); (void)base; ctx.r3.u64 = dash::xconfig::Language(); }
// XamSetDashContext(ctx) / XamGetDashContext() : contexte courant du Dashboard. Sur la console l'état est tenu par XAM (export 460/461 :
// mot 0x81BFE098, diffusé par XNotifyBroadcast, jamais persisté, 0 au démarrage) et XAM le relit lui-même (sub_818C3628, sub_81ABED80,
// sub_8187EBB8...) : avec un capteur Kinect (réel ou rejeu) les deux imports exécutent donc les exports de XAM recompilé. Sans capteur
// (dont DASH_KINECT=0) ou avant la liaison de XAM : l'ancienne copie locale, comportement inchangé.
namespace dash::xamredir {
bool DashContextViaXam();  // common/src/dash_xam_redirect.cpp : mode profil XAM et XAM recompilé lié
bool CallXamExport(const char* name, PPCContext& ctx, uint8_t* base);
}  // namespace dash::xamredir
// Valeur posée avant la liaison de XAM (le Dashboard écrit 0 au démarrage, avant que XAM soit prêt) : reportée une fois dans XAM.
static void SyncEarlyDashContext(PPCContext& ctx, uint8_t* base) {
  static std::once_flag synced;
  std::call_once(synced, [&] {
    if (const u32 early = dash::stubs::g_dash_context.load()) {
      PPCContext c = ctx;
      c.r3.u64 = early;
      dash::xamredir::CallXamExport("XamSetDashContext", c, base);
    }
  });
}
RT_HOOK_RAW(__imp__XamSetDashContext) {
  DASH_XAM_TITLE(XamSetDashContext);
  if (dash::xamredir::DashContextViaXam()) {
    SyncEarlyDashContext(ctx, base);
    dash::stubs::g_dash_context = ctx.r3.u32;
    const u32 value = ctx.r3.u32, lr = static_cast<u32>(ctx.lr);
    if (dash::xamredir::CallXamExport("XamSetDashContext", ctx, base)) {
      static std::atomic<int> logged{0};
      if (logged.fetch_add(1) < 64)  // 0x81BFE098 : mot d'état de XAM (sub_818B8468) ; reste à l'ancienne valeur si XAM refuse (privilège 8)
        RTLOG_INFO("[dashctx] XamSetDashContext({}) lr=0x{:08X} -> XAM : mot 0x81BFE098 = {}", value, lr,
                    __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + 0x81BFE098u)));
      return;
    }
  }
  dash::stubs::g_dash_context = ctx.r3.u32;
  ctx.r3.u64 = 0;
}
RT_HOOK_RAW(__imp__XamGetDashContext) {
  DASH_XAM_TITLE(XamGetDashContext);
  if (dash::xamredir::DashContextViaXam()) {
    SyncEarlyDashContext(ctx, base);
    if (dash::xamredir::CallXamExport("XamGetDashContext", ctx, base)) return;
  }
  ctx.r3.u64 = dash::stubs::g_dash_context.load();
}
// XamGetLanguageLocaleFallbackString(langue) : pointeur vers une chaîne large (UTF-16 big-endian) « en-US ».
RT_HOOK_RAW(__imp__XamGetLanguageLocaleFallbackString) {
  DASH_XAM_FWD(XamGetLanguageLocaleFallbackString);
  static std::atomic<u32> addr{0};
  u32 a = addr.load();
  if (!a) {
    static const char16_t kStr[] = u"en-US";
    a = RT_KERNEL_MEMORY()->SystemHeapAlloc(sizeof(kStr));
    auto* dst = reinterpret_cast<uint16_t*>(base + a);
    for (size_t i = 0; i < sizeof(kStr) / 2; ++i) dst[i] = __builtin_bswap16(static_cast<uint16_t>(kStr[i]));
    addr = a;
  }
  ctx.r3.u64 = a;
}
// Polices des Dashboards Kinect/Metro : XamGetLanguageTypeface(langue, taille, tampon) écrit le localisateur de la police de
// la langue ; XamGetLanguageTypefacePatch(langue) renvoie un pointeur vers le localisateur du correctif. La seule police
// de la mise à jour 17559 présente dans la flash est SegoeXbox-Light.xtt (media:\) : on l'utilise pour toutes les langues.
namespace dash::stubs {
constexpr char16_t kTypefaceLocator[] = u"file://media:/SegoeXbox-Light.xtt";
inline void PutWide(uint8_t* base, u32 addr, const char16_t* s, size_t n) {
  auto* dst = reinterpret_cast<uint16_t*>(base + addr);
  for (size_t i = 0; i < n; ++i) dst[i] = __builtin_bswap16(static_cast<uint16_t>(s[i]));
}
}  // namespace dash::stubs
RT_HOOK_RAW(__imp__XamGetLanguageTypeface) {
  DASH_XAM_FWD(XamGetLanguageTypeface);
  const u32 size = ctx.r4.u32, out = ctx.r5.u32;
  constexpr size_t n = sizeof(dash::stubs::kTypefaceLocator) / 2;  // avec le zéro final
  if (out && size >= n) dash::stubs::PutWide(base, out, dash::stubs::kTypefaceLocator, n);
  ctx.r3.u64 = 0;
}
RT_HOOK_RAW(__imp__XamGetLanguageTypefacePatch) {
  DASH_XAM_FWD(XamGetLanguageTypefacePatch);
  static std::atomic<u32> addr{0};
  u32 a = addr.load();
  if (!a) {
    constexpr size_t n = sizeof(dash::stubs::kTypefaceLocator) / 2;
    a = RT_KERNEL_MEMORY()->SystemHeapAlloc(n * 2);
    dash::stubs::PutWide(base, a, dash::stubs::kTypefaceLocator, n);
    addr = a;
  }
  ctx.r3.u64 = a;
}
// Pas de mode de préproduction. XamNuiIsDeviceReady et XamIsNuiAutomationEnabled : dash_xam_redirect.cpp (XAM recompilé,
// 0 sans XAM), le capteur lui-même : kernel_kinect.cpp.
RT_HOOK_RAW(__imp__XamGetStagingMode) {
  DASH_XAM_FWD(XamGetStagingMode); (void)base; ctx.r3.u64 = 0; }
// IoDismountVolumeByName(nom) : démontage d'un volume. Le stub du runtime renvoie une valeur non nulle ; la machine d'état
// du stockage de XAM (thread système) le rappelle alors sans fin. Il n'y a pas de volume à démonter : STATUS_SUCCESS.
RT_HOOK_RAW(__imp__IoDismountVolumeByName) { (void)base; ctx.r3.u64 = 0; }

// DrvGetContentStorageNotification et DrvSetContentStorageCallback : kernel_usbmass.cpp (supports USB de l'hôte ; sans support, la
// file est vide : échec, la boucle du thread de stockage de XAM se termine et signale l'événement 0x81BE0DF8).

// ObReferenceObjectByName(PANSI_STRING nom, attributs, type, contexte, *objet) : le runtime prend `nom` pour une chaîne C
// (l'adresse de l'ANSI_STRING est lue comme du texte : nom vide, recherche toujours en échec). XAM (threads système)
// appelle ensuite ObDereferenceObject(*objet) sans contrôler le statut : *objet n'est pas écrit et garde une valeur
// ancienne (0xBEBEBEBE, pointeurs d'objets précédents). Ce déréférencement décrémente le compte de handles d'un objet
// quelconque (dont le thread en cours de création du Dashboard, qui est alors détruit). Ici : nom lu comme ANSI_STRING,
// et *objet = 0 en cas d'échec.
// \Device\… absent : STATUS_NO_SUCH_DEVICE. XAM ouvre \Device\HdDvdRom dès le démarrage et, sur tout autre échec,
// reboucle sans pause pendant 30 s (sub_81884EF0 -> sub_81883CB8) : un cœur occupé 30 s. Les autres
// appelants (XAM, Dashboard) ne testent que le signe du statut.
RT_HOOK_RAW(__imp__ObReferenceObjectByName) {
  const u32 name_addr = ctx.r3.u32, out = ctx.r7.u32;
  const std::string_view name = runtime::system::util::TranslateAnsiStringAddress(RT_KERNEL_MEMORY(), name_addr);
  constexpr uint32_t kStatusNameNotFound = 0xC0000034u;  // X_STATUS_OBJECT_NAME_NOT_FOUND
  if (const uint32_t body = dash::usbmass::DeviceBody(base, name)) {  // \Device\MassN monté depuis un support de l'hôte
    if (out) *reinterpret_cast<uint32_t*>(base + out) = __builtin_bswap32(body);
    ctx.r3.u64 = 0;
    return;
  }
  uint32_t handle = 0xFFFFFFFFu;                         // X_INVALID_HANDLE_VALUE
  if (RT_KERNEL_OBJECTS()->GetObjectByName(name, &handle) == 0) {  // X_STATUS_SUCCESS
    auto object = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XObject>(handle);
    if (object) {
      object->RetainHandle();  // l'appelant prend la référence (libérée par ObDereferenceObject)
      if (out) *reinterpret_cast<uint32_t*>(base + out) = __builtin_bswap32(object->guest_object());
      ctx.r3.u64 = 0;
      return;
    }
  }
  if (out) *reinterpret_cast<uint32_t*>(base + out) = 0;
  constexpr uint32_t kStatusNoSuchDevice = 0xC000000Eu;  // X_STATUS_NO_SUCH_DEVICE
  ctx.r3.u64 = name.starts_with("\\Device\\") ? kStatusNoSuchDevice : kStatusNameNotFound;
}

// NetDll_WSAStartupEx(appelant, version, &WSADATA, drapeaux) : le runtime n'implémente que NetDll_WSAStartup (succès, WSADATA rempli) et
// laisse la variante Ex en stub (r3 inchangé = 2, soit un échec). signin.xex l'appelle par XexGetProcedureAddress(xam.xex, 36) :
// il quittait aussitôt avec 80004005 (« This feature is temporarily unavailable », palier N4). Même traitement que WSAStartup :
// démarrage de Winsock sans réseau (les opérations de socket échouent ensuite d'elles-mêmes).
RT_HOOK_RAW(__imp__NetDll_WSAStartupEx) {
  DASH_XAM_FWD(NetDll_WSAStartupEx);
  static PPCFunc* fn = dash::RuntimeFunction("__imp__NetDll_WSAStartup");
  fn(ctx, base);
}

// NetDll_XNetStartupEx : le Dashboard la prend par XexGetProcedureAddress(xam.xex, 80), comme signin.xex la précédente ; mode profil
// XAM : la pile réseau de XAM, qui sert déjà ses sockets.
RT_HOOK_RAW(__imp__NetDll_XNetStartupEx) {
  DASH_XAM_FWD(NetDll_XNetStartupEx);
  static PPCFunc* fn = dash::RuntimeFunction("__imp__NetDll_XNetStartupEx");
  fn(ctx, base);
}

// XexGetProcedureAddress(module, ordinal ou nom, &adresse). Mode titre : un titre qui cherche un export de xam.xex à l'exécution
// reçoit celui de XAM recompilé, comme ses imports statiques. Kinect Adventures! (sub_82D8B350) prend NetDll_XNetStartupEx (ordinal 80)
// ainsi dès que XamGetSystemVersion (servi par XAM) dépasse 2.0.10930 : le relais du runtime (stub) laissait la pile réseau de XAM jamais
// démarrée, et NetDll_XNetGetTitleXnAddr (XAM) rendait « en attente » pour toujours (boucle de sub_82AFB5F8, écran noir).
RT_HOOK_RAW(__imp__XexGetProcedureAddress) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__XexGetProcedureAddress");
  if (dash::xamredir::TitleXamProcedureAddress(ctx, base)) return;
  rt(ctx, base);
}

RT_EXPORT(__imp__XUsbcamCreate, dash::stubs::XUsbcamCreate_entry)
RT_EXPORT(__imp__XUsbcamGetState, dash::stubs::XUsbcamGetState_entry)
RT_EXPORT_NOEFFECT(__imp__XUsbcamDestroy, 0)
RT_EXPORT_STUB_RETURN(__imp__XUsbcamGetConfig, dash::stubs::kErrorDeviceNotConnected)
RT_EXPORT_STUB_RETURN(__imp__XUsbcamSetConfig, dash::stubs::kErrorDeviceNotConnected)
RT_EXPORT_STUB_RETURN(__imp__XUsbcamSetView, dash::stubs::kErrorDeviceNotConnected)
RT_EXPORT_STUB_RETURN(__imp__XUsbcamSetCaptureMode, dash::stubs::kErrorDeviceNotConnected)
RT_EXPORT_STUB_RETURN(__imp__XUsbcamReadFrame, dash::stubs::kErrorDeviceNotConnected)
RT_EXPORT(__imp__KeGetImagePageTableEntry, dash::stubs::KeGetImagePageTableEntry_entry)
RT_EXPORT(__imp__KeQueryInterruptTime, dash::stubs::KeQueryInterruptTime_entry)

// ---- Audio et contenu : imports que le runtime laissait en RT_EXPORT_STUB (r3 inchangé = valeur arbitraire) --------------------
// Relevés au banc du 2026-12-07 (dash.log, un appel chacun au démarrage). Aucun mélangeur par catégorie n'existe côté hôte : les
// réglages sont retenus et relus, sans effet sur la sortie.
namespace dash::stubs {
std::atomic<u32> g_speaker_config{0x00010001};  // même valeur par défaut que XAudioGetSpeakerConfig du runtime (stéréo)
}  // namespace dash::stubs

// Les trois imports XAudio* ci-dessous sont des exports de xboxkrnl.exe (pas de XAM) : jamais routés vers XAM recompilé en mode titre
// (DASH_XAM_TITLE les refusait en E_FAIL, journal `[error] [xamredir] ... refusé`, Trials Fusion 19/12).
// XAudioSetSpeakerConfig(config) : retient la configuration, relue par XAudioGetSpeakerConfig.
RT_HOOK_RAW(__imp__XAudioSetSpeakerConfig) {
  (void)base;
  dash::stubs::g_speaker_config = ctx.r3.u32;
  ctx.r3.u64 = 0;  // X_ERROR_SUCCESS
}
RT_HOOK_RAW(__imp__XAudioGetSpeakerConfig) {
  if (ctx.r3.u32) *reinterpret_cast<uint32_t*>(base + ctx.r3.u32) = __builtin_bswap32(dash::stubs::g_speaker_config.load());
  ctx.r3.u64 = 0;
}
// XAudioSetVoiceCategoryVolume(catégorie, volume flottant en f1) : succès, sans effet (XAudioGetVoiceCategoryVolume du runtime rend 1,0).
RT_HOOK_RAW(__imp__XAudioSetVoiceCategoryVolume) {
  (void)base;
  ctx.r3.u64 = 0;
}
// XamGetLocaleEx(max_country, max_locale) : ordinal 1495, absent de XAM 13604 (un titre plus récent l'importe ; refusé il rendait E_FAIL).
// = XamGetLocale de XAM recompilé (région de la console) ramené dans la borne max_locale ; ? même contrat que le HLE du runtime
// (xeXamGetLocaleEx : locale si <= max_locale, sinon repli US = 36). Sans XAM recompilé (Dashboard hors mode XAM) : repli US.
RT_HOOK_RAW(__imp__XamGetLocaleEx) {
  const uint32_t max_locale = ctx.r4.u32;
  uint32_t locale = 36;
  if (dash::xamredir::CallXamExport("XamGetLocale", ctx, base)) locale = ctx.r3.u32;
  ctx.r3.u64 = locale <= max_locale ? locale : 36;
}
// XVoicedIsActiveProcess() : le fil voix du jeu l'appelle ~420 fois/s (Trials Fusion) ; RT_EXPORT_STUB laissait r3 inchangé (valeur
// arbitraire) et journalisait un avertissement par appel (114 593 lignes en 4 min). Aucun traitement de voix (casque) : processus
// inactif = 0 (FALSE), sans journal. ? effet sur la cadence d'appel du jeu à mesurer.
RT_HOOK_RAW(__imp__XVoicedIsActiveProcess) {
  (void)base;
  ctx.r3.u64 = 0;
}
// XGetAudioFlags() : indicateurs audio de la console (XC_AUDIO_FLAGS : 0 = sortie analogique stéréo, sans AC3/DTS encodé). ? valeur
// non confrontée à une console : le Deck n'a qu'une sortie stéréo.
RT_HOOK_RAW(__imp__XGetAudioFlags) {
  DASH_XAM_FWD(XGetAudioFlags);
  (void)base;
  ctx.r3.u64 = 0;
}
// XamContentRegisterChangeCallback(...) : abonnement aux changements de contenu (montage/retrait de périphériques de stockage). Les
// montages ne changent que par le Dashboard lui-même : l'abonnement réussit, le rappel n'est jamais appelé.
RT_HOOK_RAW(__imp__XamContentRegisterChangeCallback) {
  DASH_XAM_FAMILY(ContentViaXam, XamContentRegisterChangeCallback);
  (void)base;
  ctx.r3.u64 = 0;
}

// ExExpansionCall(id, fonction, tampon, 0, 0) : appel d'une extension de l'hyperviseur (ExExpansionInstall). Seul id appelé :
// 0x50563033, fonctions 1 (sans tampon : dash sub_922A6348, hud sub_913F94A0 ; r3 < 0 -> message du HUD), 2 (&statut u32 du contrôle
// d'une empreinte de 20 octets au montage d'un paquet, XAM sub_8185D860 : 0 ou 0x80070005), 3 (copie d'une entrée de licence de 16
// octets, XAM sub_8185D5F0) et 4 (&bits de licence d'un paquet d'arcade 0xD0000, sub_8185DBF0, sub_8185D860). XAM relit le tampon,
// jamais r3. Pas d'extension sur l'hôte : tampon inchangé (le verdict de XAM fait foi), STATUS_SUCCESS. Le stub du runtime laissait
// r3 = id (positif) : même issue, sans les ~2 avertissements « STUB » par montage de paquet.
RT_HOOK_RAW(__imp__ExExpansionCall) {
  (void)base;
  ctx.r3.u64 = 0;
}
