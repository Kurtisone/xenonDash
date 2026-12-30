// xenondash common - périphériques attendus par XAM recompilé (voir dash_xam_runtime.h).

#include "dash_xam_runtime.h"

#include "kernel_runtime_fn.h"

#include <strings.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <vector>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include <runtime/filesystem/devices/game_source.h>
#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/hook.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/logging.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/guest_path.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xex_module.h>
#include <runtime/system/xthread.h>
#include "dash_xam_redirect.h"
#include <runtime/cvar.h>

RTCVAR_DECLARE(std::string, game_data_root);

namespace dash::xamrt {

namespace fs = std::filesystem;

// Répertoire d'état des périphériques factices : DASH_XAM_STATE, sinon ${XDG_DATA_HOME:-~/.local/share}/xenondash/xam.
fs::path StateDir() {
  if (const char* e = std::getenv("DASH_XAM_STATE"); e && *e) return e;
  if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return fs::path(x) / "xenondash" / "xam";
  const char* home = std::getenv("HOME");
  return fs::path(home ? home : ".") / ".local" / "share" / "xenondash" / "xam";
}

namespace {
std::atomic<bool> g_title_mode{false};
std::mutex g_data_root_mu;
fs::path g_data_root;  // vide : game_data_root
}  // namespace

fs::path DataRoot() {
  {
    std::lock_guard lock(g_data_root_mu);
    if (!g_data_root.empty()) return g_data_root;
  }
  return fs::absolute(RTCVAR_GET(game_data_root));
}
void SetDataRoot(const fs::path& root) {
  std::lock_guard lock(g_data_root_mu);
  g_data_root = root.empty() ? fs::path() : fs::absolute(root);
}
bool TitleMode() { return g_title_mode.load(); }
void SetTitleMode(bool on) { g_title_mode.store(on); }
const char* ModulePrefix() { return TitleMode() ? "xamdata:" : "game:"; }

namespace {

// Périphérique hôte de la partition système étendue (voir MountSystemExtPartition).
constexpr std::string_view kSystemExtHostDevice = "\\Device\\HostSystemExtPartition";

// Monte `dir` sous `device` (ex. \Device\MU0). Un échec est journalisé sans interrompre le démarrage.
void Mount(runtime::filesystem::VirtualFileSystem* vfs, const std::string& device, const fs::path& dir, bool read_only) {
  if (!read_only) {
    std::error_code ec;
    fs::create_directories(dir, ec);
  }
  auto dev = std::make_unique<runtime::filesystem::HostPathDevice>(device, dir, read_only);
  if (!dev->Initialize() || !vfs->RegisterDevice(std::move(dev))) {
    RTLOG_WARN("[dash] {} : montage sur {} impossible", device, dir.string());
    return;
  }
  RTLOG_INFO("[dash] {} monté sur {}", device, dir.string());
}

// Thread hôte dont le processus est le processus système (même corps que runtime::system::XHostThread::Execute).
class SystemHostThread : public runtime::system::XThread {
 public:
  SystemHostThread(runtime::system::KernelState* ks, uint32_t stack_size, std::function<int()> fn)
      : XThread(ks, stack_size, 0, 0, 0, 0, false, false, ks->GetSystemProcess()),
        ks_(ks),
        fn_(std::move(fn)) {}

  void Execute() override {
    ks_->OnThreadExecute(this);
    thread_state()->context()->fpscr.InitHost();  // comme XHostThread::Execute du runtime (exceptions flottantes masquées)
    int ret = fn_();
    Exit(ret);
  }

