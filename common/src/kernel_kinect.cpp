// xenondash common - HLE noyau du capteur Kinect pour XAM recompilé (13604).
//
// XAM (thread de gestion du capteur, sub_819DAAE8) parle au capteur par six imports noyau : UsbdGetNatalHub /
// UsbdGetNatalHardwareVersion / UsbdNatalHubRegisterNotificationCallback (concentrateur), PsCamDeviceRequest (caméra, firmware),
// DetroitDeviceRequest (moteur, LED, accéléromètre, numéro de série) et McaDeviceRequest (réseau de micros). L'interface est
// décrite dans work/notes/kinect_pscam.md (rétro-ingénierie) et work/notes/kernel_kinect.md (ce HLE). Ici :
//   - le matériel réel (kinect/kinect_host, libusb) sert l'état du moteur, l'accéléromètre, l'inclinaison, la LED et le numéro
//     de série ; rien d'autre ne lui est relayé : JAMAIS d'écriture de flash ni de firmware (PsCam code 19 opcodes 13/14/15/17,
//     mises à jour Detroit/Mca) : la flash est simulée en mémoire (vide), les versions du paquet NATALDEVICEPACKAGE (fichiers
//     synthétiques fwversions.txt et audios.bin, versions 0) sont toujours inférieures ou égales à celles de l'appareil ;
//   - les rappels d'arrivée (statut 0) sont appelés depuis un fil invité juste après leur enregistrement quand le capteur est
//     présent, le retrait (0xC000009D) au débranchement, avec 2 s d'hystérésis (le moteur fait ré-énumérer le capteur) ;
//   - toutes les requêtes sont servies en SYNCHRONE (retour 0) : XAM n'attend que si r3 == 0x103.
// DASH_KINECT=0 : capteur absent (concentrateur nul, comme sans HLE). DASH_KINECT_TRACE=1 : chaque requête est journalisée.
// DASH_KINECT_RECORD=<dossier> : écrit les N premières images (DASH_KINECT_RECORD_N, 90 par défaut) profondeur et couleur telles que
// remises à dashnui (depth_NNNN.bin : 0x96000 octets, mots 16 bits grand-boutistes ; color_NNNN.bin : 0x4B000 octets Bayer ; meta.txt :
// version de la caméra, numéro de série, numéros d'image). DASH_KINECT_REPLAY=<dossier> : rejoue ces images en boucle à 30 i/s à la place
// du matériel (capteur « présent » simulé : mêmes réponses PsCam/Detroit/Mca, sans libusb ; moteur et accéléromètre à zéro).
// Sans libusb à la compilation (DASH_HAVE_LIBUSB non défini) ou sans accès au matériel : « capteur absent ».

#include <runtime/exit_hooks.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <ctime>
#include <system_error>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/uio.h>
#include <unistd.h>

#include <cmath>

#include <fmt/format.h>

#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/filesystem/devices/stfs_container_device.h>
#include <runtime/filesystem/entry.h>
#include <runtime/filesystem/file.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/runtime.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>

#include "kernel_runtime_fn.h"
#include "dash_title_swap.h"
#include "dash_xam_runtime.h"
#ifdef DASH_HAVE_LIBUSB
#include "kinect/kinect_host.h"
#endif

namespace fs = std::filesystem;
namespace dash::kinect_hle {
uint32_t RenderDriverTic();
}

namespace {

constexpr uint32_t kStatusNotConnected = 0xC000009Du;  // STATUS_DEVICE_NOT_CONNECTED : retrait / absent
void MicDeviceGone();  // retrait du 02ad hors chargement : flux de micro arrêté, requêtes annulées
constexpr uint32_t kStatusNotFound = 0xC0000225u;      // STATUS_NOT_FOUND
constexpr int kMaxTiltDegrees = 27;                    // borne d'inclinaison relayée au moteur (le matériel va à +-27)
constexpr int kRemovalDebounceMs = 2000;               // un moteur qui bouge fait ré-énumérer le capteur : retrait différé

// ---- accès à la mémoire invitée (grand-boutiste) --------------------------------------------------------------------------
uint32_t R32(const uint8_t* b, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, b + a, 4);
  return __builtin_bswap32(v);
}
uint16_t R16(const uint8_t* b, uint32_t a) {
  uint16_t v;
  std::memcpy(&v, b + a, 2);
  return __builtin_bswap16(v);
}
void W32(uint8_t* b, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(b + a, &v, 4);
}
void W16(uint8_t* b, uint32_t a, uint16_t v) {
  v = __builtin_bswap16(v);
  std::memcpy(b + a, &v, 2);
}

bool SafeR32(const uint8_t* base, uint32_t a, uint32_t* v) {  // lecture qui ne plante pas sur une adresse invitée non mappée
  uint32_t raw = 0;
  iovec lo{&raw, 4};
  iovec re{const_cast<uint8_t*>(base) + a, 4};
  if (process_vm_readv(getpid(), &lo, 1, &re, 1, 0) != 4) return false;
  *v = __builtin_bswap32(raw);
  return true;
}

bool EnvOff(const char* name) {
  const char* e = std::getenv(name);
  return e && (std::string_view(e) == "0" || std::string_view(e) == "off" || std::string_view(e) == "false");
}
// DASH_KINECT_TILT=0 : les demandes d'inclinaison de XAM / dashnui sont journalisées mais jamais relayées au moteur.
// DASH_KINECT_TILT=sim : idem, et l'inclinaison demandée est SIMULÉE dans l'accéléromètre servi (le moteur réel ne bouge pas).
bool TiltSim() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_KINECT_TILT");
    return e && std::string_view(e) == "sim";
  }();
  return on;
}
bool TiltRelay() {
  static const bool on = !EnvOff("DASH_KINECT_TILT") && !TiltSim();
  return on;
}
bool Trace() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_KINECT_TRACE");
    return e && *e && std::string_view(e) != "0";
  }();
  return on;
}

std::string Hex(const uint8_t* base, uint32_t addr, uint32_t n) {
  std::string s;
  for (uint32_t i = 0; i < n; ++i) s += fmt::format("{:02X}{}", base[addr + i], (i & 3) == 3 ? " " : "");
  return s;
}

// ---- état global du capteur --------------------------------------------------------------------------------------------------
enum Dev { kHub = 0, kDetroit, kMca, kPsCam, kDevCount };
const char* const kDevName[kDevCount] = {"concentrateur", "Detroit (moteur)", "Mca (micros)", "PsCam (caméra)"};

struct Cb {
  std::atomic<uint32_t> addr{0};  // rappel d'état invité (0 : pas enregistré)
  bool reported = false;          // dernier état annoncé à XAM (seulement le fil d'arrivée)
  std::chrono::steady_clock::time_point absent_since{};
  bool absent_timer = false;
  std::atomic<int64_t> registered_ms{0};  // instant de l'enregistrement (ms, horloge monotone) : l'arrivée n'est annoncée qu'après ArrivalDelayMs()
};
// Délai minimal entre l'enregistrement d'un rappel et l'annonce de l'arrivée. Avec le matériel, l'énumération USB prend ~100 ms et XAM a
// déjà atteint l'attente de l'arrivée ; en rejeu (aucune énumération) l'annonce partait dans la milliseconde, avant que le fil de
// démarrage de XAM ait fini d'initialiser (mesuré le 2026-11-29 : 3 essais sur 3, l'objet système restait à l'étape 1, le HUD de XAM
// ne se chargeait jamais et l'écran restait noir).
// DASH_KINECT_ARRIVAL_DELAY_MS (diagnostic) : délai plus long, comme un capteur lent à s'énumérer (USB, micrologiciel) ; sert à
// vérifier qu'un titre lancé avant que XAM ait un capteur prêt démarre quand même sa NUI (mode titre, dash_xam_redirect.cpp).
int64_t ArrivalDelayMs() {
  static const int64_t ms = [] {
    const char* e = std::getenv("DASH_KINECT_ARRIVAL_DELAY_MS");
    return e && *e ? std::max<int64_t>(150, std::atoll(e)) : int64_t(150);
  }();
  return ms;
}
int64_t NowMs() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Sensor {
#ifdef DASH_HAVE_LIBUSB
  dash::kinect::Host* host = nullptr;  // jamais détruit (libusb se referme avec le processus)
#endif
  bool started = false;
  bool replay = false;              // DASH_KINECT_REPLAY : capteur simulé par des images enregistrées
  std::atomic<bool> usable{false};  // matériel présent et utilisable au démarrage
  Cb cb[kDevCount];
  std::mutex mu;
  std::condition_variable cv;
  bool thread_started = false;
  uint32_t hub_handle = 0;  // pointeur invité opaque rendu par UsbdGetNatalHub

  // Mémorisation des commandes simulées.
  std::mutex state_mu;
  uint32_t depth_cal[12] = {0x3F800000u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};  // calibration de profondeur (code 40), mots BE
  uint32_t cam_settings[23] = {};  // réglages caméra de dashnui (codes 35/36) : structure de 92 o, mots BE tels qu'écrits
  uint32_t mca_counter = 1;                                                 // compteur de chargements audio (code Mca 23)
  std::atomic<bool> audio_loading{false};  // firmware audio lancé (Mca 9), ré-énumération en cours : retrait masqué à XAM
  int fw_state = 0;                        // chargement en cours (sous state_mu) : 0 rien, 1 chargeur, 2 firmware déjà actif, 3 échec, 4 sans matériel
  uint32_t fw_pages = 0, fw_bytes = 0;
  uint32_t led_mode = 0xFFFFFFFFu;
  int last_tilt = 1000;
  std::atomic<bool> cam_running{false};  // dashnui a démarré la caméra (PsCam code 27) et ne l'a pas arrêtée (code 2) : état 2
  std::atomic<int> sim_tilt{0};  // DASH_KINECT_TILT=sim : inclinaison simulée (degrés), reflétée par l'accéléromètre
  std::chrono::steady_clock::time_point motor_read_at{};
#ifdef DASH_HAVE_LIBUSB
  dash::kinect::MotorState motor_cache;
#endif
};

Sensor& S() {
  static Sensor* s = new Sensor;
  return *s;
}

// ---- paquet synthétique NATALDEVICEPACKAGE -----------------------------------------------------------------------------------
// XAM lit « NATALDEVICEPACKAGE:\fwversions.txt » (versions du firmware embarqué dans la mise à jour de la console) et
// « NATALDEVICEPACKAGE:\audios.bin » (firmware du réseau de micros). Sans paquet réel : versions 00.00.0000.00 (jamais plus
// récentes que le matériel : aucune mise à jour) et un audios.bin à charge utile vide (en-tête de 48 octets, magic 0xCA77F00D,
// taille 0) : XAM n'envoie alors aucun octet de firmware (Mca code 8) et finit par Mca code 9. Aucun contenu Microsoft.
fs::path PackageDir() {
  if (const char* e = std::getenv("DASH_XAM_STATE"); e && *e) return fs::path(e) / "natal";
  if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return fs::path(x) / "xenondash" / "xam" / "natal";
  const char* home = std::getenv("HOME");
  return fs::path(home ? home : ".") / ".local" / "share" / "xenondash" / "xam" / "natal";
}

// Firmware du réseau de micros de l'utilisateur : membre audios.bin du paquet STFS FFFE07DF00000001 (NATALDEVICEPACKAGE de la
// console), lu à l'exécution dans ses données (jamais dans le dépôt). En-tête 48 o LE : magic 0xCA77F00D, versions, base (+0x0C),
// taille (+0x10, = taille du fichier), entrée (+0x14). DASH_KINECT_MIC=0 : paquet synthétique (aucun octet envoyé à la puce).
bool ReadUserAudioFirmware(std::vector<uint8_t>* out, fs::path* from) {
  if (const char* e = std::getenv("DASH_KINECT_MIC"); e && std::string(e) == "0") return false;
  const fs::path root = dash::xamrt::DataRoot();
  const fs::path rel = fs::path("Content") / "0000000000000000" / "FFFE07DF" / "00008000" / "FFFE07DF00000001";
  for (const fs::path& pkg : {root / "SystemExtPartition" / rel, root / rel}) {
    std::error_code ec;
    if (!fs::is_regular_file(pkg, ec)) continue;
    runtime::filesystem::StfsContainerDevice dev("", pkg);
    if (!dev.Initialize()) continue;
    runtime::filesystem::Entry* e = dev.ResolvePath("audios.bin");
    if (!e || e->size() < 48 || e->size() > (4u << 20)) continue;
    runtime::filesystem::File* f = nullptr;
    if (e->Open(runtime::filesystem::FileAccess::kFileReadData, &f) != 0 || !f) continue;
    out->assign(e->size(), 0);
    size_t got = 0;
    f->ReadSync(std::span<uint8_t>(out->data(), out->size()), 0, &got);
    f->Destroy();
    auto le = [&](size_t o) { return uint32_t((*out)[o]) | uint32_t((*out)[o + 1]) << 8 | uint32_t((*out)[o + 2]) << 16 | uint32_t((*out)[o + 3]) << 24; };
    if (got != out->size() || le(0) != 0xCA77F00Du || le(0x10) != out->size()) {
      RTLOG_WARN("[kinect] {} : audios.bin illisible ou incohérent (lu {}, taille annoncée {})", pkg.string(), got,
                  got >= 48 ? le(0x10) : 0);
      continue;
    }
    *from = pkg;
    return true;
  }
  return false;
}

void MountPackage() {
  static std::once_flag once;
  std::call_once(once, [] {
    const fs::path dir = PackageDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string versions =
        "cambridge=00.00.0000.00\r\naltair=00.00.0000.00\r\ndetroit=00.00.0000.00\r\npmc=00.00.0000.00\r\n";
    uint8_t audios[48] = {0x0D, 0xF0, 0x77, 0xCA};  // magic en petit-boutiste ; décalage, taille et suite = 0
    std::vector<uint8_t> fw;
    fs::path fw_from;
    const bool real_fw = ReadUserAudioFirmware(&fw, &fw_from);
    {
      std::ofstream f(dir / "fwversions.txt", std::ios::binary | std::ios::trunc);
      f.write(versions.data(), static_cast<std::streamsize>(versions.size()));
      std::ofstream a(dir / "audios.bin", std::ios::binary | std::ios::trunc);
      if (real_fw) a.write(reinterpret_cast<const char*>(fw.data()), static_cast<std::streamsize>(fw.size()));
      else a.write(reinterpret_cast<const char*>(audios), sizeof(audios));
      if (!f || !a) {
        RTLOG_WARN("[kinect] paquet synthétique : écriture impossible dans {}", dir.string());
        return;
      }
    }
    auto* vfs = RT_KERNEL_FS();
    const std::string device = "\\Device\\NatalDevicePackage";
    auto dev = std::make_unique<runtime::filesystem::HostPathDevice>(device, dir, true);
    if (!dev->Initialize() || !vfs->RegisterDevice(std::move(dev))) {
      RTLOG_WARN("[kinect] paquet synthétique : montage de {} impossible", dir.string());
      return;
    }
    vfs->RegisterSymbolicLink("NATALDEVICEPACKAGE:", device);
    if (real_fw)
      RTLOG_INFO("[kinect] paquet NATALDEVICEPACKAGE: monté depuis {} (versions 0 ; audios.bin de {} : {} o, version {}.{}.{}.{})",
                  dir.string(), fw_from.string(), fw.size(), fw[6] | fw[7] << 8, fw[4] | fw[5] << 8, fw[8] | fw[9] << 8,
                  fw[10] | fw[11] << 8);
    else
      RTLOG_INFO("[kinect] paquet NATALDEVICEPACKAGE: synthétique (versions 0, audios.bin vide) monté depuis {}", dir.string());
  });
}

// ---- matériel ------------------------------------------------------------------------------------------------------------
#ifdef DASH_HAVE_LIBUSB
using dash::kinect::Device;

bool DesiredPresent(Dev d) {
  Sensor& s = S();
  if (s.replay) return true;
  if (!s.host || !s.usable.load()) return false;
  switch (d) {
    case kHub:
    case kDetroit: return s.host->Info(Device::Motor).open;
    case kMca: return s.audio_loading.load() || s.host->Info(Device::Audio).present;
    case kPsCam: return s.host->Info(Device::Camera).present;
    default: return false;
  }
}
#else
bool DesiredPresent(Dev) { return S().replay; }
#endif

