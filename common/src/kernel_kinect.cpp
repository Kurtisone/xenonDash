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
// Sans libusb à la compilation (DASH_HAVE_LIBUSB non défini) ou sans accès au matériel : « capteur absent ».

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <fmt/format.h>

#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/vfs.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/ppc/context.h>
#include <rex/ppc/function.h>
#include <rex/runtime.h>
#include <rex/system/function_dispatcher.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xthread.h>

#include "kernel_sdk_fn.h"
#ifdef DASH_HAVE_LIBUSB
#include "kinect/kinect_host.h"
#endif

namespace fs = std::filesystem;

namespace {

constexpr uint32_t kStatusNotConnected = 0xC000009Du;  // STATUS_DEVICE_NOT_CONNECTED : retrait / absent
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

bool EnvOff(const char* name) {
  const char* e = std::getenv(name);
  return e && (std::string_view(e) == "0" || std::string_view(e) == "off" || std::string_view(e) == "false");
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
};

struct Sensor {
#ifdef DASH_HAVE_LIBUSB
  dash::kinect::Host* host = nullptr;  // jamais détruit (libusb se referme avec le processus)
#endif
  bool started = false;
  std::atomic<bool> usable{false};  // matériel présent et utilisable au démarrage
  Cb cb[kDevCount];
  std::mutex mu;
  std::condition_variable cv;
  bool thread_started = false;
  std::atomic<bool> hot_dirty{false};
  uint32_t hub_handle = 0;  // pointeur invité opaque rendu par UsbdGetNatalHub