 private:
  runtime::system::KernelState* ks_;
  std::function<int()> fn_;
};

std::atomic<uint32_t> g_xam_lo{0}, g_xam_hi{0};

}  // namespace

void SetXamImageRange(uint32_t base, uint32_t size) {
  g_xam_lo.store(base);
  g_xam_hi.store(base + size);
}

// Les modules XUI du HUD (hud, vk, signin, createprofile... : bases 0x90100000-0x917E7000, avant dash.xex à 0x92000000) sont des
// extensions de XAM : leur code est traité comme celui de XAM (système, noms nus de XexLoadImage...).
bool InXamImage(uint32_t addr) {
  return (addr >= g_xam_lo.load() && addr < g_xam_hi.load()) || (addr >= 0x90000000u && addr < 0x91800000u);
}

void MountFlash(runtime::filesystem::VirtualFileSystem* vfs, const fs::path& flash_dir) {
  if (!fs::is_directory(flash_dir)) {
    RTLOG_WARN("[dash] {} absent : la flash (\\SystemRoot) ne sera pas montée", flash_dir.string());
    return;
  }
  Mount(vfs, "\\SystemRoot", flash_dir, true);
  Mount(vfs, "\\Device\\Flash", flash_dir, true);
  // game: -> la flash. Les modules d'interface que XAM charge par leur nom nu sont rediriges vers
  // game:\flash\<nom> (voir le crochet XexLoadImage plus bas), et ce chemin n'existait pas comme
  // peripherique : chaque tentative echouait (« VFS: 'game:\flash\hud.xex' -> [no device] »).
  // Mesure du 2026-11-20 : 356 echecs et 356 nouvelles tentatives de chargement de hud.xex en 40 s,
  // soit une boucle qui ne peut pas aboutir. Un fichier present dans la flash est desormais
  // joignable par les deux chemins.
  Mount(vfs, "game:", flash_dir, true);
  // \Device\CdRom0 : XAM cree au boot le lien symbolique GAME: -> \Device\CdRom0 (detection du
  // lecteur de disque, comportement console). Sans peripherique derriere, ce lien pend et masque
  // game: (la correspondance des prefixes est insensible a la casse, l'ordre de la map arbitre) :
  // les chargements de modules des scenes du systeme UI echouaient (« no device »). Sur la console
  // le lecteur existe meme sans disque : on le monte sur un dossier VIDE (pas de disque insere),
  // et non sur les donnees — monter les assets fait voir a XAM un « disque non reconnu »
  // (mesure du 2026-11-21 : le titre de la boite d'erreur du demarrage est « Unrecognized... »).
  const fs::path cdrom_dir = StateDir() / "cdrom";
  std::error_code ec;
  fs::create_directories(cdrom_dir, ec);
  Mount(vfs, "\\Device\\CdRom0", cdrom_dir, true);
}

void MountXamDevices(runtime::filesystem::VirtualFileSystem* vfs) {
  const fs::path root = StateDir();
  Mount(vfs, "\\Device\\Harddisk0\\Partition1", root / "hdd", false);
  Mount(vfs, "\\Device\\MU0", root / "mu0", false);
}

void MountTitleDevices(runtime::filesystem::VirtualFileSystem* vfs, const fs::path& data_root, const fs::path& game_root) {
  // Flash de la console (\SystemRoot) : polices, xam.xex, hud.xex, modules XUI.
  Mount(vfs, "\\SystemRoot", data_root / "flash", true);
  Mount(vfs, "\\Device\\Flash", data_root / "flash", true);
  // Disque dur : la racine de XAM (Content\<XUID>\..., profils, cache). Le runtime y avait monté game_data_root (le dossier du jeu) : ce
  // montage est retiré. Le NullDevice \Device\Harddisk0 du runtime (accès bruts aux partitions) masquerait un nouveau montage direct (le
  // VFS prend le premier préfixe enregistré, voir MountSystemExtPartition) : périphérique hôte de nom propre, et lien de la console.
  if (!vfs->UnregisterDevice("\\Device\\Harddisk0\\Partition1"))
    RTLOG_WARN("[xamhost] \\Device\\Harddisk0\\Partition1 du runtime introuvable (montage du jeu non retiré)");
  Mount(vfs, "\\Device\\XamHdd", data_root, false);
  vfs->RegisterSymbolicLink("\\Device\\Harddisk0\\Partition1", "\\Device\\XamHdd");
  // Chemins des modules de XAM en mode titre (ModulePrefix) : xamdata:\xam.xex, xamdata:\flash\hud.xex (mêmes chemins normalisés
  // que les modules enregistrés par le Dashboard : xam.xex, flash/hud.xex).
  vfs->RegisterSymbolicLink("xamdata:", "\\Device\\XamHdd");
  Mount(vfs, "\\Device\\MU0", StateDir() / "mu0", false);
  MountSystemExtPartition(vfs, data_root / "SystemExtPartition");
  // Lecteur de disque : le jeu (lecture seule), comme sur la console qui exécute un jeu sur disque. game:, d: (minuscules, posés par le
  // runtime) et GAME:, D: (majuscules, comparaison des liens sensible à la casse) désignent le lecteur. UnregisterSymbolicLink compare
  // sans tenir compte de la casse : on retire toutes les variantes avant de reposer les quatre liens. game_root : dossier extrait, ou
  // l'image ou le paquet du jeu, lus sur place.
  if (auto disc = runtime::filesystem::CreateGameDevice("\\Device\\CdRom0", game_root, true); !disc || !vfs->RegisterDevice(std::move(disc)))
    RTLOG_ERROR("[xamhost] jeu illisible : {} (\\Device\\CdRom0 non monté)", game_root.string());
  for (const char* link : {"game:", "d:"}) {
    while (vfs->UnregisterSymbolicLink(link)) {
    }
  }
  for (const char* link : {"game:", "d:", "GAME:", "D:"}) vfs->RegisterSymbolicLink(link, "\\Device\\CdRom0");
  RTLOG_INFO("[xamhost] mode titre : jeu sur \\Device\\CdRom0 ({}), disque dur et flash de XAM sur {}", game_root.string(),
              data_root.string());
}

// Chemin sous lequel le module de la partition système étendue `name` (résolu par le VFS en `resolved`, sous
// kSystemExtHostDevice) est enregistré comme recompilé ; nullopt s'il ne l'est pas. FindRecompiledModule compare le chemin
// normalisé à l'égalité stricte, et le chargeur du runtime (LoadUserModule) refait la même recherche avec le chemin reçu : le
// guest_path du manifeste emploie l'alias de XAM (\sep\20352400\...) ; un appel par un autre alias de la même partition
// (\Device\Harddisk0\SystemExtPartition\...) serait refusé à tort, ou chargé sans son code recompilé. On essaie donc aussi
// le chemin relatif à la partition sous chacun des alias connus, en vérifiant que l'alias résout vers le même fichier ;
// l'appelant passe alors ce chemin-là au runtime.
std::optional<std::string> RecompiledSystemExtPath(runtime::system::KernelState* ks, const char* name,
                                                   const std::string& resolved) {
  if (ks->FindRecompiledModule(name)) return std::string(name);
  const std::string rel = resolved.substr(kSystemExtHostDevice.size());  // "\20352400\Guide.AvatarMiniCreator.xex"
  for (const char* alias : {"\\sep", "\\Device\\Harddisk0\\SystemExtPartition"}) {
    std::string cand = alias + rel;
    if (!ks->FindRecompiledModule(cand)) continue;
    auto* e = RT_KERNEL_FS()->ResolvePath(cand);
    if (!e || runtime::system::NormalizeGuestPath(e->absolute_path()) == runtime::system::NormalizeGuestPath(resolved)) return cand;
  }
  return std::nullopt;
}

bool IsUnrecompiledSystemExtModule(runtime::system::KernelState* ks, const char* name) {
  auto* entry = std::strpbrk(name, "\\/:") ? RT_KERNEL_FS()->ResolvePath(name) : nullptr;
  if (!entry || !entry->absolute_path().starts_with(kSystemExtHostDevice)) return false;
  return !ks->GetModule(name) && !RecompiledSystemExtPath(ks, name, entry->absolute_path());
}

void MountSystemExtPartition(runtime::filesystem::VirtualFileSystem* vfs, const fs::path& dir) {
  if (!fs::is_regular_file(dir / "system.manifest")) {
    RTLOG_WARN("[dash] {} sans system.manifest : partition système étendue absente (index des paquets de XAM vide)",
                dir.string());
    return;
  }
  // Le runtime enregistre avant nous un NullDevice sur \Device\Harddisk0 (accès bruts aux partitions) et le VFS prend le premier
  // périphérique dont le préfixe correspond : un montage direct sous \Device\Harddisk0\SystemExtPartition serait masqué
  // (« entry not found ... on device '\Device\Harddisk0' »). Le chemin de la console est donc un lien symbolique (résolu
  // avant la recherche du périphérique) vers un périphérique hôte de nom propre.
  const std::string host(kSystemExtHostDevice);
  Mount(vfs, host, dir, true);
  vfs->RegisterSymbolicLink("\\Device\\Harddisk0\\SystemExtPartition", host);
}

// UsbdBootEnumerationDoneEvent (xboxkrnl 0x2DB) : le runtime l'initialise signalé avec type = 1, soit
// EventSynchronizationObject (réarmement automatique) : le premier KeWaitForSingleObject consomme le signal, les suivants
// bloquent pour toujours (le fil d'initialisation de XAM, sub_81878E10, attend cet événement après un autre fil).
// Sur la console c'est un événement de notification (type 0) signalé en permanence.
void FixKernelVariables(runtime::system::KernelState* ks, runtime::exec::ExportResolver* resolver, uint32_t kernel_version) {
  // XboxHardwareInfo.Flags (xboxkrnl 0x156) : le runtime renvoie 0x20 seul (disque dur présent). L'initialisation du HUD de
  // XAM (sub_81872230 : sub_818A2F90, qui charge huduiskin.xex et hud.xex) n'est lancée que si le bit 0x200 est posé.
  if (auto* hw = resolver ? resolver->GetExportByOrdinal("xboxkrnl.exe", 0x0156) : nullptr; hw && hw->variable_ptr) {
    auto* flags = reinterpret_cast<uint32_t*>(ks->memory()->virtual_membase() + hw->variable_ptr);
    *flags = __builtin_bswap32(__builtin_bswap32(*flags) | 0x200u);
    RTLOG_INFO("[dash] XboxHardwareInfo.Flags = 0x{:08X}", __builtin_bswap32(*flags));
    // XboxHardwareInfo.BldrFlags (u16 à +14, le runtime laisse 0) : bit 0x1000 = variante matérielle 1, 0x2000 = variante 2. XAM
    // (sub_8189C980) y choisit « file://media:/Xenon{C,JK,SC}Latin.xttp1|2 », correctif de police livré par la mise à jour 13604
    // (importé sous le nom .xttp1) ; sans bit, la police de base seule. Mesuré (Guide, 16/12) : avec le correctif, texte plus
    // large (« Xbox Guide » 121 -> 133 px). Posé seulement si XenonCLatin.xttp1 est dans media: ; DASH_BLDR_FLAGS=<hexa> impose
    // la valeur (0 = désactivé). Les mêmes bits sélectionnent aussi des variantes « p1/p2 » de chemins de modules (sub_81869E60,
    // sub_818DDBF8).
    uint16_t bldr = 0;
    if (const char* e = std::getenv("DASH_BLDR_FLAGS"); e && *e) {
      bldr = static_cast<uint16_t>(std::strtoul(e, nullptr, 16));
    } else {
      std::error_code ec;
      if (fs::is_regular_file(DataRoot() / "flash" / "XenonCLatin.xttp1", ec)) bldr = 0x1000;
    }
    if (bldr) {
      const uint16_t be = __builtin_bswap16(bldr);
      std::memcpy(reinterpret_cast<uint8_t*>(flags) + 14, &be, sizeof(be));
      RTLOG_INFO("[dash] XboxHardwareInfo.BldrFlags = 0x{:04X}", bldr);
    }
  }
  // Mot u16 d'une page fixe du noyau (pas un export) : bit 0 = pays de la console modifiable. Seul dash.xex le lit : à 0, la ligne
  // « Locale » de Console Settings est grisée (sub_922610C8, avec le contrôle parental coupé) et la première utilisation saute le
  // choix du pays (sub_9231F2C8, dashSysCslSetCountry.xur). XAM lit d'autres bits du même mot, laissés à 0.
  constexpr uint32_t kKernelConsoleFlags = 0x8E038614;
  const uint16_t locale_allowed = __builtin_bswap16(uint16_t(1));
  std::memcpy(ks->memory()->virtual_membase() + kKernelConsoleFlags, &locale_allowed, sizeof(locale_allowed));
  // XboxKrnlVersion (xboxkrnl 0x158) : le runtime annonce 2.15.65535.0. Sur la console le noyau et le Dashboard sont de la même
  // version système ; XAM compare la version de system.manifest (partition système étendue) à celle du noyau
  // (sub_818BE8B8 : sub_818BF860 contre sub_818B4E80) et ignore un manifeste d'une autre version : l'index de son
  // gestionnaire de paquets restait vide. On reprend la version du Dashboard (en-tête d'exécution de l'exécutable).
  if (auto* kv = resolver ? resolver->GetExportByOrdinal("xboxkrnl.exe", 0x0158) : nullptr; kv && kv->variable_ptr) {
    auto mod = ks->GetExecutableModule();
    const auto* info = mod && mod->xex_module() ? mod->xex_module()->opt_execution_info() : nullptr;
    if (info || kernel_version) {
      // Jeu hébergeant XAM (mode titre) : la version du système (celle du Dashboard), pas celle du jeu.
      const uint32_t v = kernel_version ? kernel_version : uint32_t(info->version_value);  // majeur:4 mineur:4 build:16 qfe:8
      uint8_t* p = ks->memory()->virtual_membase() + kv->variable_ptr;
      const uint16_t major = v >> 28, minor = (v >> 24) & 0xF, build = (v >> 8) & 0xFFFF;
      const uint8_t qfe = v & 0xFF;
      p[0] = major >> 8; p[1] = major & 0xFF;
      p[2] = minor >> 8; p[3] = minor & 0xFF;
      p[4] = build >> 8; p[5] = build & 0xFF;
      p[7] = qfe;
      RTLOG_INFO("[dash] XboxKrnlVersion = {}.{}.{}.{} (version du Dashboard)", major, minor, build, qfe);
    }
  }
  // NOTE (2026-11-20) : le compteur d'interfaces systeme de XAM (0x81BFCAE8) vaut 4 plus tard dans
  // l'execution, et le remettre a zero au demarrage ne change rien (il vaut deja 0 ici). Ce n'est
  // donc pas lui qui maintient l'indicateur d'activite a l'ecran. Piste ecartee par la mesure.
  auto* e = resolver ? resolver->GetExportByOrdinal("xboxkrnl.exe", 0x02DB) : nullptr;
  if (!e || !e->variable_ptr) return;
  uint8_t* hdr = ks->memory()->virtual_membase() + e->variable_ptr;
  if (hdr[0] == 1) {
    hdr[0] = 0;  // EventNotificationObject
    RTLOG_INFO("[dash] UsbdBootEnumerationDoneEvent (0x{:08X}) : événement de notification", e->variable_ptr);
  }
}

void RunInSystemProcess(runtime::system::KernelState* ks, std::function<int()> fn) {
  runtime::system::object_ref<SystemHostThread> t(new SystemHostThread(ks, 256 * 1024, std::move(fn)));
  t->set_name("XAM load");
  t->Create();
  t->Wait(0, 0, 0, nullptr);
}

// Variante NON bloquante : le thread vit jusqu'a la fin du processus et l'appelant repart tout de
// suite. Le chargement de XAM dans OnPostSetup bloquait le thread principal AVANT le premier dessin
// du Dashboard : aucun appel D3D n'arrivait, donc aucun device Vulkan n'etait cree et l'ecran
// restait noir (voir docs/xam_recompile.md). Le thread doit rester reference : un
// object_ref local le detruirait en fin de fonction.
void RunInSystemProcessAsync(runtime::system::KernelState* ks, std::function<int()> fn) {
  static std::mutex mu;
  static std::vector<runtime::system::object_ref<SystemHostThread>> alive;  // vivants jusqu'a la fin
  runtime::system::object_ref<SystemHostThread> t(new SystemHostThread(ks, 256 * 1024, std::move(fn)));
  t->set_name("XAM load");
  t->Create();
  std::lock_guard lock(mu);
  alive.push_back(std::move(t));
}

}  // namespace dash::xamrt