// ---- enregistrement et rejeu des images (DASH_KINECT_RECORD / DASH_KINECT_REPLAY) ------------------------------------------------
// Les images sont enregistrées telles que remises à dashnui (profondeur : 0x96000 octets, mots 16 bits grand-boutistes ; couleur :
// 0x4B000 octets Bayer) : le rejeu les recopie telles quelles dans les tampons des requêtes PsCam code 5. Fichiers non versionnés
// (images du capteur d'un utilisateur) : dossier hors dépôt.
struct Replay {
  std::string dir;                              // dossier de rejeu : les images sont lues à la demande (810 Mo pour rec3 : les précharger
                                                // retardait de 3,7 s le fil de démarrage de XAM, qui n'atteignait plus son étape 5)
  uint32_t count[2] = {0, 0};                   // nombre d'images par flux (0 profondeur, 1 couleur)
  uint32_t first_index[2] = {0, 0};             // numéro d'image de la première image enregistrée
  uint32_t loop_from = 0;                       // image où reprend la boucle (meta.txt `boucle=N` : les N premières ne passent qu'une fois)
  uint16_t bcd = 0x010B;                        // version de la caméra (code PsCam 34)
  std::string serial;                           // chiffres du numéro de série
  int16_t accel[3] = {0, 819, 0};               // accéléromètre servi en rejeu (capteur à plat par défaut)
  double angle = 0;                             // angle du moteur (degrés) lu à l'enregistrement
  std::string record_dir;                       // enregistrement en cours (vide : aucun)
  uint32_t record_n = 90;
  uint32_t record_mic_frames = 0;               // trames de micro à enregistrer (DASH_KINECT_RECORD_MIC_S, défaut : durée des images)
  uint32_t mic_recorded = 0;                    // sous mu
  std::atomic<uint32_t> recorded[2]{0, 0};
  std::mutex mu;
  bool meta_written = false;
};
Replay& RP() {
  static Replay* r = new Replay;
  return *r;
}

bool ReadWholeFile(const fs::path& p, std::vector<uint8_t>* out) {
  std::ifstream f(p, std::ios::binary);
  if (!f) return false;
  f.seekg(0, std::ios::end);
  const auto n = f.tellg();
  if (n < 0) return false;
  f.seekg(0);
  out->resize(static_cast<size_t>(n));
  return static_cast<bool>(f.read(reinterpret_cast<char*>(out->data()), n));
}

// Charge le dossier de rejeu ; faux (et message) s'il ne contient pas au moins une image de chaque flux.
bool LoadReplay(const std::string& dir) {
  Replay& rp = RP();
  const char* names[2] = {"depth", "color"};
  const size_t sizes[2] = {0x96000, 0x4B000};
  rp.dir = dir;
  for (int k = 0; k < 2; ++k) {
    for (uint32_t i = 0;; ++i) {
      std::error_code ec;
      const auto sz = fs::file_size(fs::path(dir) / fmt::format("{}_{:04}.bin", names[k], i), ec);
      if (ec) break;
      if (sz != sizes[k]) {
        RTLOG_WARN("[kinect] rejeu : {}_{:04}.bin a {} octets (attendu {}) : ignoré", names[k], i, sz, sizes[k]);
        break;
      }
      rp.count[k]++;
    }
  }
  std::ifstream meta(fs::path(dir) / "meta.txt");
  std::string line;
  while (std::getline(meta, line)) {
    unsigned v = 0;
    if (std::sscanf(line.c_str(), "bcd=%x", &v) == 1) rp.bcd = static_cast<uint16_t>(v);
    else if (line.rfind("serial=", 0) == 0) rp.serial = line.substr(7);
    else if (int ax, ay, az; std::sscanf(line.c_str(), "accel=%d,%d,%d", &ax, &ay, &az) == 3) {
      rp.accel[0] = static_cast<int16_t>(ax), rp.accel[1] = static_cast<int16_t>(ay), rp.accel[2] = static_cast<int16_t>(az);
    } else if (double a; std::sscanf(line.c_str(), "angle=%lf", &a) == 1) rp.angle = a;
    else if (std::sscanf(line.c_str(), "first_depth_index=%u", &v) == 1) rp.first_index[0] = v;
    else if (std::sscanf(line.c_str(), "first_color_index=%u", &v) == 1) rp.first_index[1] = v;
    else if (std::sscanf(line.c_str(), "boucle=%u", &v) == 1) rp.loop_from = v;
  }
  if (rp.count[0] == 0 || rp.count[1] == 0) {
    RTLOG_WARN("[kinect] rejeu : {} ne contient pas d'images (depth_NNNN.bin / color_NNNN.bin)", dir);
    return false;
  }
  RTLOG_INFO("[kinect] REJEU de {} : {} images de profondeur et {} de couleur en boucle (caméra bcd 0x{:04X}), sans matériel", dir,
              rp.count[0], rp.count[1], rp.bcd);
  return true;
}

// ---- calibration de profondeur (PsCam codes 11 et 24) ---------------------------------------------------------------------------
// Paramètres fixes du PS1080 (commande 0x04 « get fixed params », charge utile de 5 mots nuls : LECTURE SEULE) : 322 octets ; le
// premier mot (2 octets) est nul, puis la structure ; à l'octet 94 de la réponse, quatre flottants LE : distance émetteur-CMOS
// (7,5), distance CMOS IR-RGB (2,3), distance de référence (120), taille de pixel de référence (0,1042) (mesuré sur le capteur).
// Le tableau « décalage brut -> profondeur » que le pilote noyau fournit à dashnui (code 11, 2048 mots) est ici calculé par la
// formule d'OpenNI (ShiftToDepth) avec ces paramètres : m = (i/4 - K - 0,375) * taille_pixel ; z = 10 * (m * ZPD / (dcl - m) + ZPD)
// (K = 200, coefficient 4, échelle 10 : valeurs de la structure ; accord à 1 % avec 1/z = 3,3309 - 0,0030711 i, mesure de Burrus).
struct DepthCal {
  float dcl = 7.5f, rcmos = 2.3f, zpd = 120.0f, zpps = 0.1042f;
  int k = 200;
  bool from_device = false;
  uint16_t t[2048] = {};  // profondeur en mm (13 bits) pour chaque valeur brute 0..2047 ; 0 = invalide
  // Registration du PS1080 (opcode 0x16 id 0x40, réponse brute : 2 octets d'en-tête + 29 int32 LE) ; vide si non lue.
  std::vector<uint8_t> reg;
  // Calibration complète servie à dashnui (code 13 +4/+5, code 14) : seulement avec la registration réelle ;
  // DASH_KINECT_FULLCAL=0 force la simple (code 11), =1 force la complète même sans registration (champs nuls : diagnostic).
  bool full = false;
};
std::vector<uint8_t>& FixedParamsRaw() {
  static std::vector<uint8_t> raw;
  return raw;
}
const DepthCal& Cal() {
  static const DepthCal* cal = [] {
    auto* c = new DepthCal;
    std::vector<uint8_t> raw;
    if (S().replay) {
      ReadWholeFile(fs::path(std::getenv("DASH_KINECT_REPLAY")) / "fixed_params.bin", &raw);
    }
#ifdef DASH_HAVE_LIBUSB
    else if (S().host && S().host->Info(Device::Camera).open) {
      const uint8_t zero[10] = {};
      raw.resize(512);
      size_t n = raw.size();
      if (S().host->Command(0x04, zero, sizeof(zero), raw.data(), &n)) raw.resize(n);
      else raw.clear();
    }
#endif
#ifdef DASH_HAVE_LIBUSB
    if (S().host && !S().replay) {  // échantillon de l'accéléromètre pour meta.txt (rejeu complet)
      dash::kinect::MotorState m;
      if (S().host->GetMotorState(&m)) {
        RP().accel[0] = m.accel_x, RP().accel[1] = m.accel_y, RP().accel[2] = m.accel_z;
        RP().angle = m.angle_deg;
      }
    }
#endif
    if (raw.size() >= 94 + 16) {
      auto f = [&](size_t o) {
        float v;
        std::memcpy(&v, raw.data() + o, 4);  // LE hôte
        return v;
      };
      const float a = f(94), b = f(98), z = f(102), p = f(106);
      if (a > 0 && z > 0 && p > 0 && a < 100 && z < 1000) {
        c->dcl = a, c->rcmos = b, c->zpd = z, c->zpps = p;
        c->from_device = true;
      }
      FixedParamsRaw() = raw;
    }
    if (S().replay) {
      ReadWholeFile(fs::path(std::getenv("DASH_KINECT_REPLAY")) / "reginfo.bin", &c->reg);
    }
#ifdef DASH_HAVE_LIBUSB
    else if (S().host && S().host->Info(Device::Camera).open && !S().host->FetchRegInfoRaw(&c->reg)) {
      RTLOG_WARN("[kinect] registration (opcode 0x16 id 0x40) illisible : {}", S().host->LastError());
      c->reg.clear();
    }
#endif
    if (c->reg.size() < 118) c->reg.clear();
    c->full = !c->reg.empty();
    if (const char* e = std::getenv("DASH_KINECT_FULLCAL"); e && *e) c->full = std::string_view(e) != "0";
    RTLOG_INFO("[kinect] calibration servie à dashnui : {} (registration {})", c->full ? "complète (code 14)" : "simple (code 11)",
                c->reg.empty() ? "absente" : "du capteur");
    for (int i = 0; i < 2048; ++i) {
      const double m = (i / 4.0 - c->k - 0.375) * c->zpps;
      const double d = c->dcl - m;
      double z = 0;
      if (d > 0.0) z = 10.0 * (m * c->zpd / d + c->zpd);
      c->t[i] = (i >= 2047 || z < 100.0 || z >= 8192.0) ? 0 : static_cast<uint16_t>(std::lround(z));
    }
    RTLOG_INFO("[kinect] calibration de profondeur ({}) : émetteur-CMOS {:.3f}, référence {:.1f}, pixel {:.4f}, K {} ; t[600]={} t[800]={} t[1000]={} mm",
                c->from_device ? "paramètres fixes du capteur" : "valeurs par défaut", c->dcl, c->zpd, c->zpps, c->k, c->t[600], c->t[800], c->t[1000]);
    return c;
  }();
  return *cal;
}
// Conversion de profondeur remise à dashnui (DASH_KINECT_DEPTH) : mm (défaut, hypothèse) ; raw = brut 11 bits ; essais : raw4 = brut << 2
// (disparité 13 bits ?), mm8 = mm << 3 (convention NUI, indice joueur dans les 3 bits bas).
enum class DepthMode { kMm, kRaw, kRaw4, kMm8 };
DepthMode GetDepthMode() {
  static const DepthMode m = [] {
    const char* e = std::getenv("DASH_KINECT_DEPTH");
    const std::string_view v = e ? e : "";
    return v == "raw" ? DepthMode::kRaw : v == "raw4" ? DepthMode::kRaw4 : v == "mm8" ? DepthMode::kMm8 : DepthMode::kMm;
  }();
  return m;
}
bool DepthInMm() { return GetDepthMode() != DepthMode::kRaw; }

// Démarre le pilote hôte (une fois) et décide si le capteur est présent. Appelé par les premiers imports Usbd/PsCam.
void InitSensor() {
  static std::once_flag once;
  std::call_once(once, [] {
    Sensor& s = S();
    s.started = true;
    if (EnvOff("DASH_KINECT")) {
      RTLOG_INFO("[kinect] DASH_KINECT=0 : capteur absent (concentrateur nul)");
      return;
    }
    if (const char* r = std::getenv("DASH_KINECT_REPLAY"); r && *r) {
      if (LoadReplay(r)) {
        s.replay = true;
        s.usable = true;
        return;
      }
      RTLOG_WARN("[kinect] DASH_KINECT_REPLAY inutilisable : capteur absent");
      return;
    }
    if (const char* r = std::getenv("DASH_KINECT_RECORD"); r && *r) {
      RP().record_dir = r;
      if (const char* n = std::getenv("DASH_KINECT_RECORD_N"); n && *n) RP().record_n = static_cast<uint32_t>(std::max(1, std::atoi(n)));
      {
        const char* m = std::getenv("DASH_KINECT_RECORD_MIC_S");
        const double secs = m && *m ? std::max(0.0, std::atof(m)) : RP().record_n / 30.0;
        RP().record_mic_frames = static_cast<uint32_t>(secs * 62.5);
      }
      std::error_code ec;
      fs::create_directories(RP().record_dir, ec);
      RTLOG_INFO("[kinect] ENREGISTREMENT des {} premières images dans {}", RP().record_n, RP().record_dir);
    }
#ifdef DASH_HAVE_LIBUSB
    s.host = new dash::kinect::Host;
    if (!s.host->Start()) {
      RTLOG_INFO("[kinect] libusb inutilisable ({}) : capteur absent", s.host->LastError());
      return;
    }
    s.host->SetHotplugCallback([](Device d, bool present) {
      const char* n = d == Device::Camera ? "caméra" : d == Device::Motor ? "moteur" : "audio";
      RTLOG_INFO("[kinect] USB : {} {}", n, present ? "branché" : "débranché");
      if (d == Device::Audio && !present) MicDeviceGone();
      S().cv.notify_all();
    });
    const auto motor = s.host->Info(Device::Motor);
    const auto cam = s.host->Info(Device::Camera);
    const auto aud = s.host->Info(Device::Audio);
    RTLOG_INFO("[kinect] énumération USB : moteur {}{}, caméra {}{} (bcd 0x{:04X}), audio {}{}",
                motor.present ? "présent" : "absent", motor.open ? " (ouvert)" : "", cam.present ? "présente" : "absente",
                cam.open ? " (ouverte)" : "", cam.bcd_device, aud.present ? "présent" : "absent", aud.open ? " (ouvert)" : "");
    if (motor.present && !motor.open) {
      RTLOG_WARN("[kinect] capteur détecté mais inutilisable : {}", motor.error.empty() ? "ouverture impossible" : motor.error);
    }
    if (motor.open) {
      s.usable = true;
      RTLOG_INFO("[kinect] capteur Kinect 1414 présent et utilisable (HLE noyau)");
    } else if (!motor.present) {
      RTLOG_INFO("[kinect] aucun capteur Kinect sur le bus USB : capteur absent");
    }
#else
    RTLOG_INFO("[kinect] compilé sans libusb : capteur absent");
#endif
  });
}

bool Present() {
  InitSensor();
  return S().usable.load();
}

// ---- appel des rappels d'état de XAM depuis un fil invité ---------------------------------------------------------------
void CallGuest(runtime::system::KernelState* ks, uint32_t cb, uint32_t r3, uint32_t r4, const char* what) {
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts || !cb) return;
  uint8_t* base = ks->memory()->virtual_membase();
  PPCFunc* fn = ks->function_dispatcher()->GetFunction(cb);
  if (!fn) {
    RTLOG_WARN("[kinect] rappel {} 0x{:08X} : fonction absente", what, cb);
    return;
  }
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  fn(ctx, base);
}