  // Mémorisation des commandes simulées.
  std::mutex state_mu;
  uint32_t depth_cal[12] = {0x3F800000u, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};  // calibration de profondeur (code 40), mots BE
  uint32_t mca_counter = 1;                                                 // compteur de chargements audio (code Mca 23)
  uint32_t led_mode = 0xFFFFFFFFu;
  int last_tilt = 1000;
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

void MountPackage() {
  static std::once_flag once;
  std::call_once(once, [] {
    const fs::path dir = PackageDir();
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::string versions =
        "cambridge=00.00.0000.00\r\naltair=00.00.0000.00\r\ndetroit=00.00.0000.00\r\npmc=00.00.0000.00\r\n";
    uint8_t audios[48] = {0x0D, 0xF0, 0x77, 0xCA};  // magic en petit-boutiste ; décalage, taille et suite = 0
    {
      std::ofstream f(dir / "fwversions.txt", std::ios::binary | std::ios::trunc);
      f.write(versions.data(), static_cast<std::streamsize>(versions.size()));
      std::ofstream a(dir / "audios.bin", std::ios::binary | std::ios::trunc);
      a.write(reinterpret_cast<const char*>(audios), sizeof(audios));
      if (!f || !a) {
        REXLOG_WARN("[kinect] paquet synthétique : écriture impossible dans {}", dir.string());
        return;
      }
    }
    auto* vfs = REX_KERNEL_FS();
    const std::string device = "\\Device\\NatalDevicePackage";
    auto dev = std::make_unique<rex::filesystem::HostPathDevice>(device, dir, true);
    if (!dev->Initialize() || !vfs->RegisterDevice(std::move(dev))) {
      REXLOG_WARN("[kinect] paquet synthétique : montage de {} impossible", dir.string());
      return;
    }
    vfs->RegisterSymbolicLink("NATALDEVICEPACKAGE:", device);
    REXLOG_INFO("[kinect] paquet NATALDEVICEPACKAGE: synthétique (versions 0, audios.bin vide) monté depuis {}", dir.string());
  });
}

// ---- matériel ------------------------------------------------------------------------------------------------------------
#ifdef DASH_HAVE_LIBUSB
using dash::kinect::Device;

bool DesiredPresent(Dev d) {
  Sensor& s = S();
  if (!s.host || !s.usable.load()) return false;
  switch (d) {
    case kHub:
    case kDetroit: return s.host->Info(Device::Motor).open;
    case kMca: return s.host->Info(Device::Audio).present;
    case kPsCam: return s.host->Info(Device::Camera).present;
    default: return false;
  }
}
#else
bool DesiredPresent(Dev) { return false; }
#endif

// Démarre le pilote hôte (une fois) et décide si le capteur est présent. Appelé par les premiers imports Usbd/PsCam.
void InitSensor() {
  static std::once_flag once;
  std::call_once(once, [] {
    Sensor& s = S();
    s.started = true;
    if (EnvOff("DASH_KINECT")) {
      REXLOG_INFO("[kinect] DASH_KINECT=0 : capteur absent (concentrateur nul)");
      return;
    }
#ifdef DASH_HAVE_LIBUSB
    s.host = new dash::kinect::Host;
    if (!s.host->Start()) {
      REXLOG_INFO("[kinect] libusb inutilisable ({}) : capteur absent", s.host->LastError());
      return;
    }
    s.host->SetHotplugCallback([](Device d, bool present) {
      const char* n = d == Device::Camera ? "caméra" : d == Device::Motor ? "moteur" : "audio";
      REXLOG_INFO("[kinect] USB : {} {}", n, present ? "branché" : "débranché");
      S().hot_dirty = true;
      S().cv.notify_all();
    });
    const auto motor = s.host->Info(Device::Motor);
    const auto cam = s.host->Info(Device::Camera);
    const auto aud = s.host->Info(Device::Audio);
    REXLOG_INFO("[kinect] énumération USB : moteur {}{}, caméra {}{} (bcd 0x{:04X}), audio {}{}",
                motor.present ? "présent" : "absent", motor.open ? " (ouvert)" : "", cam.present ? "présente" : "absente",
                cam.open ? " (ouverte)" : "", cam.bcd_device, aud.present ? "présent" : "absent", aud.open ? " (ouvert)" : "");
    if (motor.present && !motor.open) {
      REXLOG_WARN("[kinect] capteur détecté mais inutilisable : {}", motor.error.empty() ? "ouverture impossible" : motor.error);
    }
    if (motor.open) {
      s.usable = true;
      REXLOG_INFO("[kinect] capteur Kinect 1414 présent et utilisable (HLE noyau)");
    } else if (!motor.present) {
      REXLOG_INFO("[kinect] aucun capteur Kinect sur le bus USB : capteur absent");
    }
#else
    REXLOG_INFO("[kinect] compilé sans libusb : capteur absent");
#endif
  });
}

bool Present() {
  InitSensor();
  return S().usable.load();
}

// ---- appel des rappels d'état de XAM depuis un fil invité ---------------------------------------------------------------
void CallGuest(rex::system::KernelState* ks, uint32_t cb, uint32_t r3, uint32_t r4, const char* what) {
  auto* ts = rex::runtime::ThreadState::Get();
  if (!ts || !cb) return;
  uint8_t* base = ks->memory()->virtual_membase();
  PPCFunc* fn = ks->function_dispatcher()->GetFunction(cb);
  if (!fn) {
    REXLOG_WARN("[kinect] rappel {} 0x{:08X} : fonction absente", what, cb);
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
void WatchXamState(rex::system::KernelState* ks) {
  constexpr uint32_t kHubCallback13604 = 0x819DBBE8u, kStateAddr = 0x81C2B2A4u, kFlagsAddr = 0x81C2B2ACu;
  static uint32_t last_state = 0xFFFFFFFFu, last_flags = 0xFFFFFFFFu;
  if (S().cb[kHub].addr.load() != kHubCallback13604) return;
  uint8_t* base = ks->memory()->virtual_membase();
  const uint32_t st = R32(base, kStateAddr), fl = R32(base, kFlagsAddr);
  // État 1 (attente du démarrage système) : sub_819DAAE8 ne sort que si l'objet système (0x81BFAA24) n'a aucune application active
  // (+748 == 0) ou si la chaîne de mise à jour de XAM a passé sa 3e étape (XamUpdateChainPass3FromPass2, qui pose 0x81BFD1A0 = 1,
  // seul lecteur : cette machine d'état). Le Dashboard est lancé directement, sans cette chaîne : on pose le drapeau, comme à la
  // fin du démarrage d'une console sans mise à jour. Mesuré : sans cela l'état 1 dure indéfiniment (étape système == 5, +748 == 1).
  constexpr uint32_t kUpdateChainDoneFlag = 0x81BFD1A0u;
  if (st == 1 && R32(base, kUpdateChainDoneFlag) == 0) {
    static int ticks = 0;
    const uint32_t p = R32(base, 0x81BFAA24u);
    if (p && R32(base, p) == 5 && R32(base, p + 748) != 0 && ++ticks >= 10) {  // 1 s d'attente effective
      W32(base, kUpdateChainDoneFlag, 1);
      REXLOG_INFO("[kinect] XAM état 1 : démarrage système terminé sans chaîne de mise à jour : drapeau 0x{:08X} posé", kUpdateChainDoneFlag);
    }
  }
  if (Trace() && st <= 1) {  // diagnostic : conditions de sortie de l'état 1 (démarrage système : objet 0x81BFAA24, étape == 5)
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    if (now - last > std::chrono::seconds(5)) {
      last = now;
      const uint32_t p = R32(base, 0x81BFAA24u), g = R32(base, 0x81BFD1A0u);
      if (p)
        REXLOG_INFO("[kinect-trace] état {} : objet système 0x{:08X} étape={} +636={} +748={} ; global 0x81BFD1A0={}", st, p,
                    R32(base, p), R32(base, p + 636), R32(base, p + 748), g);
    }
  }
  if (st != last_state || ((fl ^ last_flags) & 0x2u)) {
    REXLOG_INFO("[kinect] XAM : machine d'état du capteur {} -> {} ; XamNuiIsDeviceReady = {} (drapeaux 0x{:08X})",
                last_state == 0xFFFFFFFFu ? std::string("?") : fmt::format("{}", last_state), st, (fl >> 1) & 1, fl);
    if (st == 12)  // état final : mots d'état lus par XamNuiGetDeviceStatus (0x81C2B2C8 = résultat de sub_819DB630, 0x81C07544 = dernier statut)
      REXLOG_INFO("[kinect] XAM état 12 atteint : statut capteur 0x81C2B2C8 = 0x{:08X} (signé {}), 0x81C07544 = 0x{:08X}", R32(base, 0x81C2B2C8u),
                  static_cast<int32_t>(R32(base, 0x81C2B2C8u)), R32(base, 0x81C07544u));
    last_state = st;
    last_flags = fl;
  }
}

void ArrivalLoop(rex::system::KernelState* ks) {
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
      if (want && !c.reported) {
        c.reported = true;
        REXLOG_INFO("[kinect] {} : arrivée annoncée à XAM (rappel 0x{:08X}, statut 0)", kDevName[d], cb);
        CallGuest(ks, cb, 0, 0, kDevName[d]);
      } else if (!want && c.reported) {
        if (!c.absent_timer) {
          c.absent_timer = true;
          c.absent_since = now;
        } else if (now - c.absent_since >= std::chrono::milliseconds(kRemovalDebounceMs)) {
          c.reported = false;
          c.absent_timer = false;
          REXLOG_INFO("[kinect] {} : retrait annoncé à XAM (rappel 0x{:08X}, statut 0xC000009D)", kDevName[d], cb);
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
  auto* ks = REX_KERNEL_STATE();
  static rex::system::object_ref<rex::system::XHostThread> host;  // vit jusqu'à la fin du processus
  host = rex::system::object_ref<rex::system::XHostThread>(new rex::system::XHostThread(ks, 256 * 1024, 0, [ks] {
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
  REXLOG_INFO("[kinect] {} : rappel d'état 0x{:08X} enregistré (capteur {})", kDevName[d], cb, present ? "présent" : "absent");
  Cb& c = s.cb[d];
  c.addr.store(cb);
  c.reported = false;  // un nouvel enregistrement redemande l'état courant
  if (present) {
    MountPackage();
    StartArrivalThread();
    s.cv.notify_all();
  }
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
      REXLOG_INFO("[kinect] PsCam firmware opcode {} (écriture/suppression de flash) : simulé, rien envoyé au capteur", op);
      break;
    default:
      REXLOG_INFO("[kinect] PsCam firmware opcode {} inconnu : succès sans données", op);
      break;
  }
  W32(base, b + 48, out_words);
  return st;
}

uint32_t PsCam(uint8_t* base, uint32_t b) {
  const uint32_t code = R32(base, b);
  Sensor& s = S();
  if (code == 45) {  // enregistrement du rappel d'état de la caméra
    RegisterCallback(kPsCam, R32(base, b + 24));
    return 0;
  }
  if (!Present()) return kStatusNotConnected;
  switch (code) {
    case 0:  // état de l'appareil : 8 = application en marche
      W32(base, b + 4, 8);
      return 0;
    case 13:  // version du firmware chargé : +16 u8, +17 u8, +18 u16, +20 u16 (jamais plus ancienne que le paquet : versions 0)
      base[b + 16] = 1;
      base[b + 17] = 0;
      W16(base, b + 18, 1);
      W16(base, b + 20, 0);
      return 0;
    case 19:
      return PsCamFirmwareCmd(base, b);
    case 20:  // GetParam(id, +24) -> valeur (+28) : 0 (ventilateur 2104 = arrêté)
      W32(base, b + 28, 0);
      return 0;
    case 21: return 0;  // activation
    case 34: {          // version matérielle : bcdDevice, octets échangés
      uint16_t bcd = 0x0107;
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
    case 46: return 0;
    case 47: return 0;  // barrière après une commande de moteur : déjà terminée
    default: {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 8) REXLOG_INFO("[kinect] PsCam code {} inconnu : succès sans données", code);
      return 0;
    }
  }
}

// ---- DetroitDeviceRequest ---------------------------------------------------------------------------------------------------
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
    case 0x0F0410: {  // état du moteur : 65 octets ; entiers 16 bits BE à partir de +8 (accéléromètre x,y,z en +14,+16,+18)
      if (!ptr) return 0;
      std::memset(base + ptr, 0, 65);
#ifdef DASH_HAVE_LIBUSB
      dash::kinect::MotorState m;
      if (ReadMotor(&m)) {
        W16(base, ptr + 14, static_cast<uint16_t>(m.accel_x));
        W16(base, ptr + 16, static_cast<uint16_t>(m.accel_y));
        W16(base, ptr + 18, static_cast<uint16_t>(m.accel_z));
        W16(base, ptr + 20, static_cast<uint16_t>((static_cast<uint8_t>(static_cast<int8_t>(m.angle_deg * 2)) << 8) | m.status));
      }
#endif
      return 0;
    }
    case 0x033148:  // inclinaison : +24 = angle (degrés, entier 16 bits)
    case 0x03314C: {
      const int deg = std::clamp(static_cast<int>(static_cast<int16_t>(R16(base, b + 24))), -kMaxTiltDegrees, kMaxTiltDegrees);
#ifdef DASH_HAVE_LIBUSB
      if (s.host) {
        const bool ok = s.host->SetTilt(deg);
        REXLOG_INFO("[kinect] moteur : inclinaison demandée {} degrés (code 0x{:X}) -> matériel {}", deg, code, ok ? "ok" : "échec");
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
      if (s.host) s.host->StopMotor();
#endif
      return 0;
    }
    case 0x0F0618: {  // LED : +24 = mode
      const uint32_t mode = R16(base, b + 24);
      bool ok = true;
#ifdef DASH_HAVE_LIBUSB
      if (s.host) ok = s.host->SetLed(static_cast<int>(mode));
#endif
      std::lock_guard<std::mutex> l(s.state_mu);
      if (s.led_mode != mode) REXLOG_INFO("[kinect] LED : mode {} demandé par XAM -> matériel {}", mode, ok ? "ok" : "échec");
      s.led_mode = mode;
      return 0;
    }
    case 0x0F0510: return 0;  // drapeaux de la caméra (XamNuiCameraSetFlags) : sans effet
    case 0x011148:            // réinitialisation du moteur (+24 = 8 ou 11) : jamais relayée
      REXLOG_INFO("[kinect] Detroit 0x011148 (réinitialisation, argument {}) : simulée", R16(base, b + 24));
      return 0;
    default: {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 12) REXLOG_INFO("[kinect] Detroit code 0x{:06X} inconnu : succès sans données", code);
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
    case 8: return 0;                           // morceau de firmware audio : jamais envoyé (audios.bin vide)
    case 9: {                                   // fin du chargement : le compteur de chargements augmente
      std::lock_guard<std::mutex> l(s.state_mu);
      s.mca_counter++;
      return 0;
    }
    case 23: {
      std::lock_guard<std::mutex> l(s.state_mu);
      W32(base, b + 4, s.mca_counter);
      return 0;
    }
    case 26: W32(base, b + 20, 1); return 0;    // périphérique audio prêt
    case 30:                                    // lecture audio du réseau de micros : pas de données
      return 0;
    case 32:
      W32(base, b + 4, 0);
      W32(base, b + 8, 0);
      W32(base, b + 12, 0);
      return 0;
    default: {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 12) REXLOG_INFO("[kinect] Mca code {} : succès sans données", code);
      return 0;
    }
  }
}

}  // namespace

// ---- imports noyau ----------------------------------------------------------------------------------------------------------

// UsbdGetNatalHub() : poignée opaque non nulle quand le capteur est présent, 0 sinon.
REX_HOOK_RAW(__imp__UsbdGetNatalHub) {
  (void)base;
  if (!Present()) {
    ctx.r3.u64 = 0;
    return;
  }
  Sensor& s = S();
  if (!s.hub_handle) {
    MountPackage();
    s.hub_handle = REX_KERNEL_MEMORY()->SystemHeapAlloc(16);
  }
  ctx.r3.u64 = s.hub_handle;
}

// UsbdGetNatalHardwareVersion() : 1 (famille Detroit : Kinect 1414), 0 sans capteur.
REX_HOOK_RAW(__imp__UsbdGetNatalHardwareVersion) {
  (void)base;
  ctx.r3.u64 = Present() ? 1 : 0;
}

// UsbdGetRequiredDrivers() : masque des pilotes « Nomnil » à charger (autre accessoire) : aucun.
REX_HOOK_RAW(__imp__UsbdGetRequiredDrivers) {
  (void)base;
  ctx.r3.u64 = 0;
}

// UsbdResetDevice(hub) : jamais relayé au matériel.
REX_HOOK_RAW(__imp__UsbdResetDevice) {
  (void)base;
  REXLOG_INFO("[kinect] UsbdResetDevice(0x{:08X}) : ignoré", ctx.r3.u32);
  ctx.r3.u64 = 0;
}

// UsbdNatalHubRegisterNotificationCallback(cb) : cb(statut, arg2) ; 0 = arrivée, 0xC000009D = retrait.
REX_HOOK_RAW(__imp__UsbdNatalHubRegisterNotificationCallback) {
  (void)base;
  RegisterCallback(kHub, ctx.r3.u32);
  ctx.r3.u64 = 0;
}

REX_HOOK_RAW(__imp__PsCamDeviceRequest) {
  const uint32_t b = ctx.r3.u32;
  const uint32_t r = PsCam(base, b);
  if (Trace()) REXLOG_INFO("[kinect-trace] PsCam code={} -> 0x{:08X} bloc: {}", R32(base, b), r, Hex(base, b, 56));
  ctx.r3.u64 = r;
}

REX_HOOK_RAW(__imp__DetroitDeviceRequest) {
  const uint32_t b = ctx.r3.u32;
  const uint32_t r = Detroit(base, b);
  W32(base, b + 12, r);  // statut de la requête (XAM le relit ici quand r3 n'est pas utilisé)
  if (Trace())
    REXLOG_INFO("[kinect-trace] Detroit code=0x{:06X} -> 0x{:08X} bloc: {} tampon: {}", R32(base, b + 8), r, Hex(base, b, 40),
                R32(base, b + 32) ? Hex(base, R32(base, b + 32), 24) : std::string("-"));
  ctx.r3.u64 = r;
}

REX_HOOK_RAW(__imp__McaDeviceRequest) {
  const uint32_t b = ctx.r3.u32;
  const uint32_t r = Mca(base, b);
  if (Trace()) REXLOG_INFO("[kinect-trace] Mca code={} -> 0x{:08X} bloc: {}", R32(base, b), r, Hex(base, b, 48));
  ctx.r3.u64 = r;
}