// KeGetCurrentProcessType : 2 (système) pour le code de XAM recompilé, quel que soit le fil (voir SetXamImageRange). Le
// code appelant est reconnu par l'adresse de retour (ctx.lr). La fonction du runtime vient de kernel_runtime_fn.h.
namespace {
thread_local bool t_title_call = false;
}
void dash::xamrt::SetTitleCall(bool on) { t_title_call = on; }

RT_HOOK_RAW(__imp__KeGetCurrentProcessType) {
  static PPCFunc* fn = dash::RuntimeFunction("__imp__KeGetCurrentProcessType");
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  fn(ctx, base);
  if (dash::xamrt::InXamImage(lr)) ctx.r3.u64 = (t_title_call && lr == 0x8187BAC4u) ? 1 : 2;
}

// KeBugCheck / KeBugCheckEx : plus de crochet ici. Le runtime (xboxkrnl_debug.cpp) arrête le programme au niveau critique
// avec le code, les paramètres, l'appelant invité (lr) et le fil : « [FATAL] *** STOP: 0x… » dans dash.log, puis abort().

// XexLoadImage : XAM charge ses modules d'interface par leur nom nu ("hud.xex", "signin.xex", "vk.xex"...), que la console
// cherche dans la flash. Le runtime résout un nom nu dans le dossier du module exécutable (ici \Device\Harddisk0\Partition1,
// le périphérique d'état de XAM) : le fichier n'y est pas. Pour les appels venant de XAM, un nom nu présent dans la
// flash (\SystemRoot) est remplacé par game:\flash\<nom> (même fichier ; ce chemin est celui que le manifeste donne aux
// modules recompilés, ex. game:\flash\hud.xex) ; les autres noms passent tels quels au runtime.
//
// Un module de la partition système étendue (MountSystemExtPartition) qui n'est pas recompilé est
// refusé (STATUS_OBJECT_NAME_NOT_FOUND, *hmodule = 0) : son code n'existe pas ici, le runtime chargerait une image dont le
// point d'entrée n'est pas dans la table des fonctions. Cas observé : après connexion d'un profil sans avatar, signin.xex
// trouve Guide.AvatarMiniCreator.xex dans l'index des paquets (XamPackageManagerGetFileSize) et appelle
// XamShowAvatarMiniCreatorUI ; XAM chargeait alors ce module non recompilé et le Guide restait un panneau vide. Refusé,
// XAM revient au HUD. Limité à cette partition : les modules de ressources de la flash (huduiskin.xex...) se chargent
// sans code recompilé et doivent passer.
RT_HOOK_RAW(__imp__XexLoadImage) {
  static PPCFunc* fn = dash::RuntimeFunction("__imp__XexLoadImage");
  if (dash::xamrt::InXamImage(static_cast<uint32_t>(ctx.lr)) && ctx.r3.u32) {
    const char* name = reinterpret_cast<const char*>(base + ctx.r3.u32);
    // XAM passe par ses propres liens symboliques (ex. \sep\20352400\Guide.AvatarMiniCreator.xex) : le chemin est résolu
    // par le VFS et c'est le périphérique hôte de la partition qui est reconnu.
    auto* entry = std::strpbrk(name, "\\/:") ? RT_KERNEL_FS()->ResolvePath(name) : nullptr;
    if (entry && entry->absolute_path().starts_with(dash::xamrt::kSystemExtHostDevice)) {
      auto* ks = RT_KERNEL_STATE();
      auto recomp = ks->GetModule(name) ? std::optional<std::string>(name)
                                        : dash::xamrt::RecompiledSystemExtPath(ks, name, entry->absolute_path());
      if (recomp && *recomp != name) {
        // Même module, autre alias : le runtime doit recevoir le chemin enregistré pour câbler le code recompilé.
        static std::mutex amu;
        static std::map<std::string, uint32_t> alias_cache;  // chemin enregistré -> chaîne invitée
        std::lock_guard<std::mutex> lock(amu);
        uint32_t& g = alias_cache[*recomp];
        if (!g) {
          g = RT_KERNEL_MEMORY()->SystemHeapAlloc(static_cast<uint32_t>(recomp->size() + 1));
          std::memcpy(base + g, recomp->c_str(), recomp->size() + 1);
        }
        RTLOG_INFO("[xam] XexLoadImage(\"{}\") -> {} (chemin du module recompilé)", name, *recomp);
        ctx.r3.u64 = g;
        name = reinterpret_cast<const char*>(base + g);
      }
      if (!recomp) {
        RTLOG_WARN("[xam] XexLoadImage(\"{}\") refusé : module non recompilé", name);
        if (ctx.r6.u32) {
          uint8_t* h = base + ctx.r6.u32;
          h[0] = h[1] = h[2] = h[3] = 0;
        }
        ctx.r3.u64 = 0xC0000034;  // STATUS_OBJECT_NAME_NOT_FOUND
        return;
      }
    }
    if (*name && !std::strpbrk(name, "\\/:")) {
      static std::mutex mu;
      static std::map<std::string, uint32_t> cache;  // nom nu -> chaîne invitée "\SystemRoot\<nom>" (0 : absent de la flash)
      uint32_t guest = 0;
      {
        std::lock_guard<std::mutex> lock(mu);
        auto it = cache.find(name);
        if (it == cache.end()) {
          const std::string full = std::string(dash::xamrt::ModulePrefix()) + "\\flash\\" + name;
          uint32_t g = 0;
          if (RT_KERNEL_FS()->ResolvePath(std::string("\\SystemRoot\\") + name)) {
            g = RT_KERNEL_MEMORY()->SystemHeapAlloc(static_cast<uint32_t>(full.size() + 1));
            std::memcpy(base + g, full.c_str(), full.size() + 1);
          }
          it = cache.emplace(name, g).first;
        }
        guest = it->second;
      }
      if (guest) {
        RTLOG_INFO("[xam] XexLoadImage(\"{}\") -> {}\\flash\\{}", name, dash::xamrt::ModulePrefix(), name);
        ctx.r3.u64 = guest;
      }
    }
  }
  fn(ctx, base);
}