// Suivi de la machine d'état du capteur de XAM 13604 (sub_819DAAE8) : état global 0x81C2B2A4, drapeaux 0x81C2B2AC (bit 1 = prêt,
// ce que rend XamNuiIsDeviceReady). Seulement si le rappel du concentrateur est celui de XAM 13604 (0x819DBBE8).
void WatchXamState(runtime::system::KernelState* ks) {
  constexpr uint32_t kHubCallback13604 = 0x819DBBE8u, kStateAddr = 0x81C2B2A4u, kFlagsAddr = 0x81C2B2ACu;
  static uint32_t last_state = 0xFFFFFFFFu, last_flags = 0xFFFFFFFFu;
  if (S().cb[kHub].addr.load() != kHubCallback13604) return;
  uint8_t* base = ks->memory()->virtual_membase();
  const uint32_t st = R32(base, kStateAddr), fl = R32(base, kFlagsAddr);
  // État 1 (attente du démarrage système) : sub_819DAAE8 ne sort que si l'objet système (0x81BFAA24) n'a aucune application active
  // (+748 == 0) ou si la chaîne de mise à jour de XAM a passé sa 3e étape (XamUpdateChainPass3FromPass2, qui pose 0x81BFD1A0 = 1,
  // seul lecteur : cette machine d'état). Le Dashboard est lancé directement, sans cette chaîne : on pose le drapeau, comme à la
  // fin du démarrage d'une console sans mise à jour. Mesuré : sans cela l'état 1 dure indéfiniment (+748 == 1). L'étape de l'objet
  // système n'est pas exigée : mesurée tantôt à 5, tantôt figée à 1 (2026-11-29, capteur réel), et ce drapeau n'a pas d'autre lecteur.
  constexpr uint32_t kUpdateChainDoneFlag = 0x81BFD1A0u;
  if (st == 1 && R32(base, kUpdateChainDoneFlag) == 0) {
    static int ticks = 0;
    const uint32_t p = R32(base, 0x81BFAA24u);
    if (p && R32(base, p + 748) != 0 && ++ticks >= 10) {  // 1 s d'attente effective
      W32(base, kUpdateChainDoneFlag, 1);
      RTLOG_INFO("[kinect] XAM état 1 : démarrage système terminé sans chaîne de mise à jour (étape {}) : drapeau 0x{:08X} posé",
                  R32(base, p), kUpdateChainDoneFlag);
    }
  }
  if ((Trace() || st == 1) && st <= 1) {  // diagnostic (état 1 : toujours, au plus toutes les 5 s) : conditions de sortie de l'état 1 (démarrage système : objet 0x81BFAA24, étape == 5)
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last > std::chrono::seconds(5)) {
      last = now;
      const uint32_t p = R32(base, 0x81BFAA24u), g = R32(base, 0x81BFD1A0u);
      if (p)
        RTLOG_INFO("[kinect-trace] état {} : objet système 0x{:08X} étape={} +636={} +748={} ; global 0x81BFD1A0={} ; chargeur +632={} +640={} +728={} +892={} +900={}",
                    st, p, R32(base, p), R32(base, p + 636), R32(base, p + 748), g, R32(base, p + 632), R32(base, p + 640), R32(base, p + 728),
                    R32(base, p + 892), R32(base, p + 900));
    }
  }
  if (st != last_state || ((fl ^ last_flags) & 0x2u)) {
    RTLOG_INFO("[kinect] XAM : machine d'état du capteur {} -> {} ; XamNuiIsDeviceReady = {} (drapeaux 0x{:08X})",
                last_state == 0xFFFFFFFFu ? std::string("?") : fmt::format("{}", last_state), st, (fl >> 1) & 1, fl);
    if (st == 12)  // état final : mots d'état lus par XamNuiGetDeviceStatus (0x81C2B2C8 = résultat de sub_819DB630, 0x81C07544 = dernier statut)
      RTLOG_INFO("[kinect] XAM état 12 atteint : statut capteur 0x81C2B2C8 = 0x{:08X} (signé {}), 0x81C07544 = 0x{:08X}", R32(base, 0x81C2B2C8u),
                  static_cast<int32_t>(R32(base, 0x81C2B2C8u)), R32(base, 0x81C07544u));
    last_state = st;
    last_flags = fl;
  }
}

void ArrivalLoop(runtime::system::KernelState* ks) {
  Sensor& s = S();
  for (;;) {
    {
      std::unique_lock<std::mutex> l(s.mu);
      s.cv.wait_for(l, std::chrono::milliseconds(100));
    }
    WatchXamState(ks);
    const auto now = std::chrono::steady_clock::now();
    for (int d = 0; d < kDevCount; ++d) {
      Cb& c = s.cb[d];
      const uint32_t cb = c.addr.load();
      if (!cb) continue;
      const bool want = DesiredPresent(static_cast<Dev>(d));
      if (want) c.absent_timer = false;
      if (want && !c.reported && NowMs() - c.registered_ms.load() >= ArrivalDelayMs()) {
        c.reported = true;
        RTLOG_INFO("[kinect] {} : arrivée annoncée à XAM (rappel 0x{:08X}, statut 0)", kDevName[d], cb);
        CallGuest(ks, cb, 0, 0, kDevName[d]);
      } else if (!want && c.reported) {
        if (!c.absent_timer) {
          c.absent_timer = true;
          c.absent_since = now;
        } else if (now - c.absent_since >= std::chrono::milliseconds(kRemovalDebounceMs)) {
          c.reported = false;
          c.absent_timer = false;
          RTLOG_INFO("[kinect] {} : retrait annoncé à XAM (rappel 0x{:08X}, statut 0xC000009D)", kDevName[d], cb);
          CallGuest(ks, cb, kStatusNotConnected, 0, kDevName[d]);
        }
      }
    }
  }
}

void StartArrivalThread() {
  Sensor& s = S();
  std::lock_guard<std::mutex> l(s.mu);
  if (s.thread_started) return;
  s.thread_started = true;
  auto* ks = RT_KERNEL_STATE();
  static runtime::system::object_ref<runtime::system::XHostThread> host;  // vit jusqu'à la fin du processus
  host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks] {
    ArrivalLoop(ks);
    return 0;
  }));
  host->set_name("Kinect arrival");
  host->Create();
}

// Mémorise le rappel de l'appareil `d` ; l'arrivée est annoncée par le fil d'arrivée dès que le capteur est présent.
void RegisterCallback(Dev d, uint32_t cb) {
  Sensor& s = S();
  const bool present = Present();
  RTLOG_INFO("[kinect] {} : rappel d'état 0x{:08X} enregistré (capteur {})", kDevName[d], cb, present ? "présent" : "absent");
  Cb& c = s.cb[d];
  c.registered_ms.store(NowMs());
  c.addr.store(cb);
  c.reported = false;  // un nouvel enregistrement redemande l'état courant
  if (present) {
    MountPackage();
    StartArrivalThread();
    s.cv.notify_all();
  }
}

// ---- flux d'images de la caméra (PsCam code 5), servis à dashnui -----------------------------------------------------------
// dashnui (sub_9E6ACB48) soumet des requêtes asynchrones : bloc PsCam {+0 code 5, +16 contexte, +20 rappel, +24 flux (4 = profondeur,
// 2 = couleur), +28 tampon physique, +32 longueur, +40 pointeur vers le mot « numéro d'image »} et attend 0x103 (en cours). À
// l'arrivée d'une image du capteur (kinect_host), la requête la plus ancienne du flux est remplie, le numéro d'image écrit, puis
// le rappel invité rappel(bloc, statut, octets) est appelé depuis un fil invité (modèle de l'arrivée de XAM, ArrivalLoop).
// Formats (mesurés dans sub_9E6B0370 / sub_9E6B0718 de dashnui) : profondeur 640x480 = 0x96000 octets (mots 16 bits ; 0x67200 =
// 11 bits empaqueté, drapeau 0x80, que dashnui fait dépaqueter par le code 30), couleur 640x480 Bayer 8 bits = 0x4B000 octets.
// Hypothèse : mots de profondeur = valeur brute de 11 bits (0..2047, 2047 = invalide), en grand-boutiste.
struct StreamReq {
  uint32_t block = 0, cb = 0, buf = 0, len = 0, seq = 0;
  uint32_t gen = 0;  // Streams::gen à la soumission
};
struct StreamDone {
  uint32_t block = 0, cb = 0, status = 0, nbytes = 0;
  int kind = -1;  // 0 profondeur, 1 couleur, -1 annulation
  std::chrono::steady_clock::time_point arrival{};  // image complète reçue sur l'hôte (achèvements d'image seulement)
};
struct Streams {
  std::mutex mu;
  std::condition_variable cv;
  std::deque<StreamReq> pend[2];  // 0 = profondeur, 1 = couleur
  std::deque<StreamDone> done;
  bool thread_started = false;
  bool guest_started = false;     // fil invité « Kinect stream » créé
  bool callbacks_set = false;
  bool want[2] = {false, false};
  bool stop_req = false;
  uint32_t gen = 0;  // +1 à chaque bascule de titre : une image en cours de copie pour le titre parti n'est pas achevée
  std::atomic<uint32_t> delivered[2]{0, 0}, dropped[2]{0, 0};
};
Streams& ST() {
  static Streams* s = new Streams;
  return *s;
}
constexpr uint32_t kDepthBytes = 0x96000u, kVideoBytes = 0x4B000u, kStatusCancelled = 0xC0000120u;

// Latence de la chaîne, toujours journalisée : de l'arrivée de l'image de profondeur complète sur l'hôte à sa remise au rappel, puis à la
// publication du squelette qui la porte. dashnui recopie notre horodatage dans liTimeStamp (+0, 64 bits) de sa trame publiée
// 9E7F5FB0 + n·0xAE0 : lecture seule, un horodatage inconnu est ignoré (NUI liée à un jeu : autre mémoire, rien n'est compté).
constexpr uint32_t kNuiFrame = 0x9E7F5FB0u, kNuiFrameStride = 0xAE0u, kNuiFrames = 3;
struct Span {
  uint32_t n = 0;
  double sum = 0, max = 0;
  void Add(std::chrono::steady_clock::duration d) {
    const double ms = std::chrono::duration<double, std::milli>(d).count();
    ++n;
    sum += ms;
    max = std::max(max, ms);
  }
  double Mean() const { return n ? sum / n : 0; }
};
struct Latency {
  std::mutex mu;  // arrivals, last, gap (fil libusb ou de rejeu) ; le reste : fil « Kinect stream » seul
  std::pair<uint32_t, std::chrono::steady_clock::time_point> arrivals[64]{};  // horodatage servi (ms) -> arrivée
  uint32_t next = 0;
  std::chrono::steady_clock::time_point last{};
  Span gap, handed, skeleton;
  uint32_t seen[kNuiFrames] = {}, counted = 0;
  uint32_t unasked = 0, usb_bad = 0, usb_lost = 0, usb_errors = 0;  // compteurs cumulés à la ligne précédente
};
Latency& LT() {
  static Latency* l = new Latency;
  return *l;
}

void NoteDepthArrival(uint32_t ms, std::chrono::steady_clock::time_point at) {
  Latency& lt = LT();
  std::lock_guard<std::mutex> l(lt.mu);
  if (lt.last.time_since_epoch().count() && at - lt.last < std::chrono::seconds(1)) lt.gap.Add(at - lt.last);  // au-delà : flux arrêté
  lt.last = at;
  lt.arrivals[lt.next++ % std::size(lt.arrivals)] = {ms, at};
}

void WatchSkeletonAge(const uint8_t* mem) {
  Latency& lt = LT();
  for (uint32_t n = 0; n < kNuiFrames; ++n) {
    uint32_t hi = 0, ms = 0;
    const uint32_t a = kNuiFrame + n * kNuiFrameStride;
    if (!SafeR32(mem, a, &hi) || hi || !SafeR32(mem, a + 4, &ms) || !ms || ms == lt.seen[n]) continue;
    lt.seen[n] = ms;
    if (ms == lt.counted) continue;
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> l(lt.mu);
    for (const auto& [served, at] : lt.arrivals)
      if (served == ms) {
        lt.skeleton.Add(now - at);
        lt.counted = ms;
        break;
      }
  }
}

// Niveau de la dernière image couleur brute (Bayer, 1 octet sur 61) : moyenne 0-255 et part saturée. Avec les réglages relus du
// capteur, dit d'un journal si une plainte « image noire / blanche / Tuner » vient de la scène, du capteur ou de l'affichage.
std::atomic<int> g_color_mean{-1}, g_color_sat_permille{0};
std::string ColorLevelText();

// Ligne toutes les 10 s tant que des images de profondeur sont remises.
void LogLatency(double secs) {
  Latency& lt = LT();
  Span gap;
  {
    std::lock_guard<std::mutex> l(lt.mu);
    gap = std::exchange(lt.gap, {});
  }
  const Span handed = std::exchange(lt.handed, {}), skeleton = std::exchange(lt.skeleton, {});
  const auto delta = [](uint32_t now, uint32_t& before) {  // compteur remis à zéro au redémarrage du flux
    const uint32_t d = now >= before ? now - before : now;
    before = now;
    return d;
  };
  const uint32_t unasked = delta(ST().dropped[0].load(), lt.unasked);
  uint32_t bad = 0, lost = 0, errors = 0;
#ifdef DASH_HAVE_LIBUSB
  if (S().host && !S().replay) {
    const auto d = S().host->DepthStats();
    bad = delta(d.dropped, lt.usb_bad);
    lost = delta(d.lost_packets, lt.usb_lost);
    errors = delta(d.iso_errors, lt.usb_errors);
  }
#endif
  if (!handed.n && !bad && !unasked) return;
  const std::string skel = skeleton.n ? fmt::format("squelettes publiés {:.1f}/s, âge de leur image {:.0f} ms en moyenne (max {:.0f})",
                                                    skeleton.n / secs, skeleton.Mean(), skeleton.max)
                                      : std::string("squelette non observé (NUI liée à un jeu, ou moteur arrêté)");
  RTLOG_INFO("[kinect] latence : profondeur {:.1f} images/s (écart moyen {:.0f} ms, max {:.0f} ; USB : {} incomplètes, {} paquets perdus, {} en "
              "erreur ; {} sans requête), remise au rappel {:.1f} ms en moyenne (max {:.0f}) ; {}",
              handed.n / secs, gap.Mean(), gap.max, bad, lost, errors, unasked, handed.Mean(), handed.max, skel);
  if (const std::string color = ColorLevelText(); !color.empty()) RTLOG_INFO("[kinect] {}", color);
}

// Tenu pendant tout appel d'un rappel invité enregistré par un titre (fils hôtes « Kinect stream » et « XAudio MEC », que la
// bascule n'arrête pas) : ReleaseTitleRegistrations attend ainsi la fin de l'appel en cours avant que le module soit déchargé.
std::timed_mutex g_dispatch;

void CallGuest3(runtime::system::KernelState* ks, uint32_t cb, uint32_t r3, uint32_t r4, uint32_t r5) {
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts || !cb) return;
  uint8_t* base = ks->memory()->virtual_membase();
  PPCFunc* fn = ks->function_dispatcher()->GetFunction(cb);
  if (!fn) {
    RTLOG_WARN("[kinect] rappel de flux 0x{:08X} : fonction absente", cb);
    return;
  }
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x100;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  fn(ctx, base);
}

std::string SerialNumber12();

// Prend la requête d'image la plus ancienne du flux ; faux si aucune n'est en attente.
bool TakeRequest(int kind, StreamReq* r) {
  Streams& st = ST();
  std::lock_guard<std::mutex> l(st.mu);
  if (st.pend[kind].empty()) {
    st.dropped[kind]++;  // aucune requête en attente : l'image est perdue (comme un tampon DMA absent)
    return false;
  }
  *r = st.pend[kind].front();
  st.pend[kind].pop_front();
  return true;
}

// Enregistrement d'une image remise à dashnui (DASH_KINECT_RECORD) : depth_NNNN.bin / color_NNNN.bin, meta.txt.
void RecordFrame(int kind, const uint8_t* data, uint32_t nbytes, uint32_t index) {
  Replay& rp = RP();
  if (rp.record_dir.empty()) return;
  const uint32_t n = rp.recorded[kind].load();
  if (n >= rp.record_n) return;
  std::lock_guard<std::mutex> l(rp.mu);
  const char* name = kind == 0 ? "depth" : "color";
  {
    std::ofstream f(fs::path(rp.record_dir) / fmt::format("{}_{:04}.bin", name, n), std::ios::binary | std::ios::trunc);
    f.write(reinterpret_cast<const char*>(data), nbytes);
  }
  if (n == 0 || !rp.meta_written) {
    std::ofstream m(fs::path(rp.record_dir) / "meta.txt", std::ios::app);
    if (!rp.meta_written) {
      rp.meta_written = true;
      uint16_t bcd = 0x010B;
#ifdef DASH_HAVE_LIBUSB
      if (S().host) bcd = S().host->Info(Device::Camera).bcd_device;
#endif
      m << fmt::format("bcd={:04X}\nserial={}\naccel={},{},{}\nangle={:.1f}\n", bcd, SerialNumber12(), rp.accel[0], rp.accel[1], rp.accel[2], rp.angle);
      if (!FixedParamsRaw().empty()) {
        std::ofstream fp(fs::path(rp.record_dir) / "fixed_params.bin", std::ios::binary | std::ios::trunc);
        fp.write(reinterpret_cast<const char*>(FixedParamsRaw().data()), static_cast<std::streamsize>(FixedParamsRaw().size()));
      }
      if (!Cal().reg.empty()) {
        std::ofstream fr(fs::path(rp.record_dir) / "reginfo.bin", std::ios::binary | std::ios::trunc);
        fr.write(reinterpret_cast<const char*>(Cal().reg.data()), static_cast<std::streamsize>(Cal().reg.size()));
      }
    }
    m << fmt::format("first_{}_index={}\n", name, index);
  }
  const uint32_t done = rp.recorded[kind].fetch_add(1) + 1;
  if (done == rp.record_n) RTLOG_INFO("[kinect] enregistrement : {} images {} écrites dans {}", done, name, rp.record_dir);
}

// Vrai si [a, a+n) est entièrement validé (committé et inscriptible) dans la table de tas invitée. On interroge la table invitée, PAS la
// protection hôte : les pages surveillées en écriture par le GPU sont en lecture seule côté hôte et la faute est traitée par le runtime
// (invalidation du cache de textures), comme pour une écriture du processeur.
bool GuestRangeWritable(uint32_t a, uint32_t n) {
  auto* mem = RT_KERNEL_STATE()->memory();
  const uint64_t end = static_cast<uint64_t>(a) + n;
  while (a < end) {
    auto* heap = mem->LookupHeap(a);
    runtime::memory::HeapAllocationInfo hi{};
    if (!heap || !heap->QueryRegionInfo(a, &hi) || !(hi.state & runtime::memory::kMemoryAllocationCommit) ||
        !(hi.protect & runtime::memory::kMemoryProtectWrite) || hi.region_size == 0)
      return false;
    a = hi.base_address + hi.region_size;
  }
  return true;
}

// Remplit le tampon de la requête avec l'image `src` (déjà au format invité), écrit le numéro d'image et poste l'achèvement.
void CompleteRequest(int kind, const StreamReq& r, const uint8_t* src, uint32_t src_bytes, uint32_t index) {
  const auto arrival = std::chrono::steady_clock::now();
  Streams& st = ST();
  const uint32_t need = kind == 0 ? kDepthBytes : kVideoBytes;
  uint8_t* base = RT_KERNEL_STATE()->memory()->virtual_membase();
  uint32_t status = 0, nbytes = 0;
  if (src_bytes >= need && r.len >= need && !GuestRangeWritable(r.buf, need)) {
    // Tampon libéré / non committé pendant que la requête était en attente (dashnui se réinitialise) : sur la console le DMA écrit dans
    // la RAM sans effet ; ici on annule la requête au lieu d'écrire hors d'un tampon valide.
    static std::atomic<uint32_t> n_bad{0};
    if (n_bad.fetch_add(1) < 5) RTLOG_WARN("[kinect] flux {} : tampon invité 0x{:08X} (+0x{:X}) non committé, requête 0x{:08X} annulée", kind, r.buf, need, r.block);
    status = kStatusCancelled;
  } else if (src_bytes >= need && r.len >= need) {
    if (kind == 0 && DepthInMm()) {  // valeurs brutes de 11 bits -> profondeur en mm (même table que le code 11) ; l'enregistrement garde le brut
      const DepthCal& c = Cal();
      for (uint32_t i = 0; i < need; i += 2) {
        const uint16_t raw = static_cast<uint16_t>((src[i] << 8) | src[i + 1]);
        const DepthMode m = GetDepthMode();
        const uint16_t mm = m == DepthMode::kRaw4 ? static_cast<uint16_t>(raw << 2)
                            : raw < 2048 ? static_cast<uint16_t>(m == DepthMode::kMm8 ? c.t[raw] << 3 : c.t[raw]) : 0;
        base[r.buf + i] = static_cast<uint8_t>(mm >> 8);
        base[r.buf + i + 1] = static_cast<uint8_t>(mm);
      }
    } else {
      std::memcpy(base + r.buf, src, need);
    }
    nbytes = need;
    if (kind == 1) {
      uint32_t sum = 0, n = 0, sat = 0;
      for (uint32_t i = 0; i < need; i += 61, ++n) {
        sum += src[i];
        sat += src[i] >= 250;
      }
      g_color_mean = static_cast<int>(sum / n);
      g_color_sat_permille = static_cast<int>(sat * 1000 / n);
    }
    RecordFrame(kind, src, need, index);
  } else {
    status = 0xC0000206u;  // STATUS_INVALID_BUFFER_SIZE
  }
  if (r.seq && status == 0) {
    // Mot « numéro d'image » = {+0 numéro, +8 horodatage 64 bits} : dashnui (sub_9E6AED80) recopie +8 dans liTimeStamp de la trame
    // image puis du squelette ; dash en tire le pas de temps de NuiGestureUpdate (max(dt, 1)). Horodatage 0 = pas nul -> geste jamais
    // reconnu. Millisecondes (convention NUI), dérivées du numéro à 30 i/s : continues au rejeu ralenti.
    W32(base, r.seq, index);
    W32(base, r.seq + 4, 0);
    const uint64_t ms = static_cast<uint64_t>(index) * 100u / 3u;
    W32(base, r.seq + 8, static_cast<uint32_t>(ms >> 32));
    W32(base, r.seq + 12, static_cast<uint32_t>(ms));
    if (kind == 0) NoteDepthArrival(static_cast<uint32_t>(ms), arrival);
  }
  if (status != 0) st.dropped[kind]++;
  std::lock_guard<std::mutex> l(st.mu);
  if (r.gen != st.gen) return;
  st.done.push_back({r.block, r.cb, status, nbytes, kind, arrival});
  st.cv.notify_all();
}

#ifdef DASH_HAVE_LIBUSB
void OnFrame(int kind, const dash::kinect::FramePtr& f) {
  StreamReq r;
  if (!TakeRequest(kind, &r)) return;
  if (kind == 0) {
    thread_local std::vector<uint8_t> be(kDepthBytes);
    if (f->depth.size() >= 640u * 480u) {
      const uint16_t* s = f->depth.data();
      for (uint32_t i = 0; i < 640u * 480u; ++i) {  // mots grand-boutistes
        be[2 * i] = static_cast<uint8_t>(s[i] >> 8);
        be[2 * i + 1] = static_cast<uint8_t>(s[i]);
      }
      CompleteRequest(0, r, be.data(), kDepthBytes, f->index);
    } else {
      CompleteRequest(0, r, nullptr, 0, f->index);
    }
  } else {
    CompleteRequest(1, r, f->packed.data(), static_cast<uint32_t>(f->packed.size()), f->index);
  }
}
#endif

// ---- réglages de la caméra couleur (PsCam 35 SET / 36 GET) ----------------------------------------------------------------
// Structure de 92 o en +28 du bloc (mots BE ; dashnui : setter sub_9E6A8BA8, getter sub_9E6A8988, GET sub_9E6A8518) :
// +0 drapeaux (bit 0 temps +60 posé, bits 1/2/3 gains +48/+52/+56 posés ; le GET recopie les 4 bits bas), +4 énuméré {1,2,3},
// +20 compensation [-1,75 ; 1,75] 16.16, +24 mode (1 : temps et gains refusés par le setter), +28 énuméré, +48/+52/+56 gains
// linéaires 16.16 (2^v, v ∈ [-6, 6] ; +52 = gain de l'AE de dashnui sub_9E6BC368, +48/+56 = +52 décalé), +60 temps d'intégration
// en ms 16.16 (AE : secondes × 1000), +64 lu par le GET seulement, +68 ? (60,0), +72 énuméré.
// Console : la caméra applique ces réglages. Ici, capteur réel : mémorisés seulement, le capteur garde son exposition automatique
// (Deck : nos écritures n'ont jamais changé l'image voulue et l'ont laissée noire, docs/kinect.md) ; DASH_KINECT_CAMCTL=1 les écrit
// (Host::ApplyColorControl, fil dédié). Rejeu : gain × temps appliqué à la luminosité des images couleur enregistrées (approximation
// de banc : enregistrement supposé pris au point nominal que rend le GET avant tout réglage manuel, 1× et 33,3 ms).
// DASH_KINECT_CAMCTL=0 : ni l'un ni l'autre.
constexpr double kNominalExposureMs = 1000.0 / 30.0;
struct ColorCam {
  std::mutex mu;
  std::condition_variable cv;
  bool manual = false;  // demandé par dashnui
  double gain = 1.0, exposure_ms = kNominalExposureMs;
  uint64_t gen = 0, applied_gen = 0;  // matériel : génération demandée / appliquée
  bool hw_known = false;              // matériel : valeurs relues
  double hw_gain = 1.0, hw_exposure_ms = kNominalExposureMs;
  bool worker = false;
};
ColorCam& CC() {
  static ColorCam* c = new ColorCam;
  return *c;
}
bool CamCtlEnabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_KINECT_CAMCTL");
    return !(e && *e == '0');
  }();
  return on;
}
// Écriture des réglages dans les registres du capteur réel : sur demande seulement.
bool CamCtlSensor() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_KINECT_CAMCTL");
    return e && *e == '1';
  }();
  return on;
}
double Fix16(uint32_t v) { return static_cast<int32_t>(v) / 65536.0; }
uint32_t ToFix16(double v) { return static_cast<uint32_t>(static_cast<int32_t>(std::lround(std::clamp(v, -32767.0, 32767.0) * 65536.0))); }

#ifdef DASH_HAVE_LIBUSB
// Fil d'application sur le capteur : dernière demande seulement (dashnui envoie ~34 SET/s pendant un contrôle d'identité ; une
// commande USB prend quelques ms et peut attendre 2 s si la caméra ne répond pas : jamais sur le fil invité).
void ColorCamWorker() {
  ColorCam& c = CC();
  for (;;) {
    dash::kinect::Host::ColorControl want;
    uint64_t gen;
    {
      std::unique_lock<std::mutex> l(c.mu);
      c.cv.wait(l, [&] { return c.gen != c.applied_gen; });
      gen = c.gen;
      want.manual = c.manual;
      want.gain = c.gain;
      want.exposure_ms = c.exposure_ms;
    }
    dash::kinect::Host::ColorControl got;
    const bool ok = S().host && S().host->IsOpen(Device::Camera) && S().host->ApplyColorControl(want, &got);
    static std::atomic<int> n{0};
    if (n.fetch_add(1) < 12 || !ok)
      RTLOG_INFO("[kinect] caméra couleur : {} demandé (gain {:.2f}×, {:.1f} ms) -> {} (gain {:.2f}×, {:.1f} ms{})", want.manual ? "manuel" : "automatique",
                  want.gain, want.exposure_ms, ok ? "appliqué" : "échec", got.gain, got.exposure_ms, got.manual ? "" : ", auto");
    std::lock_guard<std::mutex> l(c.mu);
    c.applied_gen = gen;
    if (ok) {
      c.hw_known = true;
      c.hw_gain = got.gain;
      c.hw_exposure_ms = got.exposure_ms;
    }
  }
}
#endif

// Vide tant qu'aucune image couleur n'a été remise depuis la dernière ligne.
std::string ColorLevelText() {
  const int mean = g_color_mean.exchange(-1);
  if (mean < 0) return {};
  ColorCam& c = CC();
  std::lock_guard<std::mutex> l(c.mu);
  std::string s = fmt::format("image couleur : moyenne {}/255, saturée {:.1f} % ; caméra {}", mean, g_color_sat_permille.load() / 10.0,
                              c.manual ? fmt::format("manuelle, demandé gain {:.2f}× {:.1f} ms{}", c.gain, c.exposure_ms,
                                                     CamCtlSensor() || S().replay ? "" : " (capteur laissé en automatique)")
                                       : "automatique");
  if (c.hw_known) s += fmt::format(", relu gain {:.2f}× {:.1f} ms", c.hw_gain, c.hw_exposure_ms);
  return s;
}

// PsCam 35 : réglage demandé par dashnui (structure déjà mémorisée dans cam_settings).
void ColorCamSet(const uint32_t* w) {
  if (!CamCtlEnabled()) return;
  ColorCam& c = CC();
  const bool manual = (w[0] & 1) && w[6] != 1 && w[15] != 0;
  const double gain = (w[0] & 4) && w[13] ? Fix16(w[13]) : 1.0;
  const double exp_ms = manual ? Fix16(w[15]) : kNominalExposureMs;
  bool changed;
  {
    std::lock_guard<std::mutex> l(c.mu);
    changed = manual != c.manual || std::fabs(gain - c.gain) > 1e-4 || std::fabs(exp_ms - c.exposure_ms) > 1e-4;
    if (!changed) return;
    c.manual = manual;
    c.gain = gain;
    c.exposure_ms = exp_ms;
    ++c.gen;
  }
  static std::atomic<int> n{0};
  if (n.fetch_add(1) < 40)
    RTLOG_INFO("[kinect] PsCam code 35 : caméra {} gain {:.3f}× (R/B {:.3f}/{:.3f}), temps {:.2f} ms, compensation {:.2f} (drapeaux 0x{:X}, +24 {})",
                manual ? "manuelle" : "automatique", gain, Fix16(w[12]), Fix16(w[14]), exp_ms, Fix16(w[5]), w[0], w[6]);
#ifdef DASH_HAVE_LIBUSB
  if (CamCtlSensor() && !S().replay && S().host) {
    std::lock_guard<std::mutex> l(c.mu);
    if (!c.worker) {
      c.worker = true;
      std::thread(ColorCamWorker).detach();
    }
    c.cv.notify_all();
  }
#endif
}

// PsCam 36 : la structure mémorisée, gains et temps remplacés par ceux en vigueur (capteur relu ; rejeu : demandés ; avant tout
// réglage manuel : point nominal 1× / 33,3 ms en rejeu, valeurs du capteur sinon).
void ColorCamGet(uint32_t* w) {
  if (!CamCtlEnabled()) return;
  ColorCam& c = CC();
  std::lock_guard<std::mutex> l(c.mu);
  double gain = c.manual ? c.gain : 1.0, exp_ms = c.manual ? c.exposure_ms : kNominalExposureMs;
  if (!S().replay && c.hw_known) {
    gain = c.hw_gain;
    exp_ms = c.hw_exposure_ms;
  }
  const double want = c.manual && c.gain > 0 ? c.gain : 1.0;
  const double r = (w[0] & 2) && w[12] ? Fix16(w[12]) / want : 1.0, b = (w[0] & 8) && w[14] ? Fix16(w[14]) / want : 1.0;
  w[12] = ToFix16(gain * r);
  w[13] = ToFix16(gain);
  w[14] = ToFix16(gain * b);
  w[15] = ToFix16(exp_ms);
}

// Rejeu : facteur de luminosité de l'image couleur = (gain × temps) / (1× × 33,3 ms), borné à [1/64, 64].
double ReplayColorScale() {
  if (!CamCtlEnabled()) return 1.0;
  ColorCam& c = CC();
  std::lock_guard<std::mutex> l(c.mu);
  if (!c.manual) return 1.0;
  return std::clamp(c.gain * c.exposure_ms / kNominalExposureMs, 1.0 / 64, 64.0);
}

// Rejeu : une image de chaque flux toutes les 33,3 ms quand une requête est en attente ; ordre des images déterministe (le numéro
// d'image avance seulement quand une image est remise).
void ReplayLoop() {
  Replay& rp = RP();
  uint32_t n[2] = {0, 0};
  // DASH_KINECT_REPLAY_MS=N (diagnostic) : une image toutes les N ms au lieu de 33,3 (rendu logiciel trop lent pour 30 i/s).
  static const long period_us = [] {
    const char* e = std::getenv("DASH_KINECT_REPLAY_MS");
    return e && *e ? std::max(1L, std::atol(e)) * 1000L : 33333L;
  }();
  auto next = std::chrono::steady_clock::now();
  for (;;) {
    next += std::chrono::microseconds(period_us);
    const auto now = std::chrono::steady_clock::now();
    if (next < now - std::chrono::milliseconds(100)) next = now;
    std::this_thread::sleep_until(next);
    for (int k = 0; k < 2; ++k) {
      StreamReq r;
      if (!TakeRequest(k, &r)) continue;
      static const char* names[2] = {"depth", "color"};
      thread_local std::vector<uint8_t> v;
      const uint32_t from = rp.loop_from < rp.count[k] ? rp.loop_from : 0;
      const uint32_t image = n[k] < from ? n[k] : from + (n[k] - from) % (rp.count[k] - from);
      if (!ReadWholeFile(fs::path(rp.dir) / fmt::format("{}_{:04}.bin", names[k], image), &v)) v.assign(k == 0 ? 0x96000 : 0x4B000, 0);
      if (k == 1) {  // réglages de la caméra (PsCam 35) : luminosité ∝ gain × temps
        const double f = ReplayColorScale();
        if (f != 1.0) {
          const int q = static_cast<int>(std::lround(f * 256.0));
          for (auto& px : v) px = static_cast<uint8_t>(std::min(255, (px * q + 128) >> 8));
        }
      }
      CompleteRequest(k, r, v.data(), static_cast<uint32_t>(v.size()), rp.first_index[k] + n[k]);
      ++n[k];
    }
  }
}