// XdfLoadXexFromCache(nom, drapeaux, version minimale, &module) : le Dashboard charge ses modules « système » (dashnui.xex, par
// sub_921751D0 : nom nu, drapeaux 8 ; dash.nuihub.xex, par sub_924268A0 via sub_9216E270 : message 0x41) par le cache XDF, que le runtime ne
// connaît pas (stub : r3 inchangé, *module jamais écrit, puis XexGetProcedureAddress sur un module nul). Pour ces modules (recompilés,
// partition système étendue), même sémantique que XexLoadImage avec le chemin enregistré dans le manifeste ; les autres noms gardent le
// stub du runtime (comportement inchangé).
extern "C" RT_FUNC(__imp__XexLoadImage);
namespace {
struct CacheModule {
  const char* name;
  const char* path;
  uint32_t guest;  // chaîne invitée du chemin (allouée au premier usage)
};
CacheModule g_cache_modules[] = {
    {"dashnui.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\dashnui.xex", 0},
    {"dash.nuihub.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\dash.nuihub.xex", 0},
    // Calibration audio du Kinect Tuner (commande de lancement 0x3F, nom écrit par Guide.NuiTroubleshooter.xex).
    {"dash.NuiTroubleshooter.lex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\Dash.NuiTroubleshooter.lex", 0},
    // OOBE Kinect (applications du Dashboard) : ? chargées par ce chemin, à confirmer par le journal « [nui] XdfLoadXexFromCache : nom non servi ».
    {"dash.NuiFirstUse.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\dash.NuiFirstUse.xex", 0},
    {"dash.natalpregame.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\dash.natalpregame.xex", 0},
    {"dash.firstuse.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\dash.firstuse.xex", 0},
    // Autres extensions et applications du Dashboard.
    {"Dash.FieldCalibration.lex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\Dash.FieldCalibration.lex", 0},
    {"Dash.Kiosk.lex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\Dash.Kiosk.lex", 0},
    {"Dash.AttractionScreen.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\Dash.AttractionScreen.xex", 0},
    {"dash.ExtraAVCodecs.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\dash.ExtraAVCodecs.xex", 0},
    {"Dash.MP.Offline.lex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\Dash.MP.Offline.lex", 0},
    {"livepack.xex", "\\Device\\Harddisk0\\SystemExtPartition\\20352400\\livepack.xex", 0},
};
}  // namespace
RT_HOOK_RAW(__imp__XdfLoadXexFromCache) {
  DASH_XAM_TITLE(XdfLoadXexFromCache);
  static PPCFunc* fn = dash::RuntimeFunction("__imp__XdfLoadXexFromCache");
  const uint32_t lr = static_cast<uint32_t>(ctx.lr);
  if (ctx.r3.u32 && lr >= 0x92000000u && lr < 0x93000000u) {
    const char* req = reinterpret_cast<const char*>(base + ctx.r3.u32);
    for (auto& m : g_cache_modules) {
      if (strcasecmp(req, m.name) != 0) continue;
      static std::mutex mu;
      {
        std::lock_guard<std::mutex> lock(mu);
        if (!m.guest) {
          const size_t n = std::strlen(m.path);
          m.guest = RT_KERNEL_MEMORY()->SystemHeapAlloc(static_cast<uint32_t>(n + 1));
          std::memcpy(base + m.guest, m.path, n + 1);
        }
      }
      const uint32_t out = ctx.r6.u32, flags = ctx.r4.u32;
      ctx.r3.u64 = m.guest;
      __imp__XexLoadImage(ctx, base);
      uint32_t h = 0;
      if (out) std::memcpy(&h, base + out, 4);
      RTLOG_INFO("[nui] XdfLoadXexFromCache(\"{}\", flags 0x{:X}) par dash.xex (lr=0x{:08X}) -> XexLoadImage 0x{:08X}, module 0x{:08X}", m.name,
                  flags, lr, ctx.r3.u32, __builtin_bswap32(h));
      return;
    }
    // Nom demandé par dash.xex et non recompilé : journalisé (borné) avant de laisser le stub du runtime répondre.
    static std::atomic<int> unserved{0};
    if (unserved.fetch_add(1) < 32)
      RTLOG_INFO("[nui] XdfLoadXexFromCache : nom non servi \"{}\" (flags 0x{:X}, lr=0x{:08X})", req, ctx.r4.u32, lr);
    // Module absent des données (dash.privacyui.xex) : échec net. Le bouchon laissait r3 = adresse du nom, lue comme un succès, puis
    // l'appelant (924268E4) cherchait CreateDashAppInstance dans dash.xex.
    if (const uint32_t out = ctx.r6.u32) std::memset(base + out, 0, 4);
    ctx.r3.u64 = 0xC000000F;  // X_STATUS_NO_SUCH_FILE
    return;
  }
  fn(ctx, base);
}