// ---- réseau de micros (Mca 30), servi à dashnui -----------------------------------------------------------------------------
// XAM (sub_81B2EBC8) : bloc Mca 30 de 120 o {+16 rappel d'achèvement 0x81B2EAD0, +20..+36 A[0..4] tampons, +40..+56 B[0..4]
// capacités, +60..+76 octets produits, +88 taille en ligne, +92 u16 horodatage (tics de rendu de 5,333 ms), +96 KEVENT}. Retour 0x103
// puis rappel(bloc, statut) : il recopie les sorties, pose l'événement et libère le bloc. A[0] = canal 1 de la puce (traité, 256 int16),
// A[1..4] = micros 1..4 (256 int32). Ordre d'octets : grand-boutiste invité (? non mesuré ; DASH_KINECT_MIC_LE=1 : petit-boutiste).
struct MicFrame {
  uint16_t tic = 0;
  int16_t proc[256] = {};
  int32_t mic[4][256] = {};
};
struct Mic {
  std::deque<uint32_t> pend;     // blocs en attente (sous ST().mu)
  std::deque<MicFrame> ring;     // trames du capteur (sous ST().mu)
  std::atomic<bool> on{false};   // flux du capteur actif
  std::atomic<bool> chat_mute{false};  // Mca 33 : micro coupé pour la discussion seulement
  std::atomic<uint32_t> delivered{0}, dropped{0};
  // Niveau reçu du capteur depuis la dernière ligne de journal (crête absolue ; micros : 32 bits).
  std::atomic<uint32_t> peak_proc{0}, peak_mic{0};
  // horodatage (fil d'événements libusb)
  bool have_t0 = false;
  uint32_t t0 = 0, acc = 0, last_w = 0, scale = 0;
};
Mic& MI() {
  static Mic* m = new Mic;
  return *m;
}

bool MicWork() {  // sous ST().mu
  return !MI().pend.empty() && !MI().ring.empty();
}

void MicFill(uint8_t* base, uint32_t b, const MicFrame& m) {
  static const bool le = [] {
    const char* e = std::getenv("DASH_KINECT_MIC_LE");
    return e && *e == '1';
  }();
  for (int i = 0; i < 5; ++i) {
    const uint32_t a = R32(base, b + 20 + 4 * i), cap = R32(base, b + 40 + 4 * i);
    uint32_t n = 0;
    if (a) {
      if (i == 0) {
        n = std::min<uint32_t>(cap, 512) & ~1u;
        for (uint32_t k = 0; k < n / 2; ++k) {
          const uint16_t v = static_cast<uint16_t>(m.proc[k]);
          base[a + 2 * k] = static_cast<uint8_t>(le ? v : v >> 8);
          base[a + 2 * k + 1] = static_cast<uint8_t>(le ? v >> 8 : v);
        }
      } else {
        n = std::min<uint32_t>(cap, 1024) & ~3u;
        for (uint32_t k = 0; k < n / 4; ++k) {
          const uint32_t v = static_cast<uint32_t>(m.mic[i - 1][k]);
          for (int j = 0; j < 4; ++j) base[a + 4 * k + j] = static_cast<uint8_t>(v >> (le ? 8 * j : 24 - 8 * j));
        }
      }
    }
    W32(base, b + 60 + 4 * i, n);
  }
  W32(base, b + 88, 0);
  W16(base, b + 92, m.tic);
}

// Annule les requêtes en attente (flux arrêté, capteur retiré) : achèvement avec `status` par le fil invité.
void MicCancel(uint32_t status) {
  Streams& st = ST();
  const uint8_t* base = RT_KERNEL_MEMORY()->virtual_membase();
  std::lock_guard<std::mutex> l(st.mu);
  for (uint32_t b : MI().pend) st.done.push_back({b, R32(base, b + 16), status, 0, -1});
  MI().pend.clear();
  MI().ring.clear();
  st.cv.notify_all();
}

void MicDeviceGone() {
  if (S().audio_loading.load() || !MI().on.exchange(false)) return;
  MicCancel(kStatusNotConnected);
}

#ifdef DASH_HAVE_LIBUSB
// Fil d'événements libusb : une trame de 16 ms. Horodatage = tic de rendu à la première trame (multiple de 3), puis avancé par les
// fenêtres de la puce (pas de 3 par trame ; si la puce compte 1 par trame, ×3) ; recalé si l'écart au tic de rendu dépasse 48 tics.
// mic.bin (DASH_KINECT_RECORD) : trames de 4612 o {u32 fenêtre, 256 × int16 traité, 4 × 256 × int32 micros}, petit-boutiste.
constexpr size_t kMicRecBytes = 4 + 512 + 4096;
void RecordMic(const dash::kinect::AudioFrame& f) {
  Replay& rp = RP();
  if (rp.record_dir.empty() || S().replay) return;
  std::lock_guard<std::mutex> l(rp.mu);
  if (rp.mic_recorded >= rp.record_mic_frames) return;
  std::ofstream o(fs::path(rp.record_dir) / "mic.bin", std::ios::binary | std::ios::app);
  const uint32_t w = f.window;
  o.write(reinterpret_cast<const char*>(&w), 4);
  o.write(reinterpret_cast<const char*>(f.cancelled), 512);
  o.write(reinterpret_cast<const char*>(f.mic), 4096);
  if (++rp.mic_recorded == rp.record_mic_frames)
    RTLOG_INFO("[kinect] ENREGISTREMENT micro : {} trames ({:.1f} s) dans {}/mic.bin", rp.mic_recorded, rp.mic_recorded / 62.5, rp.record_dir);
}

void OnMicFrame(const dash::kinect::AudioFrame& f) {
  Mic& mi = MI();
  RecordMic(f);
  if (!mi.on) return;
  const uint32_t now = dash::kinect_hle::RenderDriverTic();
  if (!mi.have_t0) {
    mi.have_t0 = true;
    mi.t0 = now - now % 3;
    mi.acc = 0;
    mi.scale = 0;
  } else {
    const uint16_t d = static_cast<uint16_t>(f.window - mi.last_w);
    if (!mi.scale) mi.scale = d == 1 ? 3 : 1;
    mi.acc += d * mi.scale;
  }
  mi.last_w = f.window;
  uint32_t tic = mi.t0 + mi.acc;
  if (static_cast<int32_t>(tic - now) > 48 || static_cast<int32_t>(now - tic) > 48) {
    mi.t0 = now - now % 3;
    mi.acc = 0;
    tic = mi.t0;
  }
  uint32_t pp = 0, pm = 0;
  for (int k = 0; k < 256; ++k) pp = std::max<uint32_t>(pp, std::abs(static_cast<int>(f.cancelled[k])));
  for (int c = 0; c < 4; ++c)
    for (int k = 0; k < 256; ++k) pm = std::max<uint32_t>(pm, static_cast<uint32_t>(std::llabs(static_cast<long long>(f.mic[c][k]))));
  if (pp > mi.peak_proc) mi.peak_proc = pp;
  if (pm > mi.peak_mic) mi.peak_mic = pm;
  MicFrame m;
  m.tic = static_cast<uint16_t>(tic);
  // Mca 33 = XamVoiceMuteMicArray, appelée par la seule XamNuiEnableChatMic (bouton « NuiGuide.MuteChatMic » du guide Kinect,
  // réglage gardé en 7/0x0009 et réappliqué à chaque démarrage) : elle coupe la discussion (canal traité), pas la commande
  // vocale, qui lit les 4 micros bruts. Les couper aussi rendait la voix sourde pour toujours (Deck 26/12).
  if (!mi.chat_mute) std::memcpy(m.proc, f.cancelled, sizeof(m.proc));
  std::memcpy(m.mic, f.mic, sizeof(m.mic));
  Streams& st = ST();
  std::lock_guard<std::mutex> l(st.mu);
  mi.ring.push_back(m);
  if (mi.ring.size() > 8) {
    mi.ring.pop_front();
    mi.dropped++;
  }
  st.cv.notify_all();
}
#endif

void StreamLoop(runtime::system::KernelState* ks) {
  Streams& st = ST();
  auto last_log = std::chrono::steady_clock::now();
  auto last_latency = last_log;
  uint32_t last_n[2] = {0, 0};
#ifdef DASH_HAVE_LIBUSB
  struct {
    std::chrono::steady_clock::time_point at{};  // pas de nouvel essai avant
    std::chrono::seconds delay{1};
    std::string result;  // dernier échec journalisé
  } retry[2];
#endif
  for (;;) {
    bool start[2] = {false, false}, stop = false;
    {
      std::unique_lock<std::mutex> l(st.mu);
      // Flux de profondeur actif : réveil toutes les 5 ms, pour dater la publication du squelette (WatchSkeletonAge).
      if (st.done.empty() && !st.stop_req && !MicWork()) st.cv.wait_for(l, std::chrono::milliseconds(st.want[0] ? 5 : 250));
      for (int k = 0; k < 2; ++k) start[k] = st.want[k];
      stop = st.stop_req;
      st.stop_req = false;
    }
#ifdef DASH_HAVE_LIBUSB
    Sensor& s = S();
    if (s.host) {
      if (stop) {
        s.host->StopStreams();
        RTLOG_INFO("[kinect] flux caméra arrêtés (demande de dashnui, code 2)");
      }
      const bool running[2] = {s.host->DepthRunning(), s.host->VideoRunning()};
      for (int k = 0; k < 2; ++k) {
        if (!start[k] || running[k] || std::chrono::steady_clock::now() < retry[k].at) continue;
        const bool ok = k == 0 ? s.host->StartDepth() : s.host->StartVideo();
        const std::string result = ok ? "oui" : s.host->LastError();
        if (result != retry[k].result)
          RTLOG_INFO("[kinect] flux {} 640x480 démarré pour dashnui : {}", k == 0 ? "de profondeur" : "couleur (Bayer)", result);
        retry[k].result = ok ? std::string() : result;
        if (ok && k == 1) {
          // Aucun réglage écrit dans ce processus : le capteur doit être en exposition automatique.
          bool written = false;
          if (CamCtlSensor()) {
            std::lock_guard<std::mutex> l(CC().mu);
            written = CC().gen != 0;
          }
          std::string regs;
          if (!written) {
            s.host->EnsureColorAutoExposure(&regs);
            RTLOG_INFO("[kinect] caméra couleur à l'ouverture : {}", regs.empty() ? "registres illisibles" : regs);
          }
        }
        // Échec (capteur débranché ou ré-énuméré en plein flux) : dashnui attend la fin des requêtes déjà soumises avant d'en
        // soumettre d'autres. Tant qu'il en reste, on retente (1, 2 puis 4 s) ; sinon l'image resterait noire au retour du capteur.
        if (ok) {
          retry[k].delay = std::chrono::seconds(1);
        } else {
          retry[k].at = std::chrono::steady_clock::now() + retry[k].delay;
          retry[k].delay = std::min(retry[k].delay * 2, std::chrono::seconds(4));
          std::lock_guard<std::mutex> l(st.mu);
          st.want[k] = !st.pend[k].empty();
        }
      }
    }
#endif
    {
      std::lock_guard<std::timed_mutex> dispatch(g_dispatch);
      std::deque<StreamDone> run;
      {
        std::lock_guard<std::mutex> l(st.mu);
        run.swap(st.done);
      }
      for (const auto& d : run) {
        if (d.kind == 0 && d.status == 0) LT().handed.Add(std::chrono::steady_clock::now() - d.arrival);
        CallGuest3(ks, d.cb, d.block, d.status, d.nbytes);  // le rappel de dashnui (sub_9E6B0370 / sub_9E6B0718) a rendu la main
        if (d.kind >= 0 && d.status == 0) st.delivered[d.kind]++;
      }
    }
    // Routine de capture audio déclarée à XAM 13604 (sub_818CBA98 : [81C06A70] = r3, horodatage, emplacements XVoiced) quand le flux des
    // micros démarre/s'arrête, comme le pilote audio de la console. Sans elle XamVoiceGetMicArrayStatus (ordinal 792, sub_818CBA60) rend 2
    // et la calibration audio (Dash.NuiTroubleshooter.lex) affiche « Microphone not detected » (banc 6/12). XAM ne s'en sert que comme
    // drapeau (jamais appelée) : valeur 1. ⚠ L'ordinal 793 de XAM 13604 n'est PAS cette fonction (0x818CBBD8 -> 0x819D8F98) : appel par
    // adresse, seulement si XAM 13604 est reconnu (rappel du concentrateur 0x819DBBE8).
    {
      static bool capture_set = false;
      const bool want = MI().on.load();
      if (want != capture_set && S().cb[kHub].addr.load() == 0x819DBBE8u) {
        CallGuest(ks, 0x818CBA98u, want ? 1 : 0, 0, "XamVoiceSetAudioCaptureRoutine");
        RTLOG_INFO("[kinect] micro : routine de capture déclarée à XAM (sub_818CBA98({})) ; [81C06A70] = {}", want ? 1 : 0,
                    R32(ks->memory()->virtual_membase(), 0x81C06A70u));
        capture_set = want;
      }
    }
    for (;;) {  // trames de micro : bloc Mca 30 rempli puis rappel d'achèvement de XAM (rappel(bloc, 0))
      std::lock_guard<std::timed_mutex> dispatch(g_dispatch);
      uint32_t b;
      MicFrame m;
      {
        std::lock_guard<std::mutex> l(st.mu);
        if (!MicWork()) break;
        b = MI().pend.front();
        MI().pend.pop_front();
        m = MI().ring.front();
        MI().ring.pop_front();
      }
      uint8_t* mem = ks->memory()->virtual_membase();
      MicFill(mem, b, m);
      CallGuest3(ks, R32(mem, b + 16), b, 0, 0);
      MI().delivered++;
    }
    WatchSkeletonAge(ks->memory()->virtual_membase());
    const auto now = std::chrono::steady_clock::now();
    if (now - last_latency >= std::chrono::seconds(10)) {
      LogLatency(std::chrono::duration<double>(now - last_latency).count());
      last_latency = now;
    }
    if (const char* peek = std::getenv("DASH_KINECT_PEEK"); peek && *peek) {  // diagnostic : mots invités lus toutes les 2 s (liste d'adresses hex)
      static auto last_peek = now;
      if (now - last_peek >= std::chrono::seconds(2)) {
        last_peek = now;
        std::string line;
        const uint8_t* mem = ks->memory()->virtual_membase();
        std::string list = peek;
        for (size_t pos = 0; pos < list.size();) {
          size_t comma = list.find(',', pos);
          if (comma == std::string::npos) comma = list.size();
          const uint32_t a = static_cast<uint32_t>(std::strtoul(list.substr(pos, comma - pos).c_str(), nullptr, 16));
          uint32_t v = 0;
          line += SafeR32(mem, a, &v) ? fmt::format(" {:08X}={:08X}", a, v) : fmt::format(" {:08X}=?", a);
          pos = comma + 1;
        }
        RTLOG_INFO("[kinect-peek]{}", line);
      }
    }
    if (now - last_log >= std::chrono::seconds(1)) {
      const double secs = std::chrono::duration<double>(now - last_log).count();
      static uint32_t last_mic = 0;
      if (const uint32_t nm = MI().delivered.load(); nm != last_mic) {
        size_t pend;
        {
          std::lock_guard<std::mutex> l(st.mu);
          pend = MI().pend.size();
        }
        RTLOG_INFO("[kinect] micro : trames remises à XAM {:.1f}/s (total {}, perdues {}, requêtes en attente {}) ; crêtes : traité {}/32767, micros {}/2^31{}",
                    (nm - last_mic) / secs, nm, MI().dropped.load(), pend, MI().peak_proc.exchange(0), MI().peak_mic.exchange(0),
                    MI().chat_mute ? " ; discussion coupée (Mca 33) : canal traité nul" : "");
        last_mic = nm;
      }
      const uint32_t n0 = st.delivered[0].load(), n1 = st.delivered[1].load();
      if (n0 != last_n[0] || n1 != last_n[1])
        RTLOG_INFO("[kinect] images remises aux rappels de dashnui : profondeur {:.1f}/s, couleur {:.1f}/s (totaux {} et {}, perdues {} et {})",
                    (n0 - last_n[0]) / secs, (n1 - last_n[1]) / secs, n0, n1, st.dropped[0].load(), st.dropped[1].load());
      last_n[0] = n0;
      last_n[1] = n1;
      last_log = now;
    }
  }
}

// Fil invité « Kinect stream » : achèvements des requêtes d'images (PsCam 5) et de trames de micro (Mca 30).
void EnsureStreamThread() {
  Streams& st = ST();
  {
    std::lock_guard<std::mutex> l(st.mu);
    if (st.guest_started) return;
    st.guest_started = true;
  }
  auto* ks = RT_KERNEL_STATE();
  static runtime::system::object_ref<runtime::system::XHostThread> host;  // vit jusqu'à la fin du processus
  host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks] {
    StreamLoop(ks);
    return 0;
  }));
  host->set_name("Kinect stream");
  host->Create();
}

// Mca 30 : sans flux du capteur, succès sans données (événement jamais posé : dashnui ne lit rien). Flux actif : en attente (0x103).
uint32_t MicSubmit(uint32_t b) {
  if (!MI().on) return 0;
  EnsureStreamThread();
  Streams& st = ST();
  std::lock_guard<std::mutex> l(st.mu);
  MI().pend.push_back(b);
  st.cv.notify_all();
  return 0x103;
}

#ifdef DASH_HAVE_LIBUSB
// Après Mca 9 (ou firmware déjà actif) : attend la ré-énumération du 02ad, démarre le flux, puis avance le compteur de chargements
// que XAM sonde (Mca 23, 15 s au plus). Le compteur avance aussi en cas d'échec (le capteur reste utilisable, sans micro).
void AudioBringUp(int state, uint32_t entry) {
  Sensor& s = S();
  bool ok = true;
  s.audio_loading = true;
  if (state == 1) {
    ok = s.host->AudioExecute(entry);
    RTLOG_INFO("[kinect] audio : firmware lancé en 0x{:08X} ({}) ; attente de la ré-énumération", entry,
                ok ? std::string("ok") : s.host->LastError());
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
  }
  if (ok) ok = s.host->WaitAudioFirmware(10000);
  if (!ok) RTLOG_WARN("[kinect] audio : firmware non actif après 10 s ({})", s.host->LastError());
  if (ok) {
    s.host->SetAudioCallback([](const dash::kinect::AudioFrame& f) { OnMicFrame(f); });
    MI().have_t0 = false;
    MI().on = true;
    ok = s.host->StartAudio();
    if (!ok) MI().on = false;
    RTLOG_INFO("[kinect] audio : flux des micros (iso 0x82/0x02) {}", ok ? std::string("démarré") : "en échec : " + s.host->LastError());
    if (ok)
      std::thread([] {  // bilan à 3 s : paquets reçus, trames
        std::this_thread::sleep_for(std::chrono::seconds(3));
        const auto a = S().host->GetAudioStats();
        RTLOG_INFO("[kinect] audio : {} paquets IN, {} en erreur, {} rejetés, {} trames, {} fenêtres perdues, {} paquets OUT",
                    a.iso_packets, a.iso_errors, a.bad_packets, a.frames, a.lost_windows, a.out_packets);
      }).detach();
  }
  {
    std::lock_guard<std::mutex> l(s.state_mu);
    s.mca_counter++;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(2500));  // au-delà du délai de retrait (2 s)
  s.audio_loading = false;
}
#endif

// Mca 8 : page de firmware {+20 tampon, +24 octets ≤ 0x4000, +28 adresse RAM de la puce} -> commande 3 du chargeur.
void FirmwarePage(uint8_t* base, uint32_t b) {
  Sensor& s = S();
  const uint32_t ptr = R32(base, b + 20), n = R32(base, b + 24), addr = R32(base, b + 28);
  std::lock_guard<std::mutex> l(s.state_mu);
#ifdef DASH_HAVE_LIBUSB
  if (s.fw_state == 0) {
    s.fw_pages = s.fw_bytes = 0;
    if (!s.host || s.replay || !s.host->IsOpen(Device::Audio)) {
      s.fw_state = 4;
    } else if (s.host->AudioFirmwareRunning()) {
      s.fw_state = 2;
      RTLOG_INFO("[kinect] audio : firmware déjà actif (au moins 2 interfaces) : pages ignorées");
    } else {
      std::string v;
      const bool ok = s.host->AudioBootVersion(&v);
      RTLOG_INFO("[kinect] audio : chargeur en ROM : version « {} »{}", v, ok ? "" : " (lecture en échec : " + s.host->LastError() + ")");
      s.fw_state = 1;
    }
  }
  if (s.fw_state == 1) {
    if (!ptr || n == 0 || n > 0x4000 || !s.host->AudioWritePage(addr, base + ptr, n)) {
      RTLOG_WARN("[kinect] audio : page 0x{:08X} ({} o) refusée : {}", addr, n, s.host->LastError());
      s.fw_state = 3;
    } else {
      s.fw_pages++;
      s.fw_bytes += n;
    }
  }
#else
  (void)ptr, (void)addr;
  s.fw_state = 4;
#endif
  if (s.fw_state == 2 || s.fw_state == 4) {  // pages reçues de XAM, non transmises
    s.fw_pages++;
    s.fw_bytes += n;
  }
}

// Mca 9 : lancement {+20 entrée}. Sans matériel ou après un échec : compteur avancé tout de suite (comportement précédent).
void StartMicReplay();  // plus bas (rejeu de mic.bin)

void FirmwareRun(uint8_t* base, uint32_t b) {
  Sensor& s = S();
  const uint32_t entry = R32(base, b + 20);
  int state;
  {
    std::lock_guard<std::mutex> l(s.state_mu);
    state = s.fw_state;
    s.fw_state = 0;
#ifdef DASH_HAVE_LIBUSB
    if (state == 0 && s.host && !s.replay && s.host->AudioFirmwareRunning()) state = 2;  // aucune page reçue (paquet synthétique)
#endif
    RTLOG_INFO("[kinect] audio : Mca 9 (entrée 0x{:08X}) après {} pages / {} o ; état {}", entry, s.fw_pages, s.fw_bytes, state);
    if (state != 1 && state != 2) {
      s.mca_counter++;
#ifdef DASH_HAVE_LIBUSB
      if (s.replay) StartMicReplay();
#endif
      return;
    }
  }
#ifdef DASH_HAVE_LIBUSB
  std::thread([state, entry] { AudioBringUp(state, entry); }).detach();
#endif
}

#ifdef DASH_HAVE_LIBUSB
// Rejeu (DASH_KINECT_REPLAY) : mic.bin du dossier rejoué en boucle, une trame / 16 ms, par le même chemin que le capteur (OnMicFrame).
void StartMicReplay() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::vector<uint8_t> v;
    if (!ReadWholeFile(fs::path(RP().dir) / "mic.bin", &v) || v.size() < kMicRecBytes) return;
    const size_t n = v.size() / kMicRecBytes;
    RTLOG_INFO("[kinect] rejeu micro : {} trames ({:.1f} s) de {}/mic.bin, en boucle", n, n / 62.5, RP().dir);
    MI().have_t0 = false;
    MI().on = true;
    std::thread([v = std::move(v), n] {
      auto f = std::make_unique<dash::kinect::AudioFrame>();
      auto next = std::chrono::steady_clock::now();
      for (uint32_t k = 0;; ++k) {
        next += std::chrono::microseconds(16000);
        std::this_thread::sleep_until(next);
        const uint8_t* p = v.data() + (k % n) * kMicRecBytes;
        f->window = 3 * k;  // fenêtres continues à travers la boucle
        f->channels = 0x3FE;
        std::memcpy(f->cancelled, p + 4, 512);
        std::memcpy(f->mic, p + 516, 4096);
        OnMicFrame(*f);
      }
    }).detach();
  });
}
#endif

// PsCam code 5 : requête d'image. Renvoie 0x103 (en cours) ; l'achèvement passe par le rappel de la requête.
uint32_t StreamSubmit(uint8_t* base, uint32_t b) {
  Streams& st = ST();
  const uint32_t id = R32(base, b + 24);
  const int kind = id == 4 ? 0 : id == 2 ? 1 : -1;
  if (kind < 0) {
    RTLOG_WARN("[kinect] PsCam code 5 : flux {} inconnu", id);
    return 0xC000000Du;  // STATUS_INVALID_PARAMETER
  }
  Cal();  // première lecture des paramètres fixes ICI (fil invité), jamais dans le rappel libusb
  StreamReq r{b, R32(base, b + 20), R32(base, b + 28), R32(base, b + 32), R32(base, b + 40)};
  bool need_thread = false, set_cb = false;
  {
    std::lock_guard<std::mutex> l(st.mu);
    st.pend[kind].push_back(r);
    st.want[kind] = true;
    need_thread = !st.thread_started;
    st.thread_started = true;
    set_cb = !st.callbacks_set;
    st.callbacks_set = true;
    st.pend[kind].back().gen = st.gen;
  }
#ifdef DASH_HAVE_LIBUSB
  if (set_cb && S().host) {
    S().host->SetDepthCallback([](const dash::kinect::FramePtr& f) { OnFrame(0, f); });
    S().host->SetVideoCallback([](const dash::kinect::FramePtr& f) { OnFrame(1, f); });
  }
#else
  (void)set_cb;
#endif
  if (need_thread && S().replay) {
    std::thread([] { ReplayLoop(); }).detach();
  }
  if (need_thread) {
#ifdef DASH_HAVE_LIBUSB
    // Sortie du processus : le runtime sort par std::_Exit (atexit jamais appelé) ; sans arrêt, le capteur continue d'émettre
    // (projecteur IR allumé, LED inchangée après la fin du processus : mesuré Deck 5/12 ; après un SIGKILL : registre 0x06 = 2).
    // Arrêt borné : registres de flux à 0 (commandes synchrones, délai 2 s) et LED éteinte, sans attendre les transferts isochrones.
    runtime::AddExitHook([] {
      if (!S().host) return;
      const bool cam_set = [] {
        std::lock_guard<std::mutex> l(CC().mu);
        return CC().gen != 0;
      }();
      if (cam_set && CamCtlSensor() && !S().replay) S().host->ApplyColorControl({}, nullptr);  // exposition automatique du capteur rétablie
      S().host->WriteRegister(0x06, 0);  // profondeur (projecteur IR)
      S().host->WriteRegister(0x05, 0);  // couleur
      S().host->SetLed(0);
      RTLOG_INFO("[kinect] sortie : flux du capteur arrêtés, LED éteinte");
      runtime::FlushLogging();
    });
#endif
  }
  EnsureStreamThread();
  st.cv.notify_all();
  return 0x103;
}

// PsCam code 2 (arrêt de la caméra, sub_9E6B02D8 à l'arrêt de dashnui) : annule les requêtes en attente et arrête les flux.
uint32_t StreamCancel() {
  Streams& st = ST();
  std::lock_guard<std::mutex> l(st.mu);
  for (int k = 0; k < 2; ++k) {
    for (const auto& r : st.pend[k]) st.done.push_back({r.block, r.cb, kStatusCancelled, 0, -1});
    st.pend[k].clear();
    st.want[k] = false;
  }
  st.stop_req = true;
  st.cv.notify_all();
  return 0;
}

// ---- moteur, accéléromètre, LED, série ---------------------------------------------------------------------------------------
#ifdef DASH_HAVE_LIBUSB
bool ReadMotor(dash::kinect::MotorState* out) {
  Sensor& s = S();
  std::lock_guard<std::mutex> l(s.state_mu);
  const auto now = std::chrono::steady_clock::now();
  if (!s.motor_cache.valid || now - s.motor_read_at > std::chrono::milliseconds(40)) {
    dash::kinect::MotorState m;
    if (!s.host || !s.host->GetMotorState(&m)) return false;
    s.motor_cache = m;
    s.motor_read_at = now;
  }
  *out = s.motor_cache;
  return true;
}
#endif

// Numéro de série de 12 caractères (XAM refuse toute autre longueur) d'après les descripteurs USB.
std::string SerialNumber12() {
  std::string raw;
  if (S().replay) raw = RP().serial;
#ifdef DASH_HAVE_LIBUSB
  Sensor& s = S();
  if (s.host) {
    for (Device d : {Device::Audio, Device::Camera, Device::Motor}) {
      const auto info = s.host->Info(d);
      if (info.serial.size() >= 12) {
        raw = info.serial;
        break;
      }
      if (raw.empty()) raw = info.serial;
    }
  }
#endif
  std::string digits;
  for (char c : raw)
    if (c >= '0' && c <= '9') digits += c;
  if (digits.size() >= 12) return digits.substr(digits.size() - 12);
  return std::string(12 - digits.size(), '0') + digits;
}

// ---- PsCamDeviceRequest ----------------------------------------------------------------------------------------------------
uint32_t PsCamFirmwareCmd(uint8_t* base, uint32_t b) {
  const uint16_t op = R16(base, b + 24);
  const uint32_t resp = R32(base, b + 40);
  const uint32_t cap_words = R32(base, b + 44);
  uint32_t out_words = 0;
  uint32_t st = 0;
  switch (op) {
    case 3:  // niveau du ventilateur : sans effet
      break;
    case 5:  // mode : 2 octets, XAM compare bswap16 à 10 (mode « amorçage ») : 0 = application en marche
      if (resp && cap_words >= 1) {
        W16(base, resp, 0);
        out_words = 1;
      }
      break;
    case 0x94:  // sub_81B30B10 : réponse {0,0} = « firmware en place, aucune mise à jour » (une réponse non nulle déclenche la mise à jour)
      if (resp && cap_words >= 1) {
        base[resp] = 0;
        base[resp + 1] = 0;
        out_words = 1;
      }
      break;
    case 19:  // liste des fichiers de la flash : vide
      out_words = 0;
      break;
    case 16:  // lecture d'un fichier de flash : absent
      st = kStatusNotFound;
      break;
    case 13:
    case 14:
    case 15:
    case 17:  // ÉCRITURE / suppression en flash : JAMAIS relayée au matériel ; succès simulé
      RTLOG_INFO("[kinect] PsCam firmware opcode {} (écriture/suppression de flash) : simulé, rien envoyé au capteur", op);
      break;
    default:
      RTLOG_INFO("[kinect] PsCam firmware opcode {} inconnu : succès sans données", op);
      break;
  }
  W32(base, b + 48, out_words);
  return st;
}

// Plages du runtime NUI lié dans le titre natif (exécutable `biometric`, posées avant le démarrage du titre) : AddNuiCallerRange.
struct NuiRange {
  uint32_t lo = 0, hi = 0;
};
NuiRange g_nui_ranges[4];
int g_nui_range_count = 0;

// Appelant « runtime NUI » de la caméra (et non le fil de gestion du capteur de XAM) : dashnui.xex du Dashboard (0x9E490000-0x9E830000), le
// NUI lié dans un titre système recompilé (BiometricSetup.xex), ou, quand un jeu héberge XAM (mode titre), la bibliothèque NUI liée dans le jeu, c'est-à-dire tout appelant hors de l'image de XAM et de ses
// modules XUI. Le runtime NUI ne tient la caméra pour prête qu'à l'état 2 ou 4 (code 0), XAM accepte 8.
bool NuiClient(uint32_t lr) {
  if (lr >= 0x9E490000u && lr < 0x9E830000u) return true;
  for (int i = 0; i < g_nui_range_count; ++i)
    if (lr >= g_nui_ranges[i].lo && lr < g_nui_ranges[i].hi) return true;
  return dash::xamrt::TitleMode() && !dash::xamrt::InXamImage(lr);
}

uint32_t PsCam(uint8_t* base, uint32_t b, uint32_t lr) {
  const uint32_t code = R32(base, b);
  Sensor& s = S();
  if (code == 45) {  // enregistrement du rappel d'état de la caméra
    RegisterCallback(kPsCam, R32(base, b + 24));
    return 0;
  }
  if (!Present()) return kStatusNotConnected;
  switch (code) {
    case 0:  // état de l'appareil : 8 = application en marche (XAM accepte {8, 2, 4}) ; dashnui (sub_9E6B0038, lr dans 0x9E49xxxx-0x9E82xxxx)
             // ne tient pour prêt que 2 ou 4 (4 = mise en route complète : codes 27, 11…), l'état 8 le laisse « non prêt » (mesuré)
      W32(base, b + 4, NuiClient(lr) ? (s.cam_running.load() ? 2 : 4) : 8);
      return 0;
    case 13:  // version du firmware chargé : +16 u8, +17 u8, +18 u16, +20 u16 (jamais plus ancienne que le paquet : versions 0)
      base[b + 16] = 1;
      base[b + 17] = 0;
      W16(base, b + 18, 1);
      W16(base, b + 20, 0);
      if (NuiClient(lr)) {  // dashnui (sub_9E6AFEF8) lit en plus +4 / +5 : < 5 ou 0 = calibration simple (code 11), sinon complète
                            // (code 14, sub_9E6AF900). Sens exact de +4/+5 non établi : 5/1 = plus petites valeurs du chemin complet.
        const bool full = Cal().full;
        base[b + 4] = full ? 5 : 0;
        base[b + 5] = full ? 1 : 0;
      }
      return 0;
    case 27: s.cam_running = true; return 0;  // mise en route (+28 = 1 ou 3) : l'état rendu au code 0 devient 2 (en marche)
    case 2: s.cam_running = false; return StreamCancel();  // arrêt de la caméra par dashnui : annule les images en attente, arrête les flux
    case 5: return StreamSubmit(base, b);  // requête d'image (asynchrone, 0x103)
    case 11: {  // calibration simple (sub_9E6AF6D8), disposition lue dans le code de dashnui (voir work/notes/nui_calib.md §2) :
                // +8..+96 : 12 réels BE (deux jeux de 6, rangés en flottants à 0x9E7F80B0 et 0x9E7F80D8 : non établis, zéros) ;
                // +104 : réel f2 (échelle de la table inverse) ; +112 : 2048 mots 16 BE = profondeur (mm, 13 bits, 0 = invalide) par
                // valeur brute ; +4212 : mot 16 K (décalage constant). dashnui en tire la table inverse « profondeur -> décalage »
                // out[v] = 16 * f2 * (i/4 - K) (i = plus grand indice de la table avec t[i] <= v).
      const DepthCal& c = Cal();
      std::memset(base + b + 4, 0, 4208);
      const double f2 = 1.0;  // hypothèse (non établie)
      uint64_t bits;
      std::memcpy(&bits, &f2, 8);
      bits = __builtin_bswap64(bits);
      std::memcpy(base + b + 104, &bits, 8);
      for (int i = 0; i < 2048; ++i) W16(base, b + 112 + 2 * i, c.t[i]);
      W16(base, b + 4212, static_cast<uint16_t>(c.k));
      return 0;
    }
    case 14: {  // calibration complète (sub_9E6AF900, bloc lu de +0x0C à +0x10B0, disposition lue dans le code de dashnui) :
                // +0x08..+0x7B : registration PS1080 (29 int32 BE, ordre OpenKinect dx_center, ax, bx, cx, dx, dx_start, ay… ;
                // dashnui étend dx/dy_start sur 19 bits, les dérivées sur 21, l'ordre 3 sur 27 : format du capteur) ;
                // +0x1088 ZPD (mm), +0x1090 ZPPS (mm), +0x1098 u16 largeur du capteur (1280 : x_scale = /640), +0x109A u16 10,
                // +0x10A0 décalage 0,375, +0x10A8 distance CMOS IR-RGB (cm) : dashnui en tire la table profondeur -> décalage RGB
                // (formule OpenNI depth_to_rgb_shift, ×16), la table de validité < 4000 mm et les flottants de registration.
                // Rôles de 1280/10/0,375 : hypothèse (constantes OpenNI correspondant à la formule).
      const DepthCal& c = Cal();
      std::memset(base + b + 4, 0, 0x10B0 - 4);
      for (size_t i = 0; i < 29 && c.reg.size() >= 2 + 4 * (i + 1); ++i) {
        uint32_t v;
        std::memcpy(&v, c.reg.data() + 2 + 4 * i, 4);  // LE hôte
        W32(base, b + 8 + 4 * static_cast<uint32_t>(i), v);
      }
      auto wd = [&](uint32_t o, double d) {
        uint64_t bits;
        std::memcpy(&bits, &d, 8);
        bits = __builtin_bswap64(bits);
        std::memcpy(base + b + o, &bits, 8);
      };
      wd(0x1088, c.zpd);
      wd(0x1090, c.zpps);
      W16(base, b + 0x1098, 1280);
      W16(base, b + 0x109A, 10);
      wd(0x10A0, 0.375);
      wd(0x10A8, c.rcmos);
      static std::atomic<uint32_t> n{0};
      if (n.fetch_add(1) < 2)
        RTLOG_INFO("[kinect] PsCam code 14 : calibration complète (registration {}, ZPD {:.1f}, ZPPS {:.4f}, RGB {:.2f})",
                    c.reg.empty() ? "nulle" : "du capteur", c.zpd, c.zpps, c.rcmos);
      return 0;
    }
    case 24:  // table brute -> disparité (8192 mots 16 bits en +8, nombre en +12) : absente, dashnui construit la table identité
      return R32(base, b + 8) ? kStatusNotFound : 0;
    case 19:
      return PsCamFirmwareCmd(base, b);
    case 20:  // GetParam(id, +24) -> valeur (+28) : 0 (ventilateur 2104 = arrêté)
      W32(base, b + 28, 0);
      return 0;
    case 21: return 0;  // activation
    case 34: {          // version matérielle : bcdDevice, octets échangés
      uint16_t bcd = 0x0107;
      if (s.replay) bcd = RP().bcd;
#ifdef DASH_HAVE_LIBUSB
      if (s.host) {
        const uint16_t v = s.host->Info(Device::Camera).bcd_device;
        if (v >= 0x104 && v <= 0x10B) bcd = v;
      }
#endif
      W32(base, b + 28, __builtin_bswap16(bcd));
      return 0;
    }
    case 40: {  // calibration de profondeur : mémorisée
      std::lock_guard<std::mutex> l(s.state_mu);
      for (int i = 0; i < 12; ++i) s.depth_cal[i] = R32(base, b + 4 + 4 * i);
      return 0;
    }
    case 44: {  // relecture des deux flottants du code 40
      std::lock_guard<std::mutex> l(s.state_mu);
      W32(base, b + 4, s.depth_cal[0]);
      W32(base, b + 8, s.depth_cal[1]);
      return 0;
    }
    case 33: return 0;  // mode = +28 (1), sans sortie ; retour ignoré (sub_9E6AFEF8, écrasé par le code 13 suivant)
    case 35: {  // réglages caméra (SET, sub_9E6A7E40) : +20 rappel (sub_9E6A7D78), +28..+119 structure de 92 o (exemplaire de flux
                // obj+1752+i·188). dashnui pose obj+2124 = 1 avant l'envoi et n'accepte plus d'écriture tant que le rappel ne l'a pas remis
                // à 0 : rappel cb(bloc, 0) obligatoire. +24 = valeur « effective » rangée en obj+1688 (sens ?, 0).
      uint32_t w[23];
      {
        std::lock_guard<std::mutex> l(s.state_mu);
        for (int i = 0; i < 23; ++i) w[i] = s.cam_settings[i] = R32(base, b + 28 + 4 * i);
      }
      W32(base, b + 24, 0);
      ColorCamSet(w);  // capteur réel ou luminosité du rejeu
      CallGuest(RT_KERNEL_STATE(), R32(base, b + 20), b, 0, "réglages caméra");  // le verrou de dashnui est relâché avant l'envoi
      return 0;
    }
    case 36: {  // relecture des réglages (GET, sub_9E6A8518 / sub_9E6A8088, Kinect Tuner) : la structure du code 35 en +28..+119
      uint32_t w[23];
      {
        std::lock_guard<std::mutex> l(s.state_mu);
        std::memcpy(w, s.cam_settings, sizeof(w));
      }
      ColorCamGet(w);  // valeurs en vigueur
      for (int i = 0; i < 23; ++i) W32(base, b + 28 + 4 * i, w[i]);
      return 0;
    }
    case 46: return 0;
    case 47: return 0;  // barrière après une commande de moteur : déjà terminée
    default: {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 8) RTLOG_INFO("[kinect] PsCam code {} inconnu : succès sans données", code);
      return 0;
    }
  }
}

// ---- DetroitDeviceRequest ---------------------------------------------------------------------------------------------------
// ---- sol connu, d'un processus au suivant ---------------------------------------------------------------------------------
// XAM garde le sol en mémoire (XamNuiCameraRememberFloor 818CA278 : accéléromètre 81C06860, plan du sol 81C06870, puis
// [81BE1F18] = 0) et TiltGetStatus (818CA638) le corrige de l'inclinaison courante. Sur console XAM reste résident d'un titre à
// l'autre ; ici chaque titre est un processus neuf, drapeau à 1, et le NUI du jeu redescend le moteur à -25 degrés pour chercher
// le sol. Les deux vecteurs et le drapeau sont donc repris du dernier processus depuis le démarrage de la machine (boot_id),
// l'équivalent de la console restée allumée : fermer puis rouvrir l'AppImage ne relance pas la recherche ; redémarrer la machine
// (capteur déplacé) la relance. Appelé par le GetStatus du moteur, que XAM demande AVANT de lire ces globales.
void CarryFloor(uint8_t* base) {
  constexpr uint32_t kUnknown = 0x81BE1F18, kFloor = 0x81C06860;  // 32 octets : accéléromètre puis sol
  uint32_t probe = 0, unknown = 0;
  // 818CA254 = « stw r11, 0x1F18(r10) » de la remise à zéro : une autre version de XAM n'a pas ces globales à ces adresses
  if (!SafeR32(base, 0x818CA254, &probe) || probe != 0x916A1F18u || !SafeR32(base, kUnknown, &unknown)) return;
  static std::mutex mu;
  std::lock_guard lock(mu);
  static const std::string boot = [] {  // vide (illisible) : rien n'est repris
    std::ifstream in("/proc/sys/kernel/random/boot_id");
    std::string id;
    std::getline(in, id);
    return id;
  }();
  static bool first = true, kept = false;
  static std::array<char, 32> last{};
  const fs::path file = dash::xamrt::DataRoot() / "kinect_floor.bin";
  std::error_code ec;
  if (first) {
    first = false;
    std::ifstream in(file, std::ios::binary);
    std::string line;
    if (unknown != 0 && std::getline(in, line) && !boot.empty() && line == boot && in.read(last.data(), last.size())) {
      std::memcpy(base + kFloor, last.data(), last.size());
      W32(base, kUnknown, 0);
      kept = true;
      RTLOG_INFO("[kinect] sol repris d'un titre précédent : le moteur n'a pas à le rechercher");
    }
    return;
  }
  if (unknown != 0) {  // XAM a oublié le sol (capteur retiré...) : le titre suivant non plus ne doit pas le reprendre
    if (kept) fs::remove(file, ec);
    kept = false;
    return;
  }
  if (kept && std::memcmp(last.data(), base + kFloor, last.size()) == 0) return;
  std::memcpy(last.data(), base + kFloor, last.size());
  const fs::path tmp = file.string() + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << boot << '\n';
    out.write(last.data(), last.size());
    if (!out) return;
  }
  fs::rename(tmp, file, ec);
  if (!ec && !kept) RTLOG_INFO("[kinect] sol connu : mémorisé jusqu'au redémarrage de la machine");
  kept = !ec;
}

uint32_t Detroit(uint8_t* base, uint32_t b) {
  const uint32_t code = R32(base, b + 8);
  Sensor& s = S();
  if (code == 0x0F0B10) {  // enregistrement du rappel d'état : +32 = pointeur vers un mot qui contient le rappel
    const uint32_t p = R32(base, b + 32);
    RegisterCallback(kDetroit, p ? R32(base, p) : 0);
    return 0;
  }
  if (!Present()) return kStatusNotConnected;
  const uint32_t ptr = R32(base, b + 32);  // tampon de données (lecture ou écriture selon le code)
  switch (code) {
    case 0x0F0300: return 0;  // réveil : sans effet
    case 0x0000D0:            // lecture d'un octet
      if (ptr) base[ptr] = 0;
      return 0;
    case 0x0110D0:  // octet d'état : bit 1 (ou 5) = appareil prêt (sub_819D98D8 : sinon XAM attend ; mesuré)
      if (ptr) base[ptr] = 0x02;
      return 0;
    case 0x0005D0:  // version du firmware du moteur : 4 mots, jamais plus ancienne que le paquet
      if (ptr) {
        W16(base, ptr, 1);
        W16(base, ptr + 2, 0);
        W16(base, ptr + 4, 0);
        W16(base, ptr + 6, 0);
      }
      return 0;
    case 0x050D0:  // paramètres (18 octets) : zéros
      if (ptr) std::memset(base + ptr, 0, 18);
      return 0;
    case 0x0770D4: {  // numéro de série : 32 octets, UTF-16 petit-boutiste, 12 caractères
      if (ptr) {
        std::memset(base + ptr, 0, 32);
        const std::string ser = SerialNumber12();
        for (size_t i = 0; i < ser.size() && i < 15; ++i) {
          base[ptr + 2 * i] = static_cast<uint8_t>(ser[i]);
          base[ptr + 2 * i + 1] = 0;
        }
      }
      return 0;
    }
    case 0x0F0410: {  // état du moteur : 65 octets (disposition établie dans XAM : voir work/notes/nui_calib.md §1)
      // sub_819F45C8 (NatalMotor_GetStatus) lit : neuf entiers 16 bits signés BE en +8..+24 (trois triplets x,y,z), un mot en +34
      // dont les 2 bits de poids faible (octet +37) sont les drapeaux de mouvement, un octet d'état en +38 ; le statut du bloc
      // (+12 du bloc de requête) doit rester 0. XamNuiCameraElevationGetAngle (818CAB80) en déduit l'angle : atan2(+24, +22) en
      // degrés + 0,5, tronqué (cas sans calibration d'accéléromètre) : le triplet +20/+22/+24 est donc l'accéléromètre (x, y, z),
      // y vertical à plat (mesuré : y = 823 ~ 1 g, z ~ 0). Les deux autres triplets reçoivent le même vecteur (usage non établi).
      if (!ptr) return 0;
      std::memset(base + ptr, 0, 65);
      int16_t ax = s.replay ? RP().accel[0] : 0, ay = s.replay ? RP().accel[1] : 819, az = s.replay ? RP().accel[2] : 0;  // rejeu : valeurs enregistrées
      uint8_t status = 0;
      double angle = 0;
#ifdef DASH_HAVE_LIBUSB
      dash::kinect::MotorState m;
      if (!s.replay && ReadMotor(&m)) {
        ax = m.accel_x;
        ay = m.accel_y;
        az = m.accel_z;
        status = m.status;
        angle = m.angle_deg;
      }
#endif
      if (TiltSim()) {  // moteur simulé : gravité tournée de l'angle demandé (angle XAM = atan2(z, y), mesuré sur le matériel : -14 deg -> z = -189)
        const double th = s.sim_tilt.load() * M_PI / 180.0;
        ax = 0;
        ay = static_cast<int16_t>(std::lround(819.0 * std::cos(th)));
        az = static_cast<int16_t>(std::lround(819.0 * std::sin(th)));
        angle = s.sim_tilt.load();
      }
      for (uint32_t off : {8u, 14u, 20u}) {
        W16(base, ptr + off, static_cast<uint16_t>(ax));
        W16(base, ptr + off + 2, static_cast<uint16_t>(ay));
        W16(base, ptr + off + 4, static_cast<uint16_t>(az));
      }
      // Octet d'état (+38) : XAM le range tel quel (table identité 0..9 relue en mémoire invitée à 0x81BE7A08, mesuré) dans
      // TiltGetStatus.état ; statut brut du moteur (0 arrêté, 1 butée, 4 en mouvement, 8 indéfini) [hypothèse : mêmes valeurs].
      // Drapeaux (+37, 2 bits) : mouvement (4) -> 1 [hypothèse].
      if (TiltSim()) status = 0;
      base[ptr + 37] = (status & 4) ? 1 : 0;
      base[ptr + 38] = status <= 9 ? status : 0;
      CarryFloor(base);
      static std::atomic<int> n{0};
      if (Trace() && n.fetch_add(1) < 3) {
        RTLOG_INFO("[kinect-trace] Detroit 0xF0410 : accel ({}, {}, {}) angle matériel {:.1f} statut {} ; table 0x81BE7A08 : {} ; vecteur 0x81C06860 : {}",
                    ax, ay, az, angle, status, Hex(base, 0x81BE7A08, 40), Hex(base, 0x81C06860, 32));
      }
      return 0;
    }
    case 0x033148:  // inclinaison : +24 = angle (degrés, entier 16 bits)
    case 0x03314C: {
      const int deg = std::clamp(static_cast<int>(static_cast<int16_t>(R16(base, b + 24))), -kMaxTiltDegrees, kMaxTiltDegrees);
      static std::atomic<int> nt{0};
      if (!TiltRelay()) {
        if (TiltSim()) s.sim_tilt = deg;
        if (nt.fetch_add(1) < 20)
          RTLOG_INFO("[kinect] moteur : inclinaison demandée {} degrés (code 0x{:X}) : journalisée, NON relayée (DASH_KINECT_TILT={})", deg, code,
                      TiltSim() ? "sim, angle simulé" : "0");
        return 0;
      }
#ifdef DASH_HAVE_LIBUSB
      if (s.host) {
        const bool ok = s.host->SetTilt(deg);
        RTLOG_INFO("[kinect] moteur : inclinaison demandée {} degrés (code 0x{:X}) -> matériel {}", deg, code, ok ? "ok" : "échec");
        // Vérification (Deck 5/12 : commande acceptée, aucun mouvement vu) : état relu 2,5 s plus tard (angle mesuré, statut).
        std::thread([deg] {
          std::this_thread::sleep_for(std::chrono::milliseconds(2500));
          dash::kinect::MotorState m;
          if (S().host && S().host->GetMotorState(&m))
            RTLOG_INFO("[kinect] moteur : 2,5 s après la demande de {} degrés : angle mesuré {:.1f}{}, statut {}, accéléromètre ({}, {}, {})", deg,
                        m.angle_deg, m.angle_known ? "" : " (accéléromètre ; moteur en mouvement)", m.status, m.accel_x, m.accel_y, m.accel_z);
          else
            RTLOG_INFO("[kinect] moteur : état illisible 2,5 s après la demande ({})", S().host ? S().host->LastError() : "pas d'hôte");
        }).detach();
        {
          std::lock_guard<std::mutex> l(s.state_mu);
          s.motor_cache.valid = false;
        }
      }
#endif
      return 0;
    }
    case 0x033040: {  // arrêt du mouvement
#ifdef DASH_HAVE_LIBUSB
      if (s.host && TiltRelay()) s.host->StopMotor();
#endif
      return 0;
    }
    case 0x0F0618: {  // LED : +24 = mode
      const uint32_t mode = R16(base, b + 24);
      // XAM (sub_819DCB60, seul émetteur) demande toujours le mode 3 une fois le capteur prêt ; sur la console la LED est alors
      // verte. Avec le micrologiciel d'origine du moteur (non rechargé ici), la valeur 3 de la requête 0x06 = jaune/orange (1 = vert,
      // convention libfreenect ; mesuré Deck 5/12 : LED orange). Correspondance [hypothèse] : 3 -> 1 ; DASH_KINECT_LED_RAW=1 : brut.
      static const bool raw = std::getenv("DASH_KINECT_LED_RAW") != nullptr;
      const int hw = raw ? static_cast<int>(mode) : mode == 3 ? 1 : static_cast<int>(mode);
      bool ok = true;
#ifdef DASH_HAVE_LIBUSB
      if (s.host) ok = s.host->SetLed(hw);
#endif
      std::lock_guard<std::mutex> l(s.state_mu);
      if (s.led_mode != mode) RTLOG_INFO("[kinect] LED : mode {} demandé par XAM -> valeur matérielle {} -> {}", mode, hw, ok ? "ok" : "échec");
      s.led_mode = mode;
      return 0;
    }
    case 0x0F0510: return 0;  // drapeaux de la caméra (XamNuiCameraSetFlags) : sans effet
    case 0x011148:            // réinitialisation du moteur (+24 = 8 ou 11) : jamais relayée
      RTLOG_INFO("[kinect] Detroit 0x011148 (réinitialisation, argument {}) : simulée", R16(base, b + 24));
      return 0;
    default: {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 12) RTLOG_INFO("[kinect] Detroit code 0x{:06X} inconnu : succès sans données", code);
      return 0;
    }
  }
}

// ---- McaDeviceRequest -------------------------------------------------------------------------------------------------------
uint32_t Mca(uint8_t* base, uint32_t b) {
  const uint32_t code = R32(base, b);
  Sensor& s = S();
  if (code == 24) {  // enregistrement du rappel d'état : +20
    RegisterCallback(kMca, R32(base, b + 20));
    return 0;
  }
  if (!Present()) return kStatusNotConnected;
  switch (code) {
    case 0: W32(base, b + 4, 4); return 0;      // état du pilote audio : 4 = micrologiciel chargé et démarré
    case 2: std::memset(base + b + 20, 0, 96); return 0;  // versions du micrologiciel audio : zéros
    case 8: FirmwarePage(base, b); return 0;    // page de firmware -> chargeur du 02ad
    case 9: FirmwareRun(base, b); return 0;     // lancement ; le compteur avance après la ré-énumération
    case 12: {                                  // rôle de la puce : XAM compare à « Audios » (0x81813340) avant chaque Mca 14
      std::memset(base + b + 20, 0, 80);
      std::memcpy(base + b + 20, "Audios", 6);
      return 0;
    }
    case 23: {
      std::lock_guard<std::mutex> l(s.state_mu);
      W32(base, b + 4, s.mca_counter);
      return 0;
    }
    case 26: W32(base, b + 20, 1); return 0;    // périphérique audio prêt
    case 30: return MicSubmit(b);               // trame du réseau de micros (asynchrone)
    case 33: {                                  // micro coupé pour la discussion (+4) : voir OnMicFrame
      const bool mute = R32(base, b + 4) != 0;
      if (MI().chat_mute.exchange(mute) != mute)
        RTLOG_INFO("[kinect] micro : discussion {} (Mca 33) ; la commande vocale garde les 4 micros", mute ? "coupée" : "rétablie");
      return 0;
    }
    case 32:  // statut du réseau de micros (XamVoiceGetMicArrayStatus = (+4≠0) | (+8≠0)<<1) : +4 = flux actif. Sans lui, la
              // calibration audio (Dash.NuiTroubleshooter.lex) affiche « Microphone not detected » (banc 6/12). +8 ? (0).
      W32(base, b + 4, MI().on.load() ? 1 : 0);
      W32(base, b + 8, 0);
      W32(base, b + 12, 0);
      return 0;
    default: {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 12) RTLOG_INFO("[kinect] Mca code {} : succès sans données", code);
      return 0;
    }
  }
}

}  // namespace

// ---- imports noyau ----------------------------------------------------------------------------------------------------------

namespace dash::kinect_hle {
bool SensorPresent() { return Present(); }

void AddNuiCallerRange(uint32_t lo, uint32_t hi) {
  if (g_nui_range_count < 4) g_nui_ranges[g_nui_range_count++] = {lo, hi};
}

// Clients MEC du pilote de rendu audio (XAudioRegisterRenderDriverMECClient({rappel, contexte}, &poignée)) : la console appelle chaque
// rappel à chaque trame de rendu (256 éch. à 48 kHz = 5,333 ms). dashnui (init sub_9E575B08) y inscrit sub_9E574E78, qui relève UNE
// tranche de micro (Mca 30) par appel et relance la requête : sans ces appels, 2 trames seulement (mesuré Deck 6/12). Fil invité
// « XAudio MEC » ; DASH_NUI_MEC=0 : aucun appel (comportement précédent).
namespace {
struct MecClient {
  std::atomic<uint32_t> cb{0}, ctx{0};
};
MecClient g_mec[4];
}  // namespace

uint32_t RegisterMecClient(uint32_t cb, uint32_t ctx) {
  if (const char* e = std::getenv("DASH_NUI_MEC"); e && *e == '0') return 1;
  int slot = -1;
  for (int i = 0; i < 4 && slot < 0; ++i) {
    uint32_t z = 0;
    if (g_mec[i].cb.compare_exchange_strong(z, cb)) slot = i;
  }
  if (slot < 0) return 0;
  g_mec[slot].ctx = ctx;
  RTLOG_INFO("[kinect] XAudio : client MEC {} enregistré (rappel 0x{:08X}, contexte 0x{:08X}) : appelé toutes les 5,333 ms", slot + 1, cb, ctx);
  static std::once_flag once;
  std::call_once(once, [] {
    auto* ks = RT_KERNEL_STATE();
    static runtime::system::object_ref<runtime::system::XHostThread> host;  // vit jusqu'à la fin du processus
    host = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [ks] {
      auto next = std::chrono::steady_clock::now();
      for (;;) {
        next += std::chrono::microseconds(5333);
        const auto now = std::chrono::steady_clock::now();
        if (next < now - std::chrono::milliseconds(50)) next = now;  // retard (machine chargée) : pas de rattrapage en rafale
        std::this_thread::sleep_until(next);
        std::lock_guard<std::timed_mutex> dispatch(g_dispatch);
        for (auto& c : g_mec)
          if (const uint32_t cb = c.cb.load()) CallGuest(ks, cb, c.ctx.load(), 0, "client MEC");
      }
      return 0;
    }));
    host->set_name("XAudio MEC");
    host->Create();
  });
  return static_cast<uint32_t>(slot + 1);
}

void UnregisterMecClient(uint32_t h) {
  if (h >= 1 && h <= 4) g_mec[h - 1].cb = 0;
}

// Bascule de titre : la console arrête le titre et avec lui ses rappels ; ici ils sont gardés côté hôte (clients MEC de dashnui,
// requêtes d'images en attente, rappels d'appareil). Ceux de XAM (hors des images déchargées) restent.
void ReleaseTitleRegistrations(uint8_t* base, const dash::titleswap::Owned& owned) {
  std::unique_lock<std::timed_mutex> dispatch(g_dispatch, std::chrono::seconds(2));
  if (!dispatch) RTLOG_WARN("[kinect] bascule : rappel du titre toujours en cours après 2 s");
  int mec = 0, images = 0, mics = 0, devices = 0;
  for (auto& c : g_mec)
    if (const uint32_t cb = c.cb.load(); cb && owned(cb)) {
      c.cb = 0;
      ++mec;
    }
  for (auto& c : S().cb)
    if (const uint32_t cb = c.addr.load(); cb && owned(cb)) {
      c.addr = 0;
      ++devices;
    }
  Streams& st = ST();
  std::lock_guard<std::mutex> l(st.mu);
  ++st.gen;
  for (int k = 0; k < 2; ++k) {
    images += static_cast<int>(std::erase_if(st.pend[k], [&](const StreamReq& r) { return owned(r.cb); }));
    st.want[k] = !st.pend[k].empty();
  }
  images += static_cast<int>(std::erase_if(st.done, [&](const StreamDone& d) { return owned(d.cb); }));
  mics = static_cast<int>(std::erase_if(MI().pend, [&](uint32_t b) { return owned(R32(base, b + 16)); }));
  RTLOG_INFO("[titre] Kinect : rappels du titre libérés : clients MEC {}, requêtes d'images {}, trames de micro {}, appareils {}", mec,
              images, mics, devices);
}

uint32_t RenderDriverTic() {
  static const auto t0 = std::chrono::steady_clock::now();
  const auto us = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
  return static_cast<uint32_t>(us * 3 / 16000);  // 1 par 5,333 ms
}

// Attend (au plus `timeout_ms`) que la machine d'état du capteur de XAM 13604 (0x81C2B2A4) atteigne l'état 12 (prêt). Sur la console
// le capteur est prêt bien avant le démarrage du Dashboard ; ici XAM met environ 5 s à y arriver (état 1 : attente du démarrage
// système, 3 s de temporisation à l'état 11) et le Dashboard interroge XamNuiGetDeviceStatus une seule fois, à son initialisation.
bool WaitXamReady(int timeout_ms) {
  if (!Present()) return false;
  const auto t0 = std::chrono::steady_clock::now();
  const uint8_t* base = RT_KERNEL_MEMORY()->virtual_membase();
  for (;;) {
    if (R32(base, 0x81C2B2A4u) == 12) return true;
    if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeout_ms)) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
}
}  // namespace dash::kinect_hle

// UsbdGetNatalHub() : poignée opaque non nulle quand le capteur est présent, 0 sinon.
RT_HOOK_RAW(__imp__UsbdGetNatalHub) {
  (void)base;
  if (!Present()) {
    ctx.r3.u64 = 0;
    return;
  }
  Sensor& s = S();
  if (!s.hub_handle) {
    MountPackage();
    s.hub_handle = RT_KERNEL_MEMORY()->SystemHeapAlloc(16);
  }
  ctx.r3.u64 = s.hub_handle;
}

// UsbdGetNatalHardwareVersion() : 1 (famille Detroit : Kinect 1414), 0 sans capteur.
RT_HOOK_RAW(__imp__UsbdGetNatalHardwareVersion) {
  (void)base;
  ctx.r3.u64 = Present() ? 1 : 0;
}

// UsbdGetRequiredDrivers() : masque des pilotes « Nomnil » à charger (autre accessoire) : aucun.
RT_HOOK_RAW(__imp__UsbdGetRequiredDrivers) {
  (void)base;
  ctx.r3.u64 = 0;
}

// UsbdResetDevice(hub) : jamais relayé au matériel.
RT_HOOK_RAW(__imp__UsbdResetDevice) {
  (void)base;
  RTLOG_INFO("[kinect] UsbdResetDevice(0x{:08X}) : ignoré", ctx.r3.u32);
  ctx.r3.u64 = 0;
}

// UsbdNatalHubRegisterNotificationCallback(cb) : cb(statut, arg2) ; 0 = arrivée, 0xC000009D = retrait.
RT_HOOK_RAW(__imp__UsbdNatalHubRegisterNotificationCallback) {
  (void)base;
  RegisterCallback(kHub, ctx.r3.u32);
  ctx.r3.u64 = 0;
}

RT_HOOK_RAW(__imp__PsCamDeviceRequest) {
  const uint32_t b = ctx.r3.u32;
  const uint32_t r = PsCam(base, b, static_cast<uint32_t>(ctx.lr));
  if (Trace()) RTLOG_INFO("[kinect-trace] PsCam code={} -> 0x{:08X} bloc: {}", R32(base, b), r, Hex(base, b, 56));
  ctx.r3.u64 = r;
}

// Remontée de la pile invitée par les chaînes de retour (adresse de retour sauvegardée en -8(SP de l'appelant)).
std::string GuestBacktrace(const uint8_t* base, uint32_t sp, int n) {
  std::string out = fmt::format(" (sp 0x{:08X})", sp);
  for (int i = 0; i < n; ++i) {
    uint32_t caller = 0, lr = 0;
    if (!SafeR32(base, sp, &caller) || caller <= sp || caller - sp > 0x100000u || !SafeR32(base, caller - 8, &lr)) break;
    out += fmt::format(" 0x{:08X}", lr);
    sp = caller;
  }
  return out;
}

RT_HOOK_RAW(__imp__DetroitDeviceRequest) {
  const uint32_t b = ctx.r3.u32;
  if (const uint32_t c = R32(base, b + 8); (c == 0x03314C || c == 0x033148) && !TiltRelay())
    RTLOG_INFO("[kinect] inclinaison : appelant lr 0x{:08X}, pile :{}", static_cast<uint32_t>(ctx.lr), GuestBacktrace(base, ctx.r1.u32, 10));
  const uint32_t r = Detroit(base, b);
  W32(base, b + 12, r);  // statut de la requête (XAM le relit ici quand r3 n'est pas utilisé)
  if (Trace())
    RTLOG_INFO("[kinect-trace] Detroit code=0x{:06X} -> 0x{:08X} bloc: {} tampon: {}", R32(base, b + 8), r, Hex(base, b, 40),
                R32(base, b + 32) ? Hex(base, R32(base, b + 32), 24) : std::string("-"));
  ctx.r3.u64 = r;
}

RT_HOOK_RAW(__imp__McaDeviceRequest) {
  const uint32_t b = ctx.r3.u32;
  const uint32_t r = Mca(base, b);
  if (Trace()) RTLOG_INFO("[kinect-trace] Mca code={} -> 0x{:08X} bloc: {}", R32(base, b), r, Hex(base, b, 48));
  ctx.r3.u64 = r;
}
