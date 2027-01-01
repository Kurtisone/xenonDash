// kinect - pilote hôte Linux du capteur Kinect Xbox 360 (modèle 1414), via libusb.
//
// Protocole (connaissance publique du PrimeSense PS1080, tel que documenté par OpenKinect) :
//
// Commandes caméra, par transferts de contrôle sur le périphérique (sans interface réclamée) :
//   envoi    0x40, bRequest 0, wValue 0, wIndex 0, données = en-tête 8 octets + charge utile
//   réponse  0xC0, bRequest 0, lecture répétée (512 octets) jusqu'à ce que la longueur soit > 0
//   en-tête  uint16 magie ('G','M' à l'envoi, 'R','B' en réponse), uint16 longueur de la
//            charge utile en mots de 16 bits, uint16 opcode, uint16 numéro de séquence (« tag »)
//   opcodes  0x02 lecture de registre {reg}, 0x03 écriture {reg, valeur},
//            0x04 paramètres fixes (plan zéro à +94), 0x16 paramètre d'algorithme {id, format, résolution, i/s, décalage}
//            (id 0x40 registration : 2 + 116 octets, 29 int32 LE ; 0x41 marges ; 0x00 décalage constant). Toutes en LECTURE.
//
// Flux : interface 0 (réglage unique, observé sur la 1414), points d'accès isochrones 0x81 (vidéo) et 0x82
// (profondeur). Chaque paquet isochrone porte un en-tête de 12 octets :
//   'R','B', pad, drapeau, inconnu, séquence (8 bits), longueur utile (uint16), horodatage (uint32)
//   drapeau : 0x7n profondeur, 0x8n vidéo ; n = 1 début, 2 milieu, 5 fin d'image.
//
// Moteur (045e:02b0), transferts de contrôle :
//   0x40/0x31 inclinaison (wValue = demi-degrés signés), 0x40/0x06 LED (wValue = mode),
//   0xC0/0x32 état (10 octets : 2 d'en-tête, ax ay az en int16 gros-boutiste, angle int8 en
//   demi-degrés, statut).

#include "kinect_host.h"

#include <libusb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

namespace dash::kinect {

namespace {

constexpr uint16_t kVid = 0x045e;
constexpr uint16_t kPidCamera = 0x02ae;
constexpr uint16_t kPidMotor = 0x02b0;
constexpr uint16_t kPidAudio = 0x02ad;

constexpr uint8_t kEpVideo = 0x81;
constexpr uint8_t kEpDepth = 0x82;

// Registres du PS1080 (valeurs publiques d'OpenKinect ; non toutes vérifiées sur ce matériel).
constexpr uint16_t kRegVideoStart = 0x05;   // 1 démarre, 0 arrête
constexpr uint16_t kRegDepthStart = 0x06;   // 2 démarre, 0 arrête
constexpr uint16_t kRegVideoFormat = 0x0c;  // 0 = Bayer ; kVideoFormatIr = infrarouge
constexpr uint16_t kRegVideoRes = 0x0d;     // 1 = VGA
constexpr uint16_t kRegVideoFps = 0x0e;
constexpr uint16_t kRegDepthFormat = 0x12;  // 3 = 11 bits
constexpr uint16_t kRegDepthRes = 0x13;     // 1 = VGA ; 0 = QVGA (non garanti)
constexpr uint16_t kRegDepthFps = 0x14;
constexpr uint16_t kRegDepthMirror = 0x17;  // 0 = pas de miroir
constexpr uint16_t kRegProjectorCycle = 0x105;
constexpr uint16_t kVideoFormatIr = 0x05;   // à confirmer sur matériel

// Capteur d'image couleur (registres « CMOS », opcode 0x95). Sources : libfreenect src/flags.c (0x0106 bits 14 exposition auto, 7
// anti-scintillement auto, 1 balance des blancs auto ; 0x0009 largeur d'obturation = µs / 54,21 en Bayer, SHUTTER_WIDTH_TO_EXP_RGB de
// src/freenect_internal.h) ; Linux drivers/media/i2c/mt9m111.c (MT9M111/112/131, même plan page<<8|registre : 0x02F gain global,
// code < 64 brut, [64,128) bit 9 | g/2, [128,252] bits 10+9 | g/4 ; 32 = valeur par défaut du contrôle V4L2 = 1× ?).
constexpr uint16_t kCmosShutterWidth = 0x0009;
constexpr uint16_t kCmosGlobalGain = 0x002F;
constexpr uint16_t kCmosOperMode = 0x0106;
constexpr uint16_t kOpModeAutoExposure = 1u << 14;
constexpr uint16_t kOpModeAutoFlicker = 1u << 7;
constexpr double kShutterRowUs = 54.21;      // Bayer (mode vidéo utilisé)
constexpr double kMaxShutterMs = 1000.0 / 30.0;  // une période d'image à 30 i/s : au-delà le capteur rallongerait l'image ?
constexpr int kGainUnit = 32;                // code de gain pour 1× ?
constexpr int kGainCodeMax = 63 * 4;         // 7,875×

uint16_t EncodeGain(int g) {  // mt9m111_set_global_gain
  g = std::clamp(g, 1, kGainCodeMax);
  if (g >= 128) return static_cast<uint16_t>((1u << 10) | (1u << 9) | (g / 4));
  if (g >= 64) return static_cast<uint16_t>((1u << 9) | (g / 2));
  return static_cast<uint16_t>(g);
}
int DecodeGain(uint16_t v) {  // inverse d'EncodeGain (bits 9 et 10 : ×2 chacun)
  return (v & 0x7F) * ((v >> 10) & 1 ? 2 : 1) * ((v >> 9) & 1 ? 2 : 1);
}

constexpr size_t kHdrLen = 12;

std::string UsbErr(int r) { return libusb_strerror(static_cast<libusb_error>(r)); }

// Droits refusés : le nœud /dev/bus/usb/BBB/DDD appartient à root. Deux remèdes au choix : l'ACL temporaire posée par l'AppImage
// (tools/appimage/kinect_access.sh, XENONDASH_KINECT_ACCESS) ou la règle udev permanente. L'ouverture est retentée toutes les 2 s
// tant que le capteur est présent : une ACL posée pendant l'exécution suffit.
std::string OpenHint(int r, int bus = -1, int addr = -1) {
  std::string s = UsbErr(r);
  if (r == LIBUSB_ERROR_ACCESS) {
    char node[48] = "";
    if (bus >= 0) std::snprintf(node, sizeof(node), " (/dev/bus/usb/%03d/%03d)", bus, addr);
    s += std::string(node) +
         " : accès USB refusé ; lancer XenonDash par l'AppImage (ACL temporaire proposée, XENONDASH_KINECT_ACCESS=auto) "
         "ou règle udev permanente (AppImage --install-udev, ou tools/kinect/60-xenondash-kinect.rules puis "
         "udevadm control --reload && udevadm trigger)";
  }
  return s;
}

uint16_t Le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t Le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
void PutLe16(uint8_t* p, uint16_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
}

}  // namespace

void UnpackDepth11(const uint8_t* packed, size_t packed_len, uint16_t* out, size_t pixels) {
  auto byte = [&](size_t i) -> uint32_t { return i < packed_len ? packed[i] : 0; };
  for (size_t i = 0; i < pixels; ++i) {
    size_t bit = i * 11;
    size_t b = bit >> 3;
    unsigned shift = static_cast<unsigned>(bit & 7);
    uint32_t v = (byte(b) << 16) | (byte(b + 1) << 8) | byte(b + 2);
    out[i] = static_cast<uint16_t>((v >> (24 - 11 - shift)) & 0x7ff);
  }
}

// ---------------------------------------------------------------------------------------

struct Host::Impl {
  struct Slot {
    libusb_device_handle* h = nullptr;
    DeviceInfo info;
  };

  struct Stream {
    Impl* owner = nullptr;
    StreamKind kind = StreamKind::Depth;
    uint8_t ep = 0;
    uint8_t flag_type = 0;  // 7 profondeur, 8 vidéo
    std::vector<size_t> sizes;  // tailles d'image acceptées
    uint32_t width = 0, height = 0;
    bool running = false;
    std::atomic<bool> stopping{false};
    std::atomic<int> active{0};
    std::vector<libusb_transfer*> xfers;
    std::vector<std::vector<uint8_t>> bufs;
    // réassemblage (touché seulement par le fil d'événements)
    std::vector<uint8_t> acc;
    bool in_frame = false, bad = false;
    uint8_t last_seq = 0;
    uint32_t ts = 0;
    uint32_t lost = 0;
    std::atomic<uint32_t> n_pkts{0}, n_err{0}, n_magic{0};
    std::atomic<int> err_status{0};
    uint8_t last_hdr[12] = {};
    // résultats (sous mu)
    FramePtr last;
    StreamStats stats;
    FrameCallback cb;
  };

  libusb_context* ctx = nullptr;
  libusb_hotplug_callback_handle hp_handle = 0;
  bool hotplug = false;
  std::atomic<bool> run{false};
  std::atomic<bool> rescan_req{false};
  std::thread ev;
  std::thread::id ev_id;

  mutable std::mutex mu;       // état, images, callbacks
  std::condition_variable cv;
  std::mutex rescan_mu;
  std::mutex cmd_mu;           // sérialise les commandes PS1080
  std::mutex motor_mu;         // transfert moteur en cours : la poignée ne se ferme pas pendant
  uint16_t seq = 0;
  std::mutex color_mu;         // ApplyColorControl
  int opmode_saved = -1;       // 0x0106 d'origine (avant le premier réglage manuel), rétabli en automatique
  int shutter_saved = -1, gain_saved = -1;  // registres d'exposition d'avant le 1er réglage manuel
  std::mutex stream_mu;        // démarrage/arrêt des flux
  bool iface_claimed = false;

  Slot cam, motor, audio;
  HotplugCallback hp_cb;
  std::string last_error;
  Stream depth, video;

  // ---- audio (02ad) ----
  struct Audio {
    std::mutex cmd_mu;                 // chargeur : une commande à la fois
    bool boot_claimed = false;         // interface 0 du chargeur réclamée
    uint32_t tag = 1;
    std::vector<int> ifaces;           // interfaces réclamées pour le flux
    bool running = false;
    std::atomic<bool> stopping{false};
    std::atomic<int> active{0};
    std::vector<libusb_transfer*> xfers;
    std::vector<std::vector<uint8_t>> bufs;
    // entrée (fil d'événements)
    bool have = false;
    uint16_t win = 0;
    AudioFrame cur;
    // sortie (fil d'événements) : état continu de libfreenect (audio.c)
    uint16_t out_win = 0, weird = 0;
    uint8_t out_seq = 0, counter = 0, parity = 0;
    std::atomic<uint32_t> n_pkts{0}, n_err{0}, n_bad{0}, lost{0}, out_pkts{0};
    uint32_t frames = 0;               // sous mu
    AudioCallback cb;                  // sous mu
  } au;

  Slot& SlotOf(Device d) { return d == Device::Camera ? cam : (d == Device::Motor ? motor : audio); }
  const Slot& SlotOf(Device d) const {
    return d == Device::Camera ? cam : (d == Device::Motor ? motor : audio);
  }

  void SetError(const std::string& s) {
    std::lock_guard<std::mutex> l(mu);
    last_error = s;
  }

  // ---- énumération ----
  void DoRescan();
  void CloseSlot(Device d);
  void Loop();

  // ---- commandes ----
  libusb_device_handle* Handle(Device d) {
    std::lock_guard<std::mutex> l(mu);
    return SlotOf(d).h;
  }
  std::string OpenError(Device d) const {  // copie : DoRescan réécrit ce texte toutes les 2 s tant que l'ouverture échoue
    std::lock_guard<std::mutex> l(mu);
    return SlotOf(d).info.error;
  }
  bool Cmd(uint16_t op, const void* in, size_t in_len, void* out, size_t* out_len);
  bool WriteReg(uint16_t r, uint16_t v) {
    uint8_t p[4];
    PutLe16(p, r);
    PutLe16(p + 2, v);
    uint8_t rep[16];
    size_t n = sizeof(rep);
    return Cmd(0x03, p, 4, rep, &n);
  }

  // ---- flux ----
  bool StartStream(Stream& s, int which_mode);
  void StopStream(Stream& s);
  void StopStreamLocked(Stream& s);
  void WaitStopped(Stream& s);
  void ProcessPacket(Stream& s, const uint8_t* d, size_t n);
  void FinishFrame(Stream& s);
  static void LIBUSB_CALL IsoCb(libusb_transfer* t);
  static int LIBUSB_CALL HotplugCb(libusb_context*, libusb_device*, libusb_hotplug_event, void* ud);
  void ReleaseInterfaceIfIdle();

  bool MotorCtrl(uint8_t type, uint8_t req, uint16_t val, uint8_t* data, uint16_t len);

  // ---- audio ----
  bool AudioBoot(uint32_t cmd, uint32_t addr, const uint8_t* out, uint32_t out_len, uint8_t* in, uint32_t in_len,
                 bool need_reply);
  bool AudioFwRunning(libusb_device_handle* h) const;
  void StopAudioLocked();
  void ProcessAudio(const uint8_t* d, size_t n);
  void FillOut(uint8_t* p);
  static void LIBUSB_CALL AudioInCb(libusb_transfer* t);
  static void LIBUSB_CALL AudioOutCb(libusb_transfer* t);
};

// ---- énumération / hotplug -----------------------------------------------------------

int LIBUSB_CALL Host::Impl::HotplugCb(libusb_context*, libusb_device*, libusb_hotplug_event,
                                      void* ud) {
  static_cast<Impl*>(ud)->rescan_req = true;  // le travail se fait dans le fil d'événements
  return 0;
}

void Host::Impl::CloseSlot(Device d) {
  if (d == Device::Camera) {
    StopStream(depth);
    StopStream(video);
  }
  std::unique_lock<std::mutex> al(au.cmd_mu, std::defer_lock);  // tenu jusqu'à libusb_close : aucun transfert sur une poignée fermée
  if (d == Device::Audio) {
    {
      std::lock_guard<std::mutex> sl(stream_mu);
      StopAudioLocked();
    }
    al.lock();
    au.boot_claimed = false;  // la poignée part : l'interface réclamée avec elle
  }
  std::unique_lock<std::mutex> ml(motor_mu, std::defer_lock);
  if (d == Device::Motor) ml.lock();
  std::lock_guard<std::mutex> cl(cmd_mu);
  libusb_device_handle* h;
  {
    std::lock_guard<std::mutex> l(mu);
    h = SlotOf(d).h;
    SlotOf(d).h = nullptr;
    SlotOf(d).info.open = false;
  }
  if (h) libusb_close(h);
}

void Host::Impl::DoRescan() {
  std::lock_guard<std::mutex> rl(rescan_mu);
  libusb_device** list = nullptr;
  ssize_t n = libusb_get_device_list(ctx, &list);
  if (n < 0) {
    SetError("libusb_get_device_list : " + UsbErr(static_cast<int>(n)));
    return;
  }
  struct Seen {
    bool found = false;
    libusb_device* dev = nullptr;
    int bus = 0, addr = 0;
    uint16_t bcd = 0;
    uint8_t iserial = 0, iproduct = 0;
  } seen[3];
  for (ssize_t i = 0; i < n; ++i) {
    libusb_device_descriptor dd;
    if (libusb_get_device_descriptor(list[i], &dd) != 0 || dd.idVendor != kVid) continue;
    int idx = dd.idProduct == kPidCamera ? 0 : dd.idProduct == kPidMotor ? 1
              : dd.idProduct == kPidAudio ? 2 : -1;
    if (idx < 0 || seen[idx].found) continue;
    seen[idx] = {true, list[i], libusb_get_bus_number(list[i]), libusb_get_device_address(list[i]),
                 dd.bcdDevice, dd.iSerialNumber, dd.iProduct};
  }
  struct Notice {
    Device d;
    bool present;
  };
  std::vector<Notice> notices;
  const Device devs[3] = {Device::Camera, Device::Motor, Device::Audio};
  for (int i = 0; i < 3; ++i) {
    Device d = devs[i];
    bool was_present, same;
    {
      std::lock_guard<std::mutex> l(mu);
      Slot& sl = SlotOf(d);
      was_present = sl.info.present;
      same = seen[i].found && sl.info.bus == seen[i].bus && sl.info.address == seen[i].addr;
    }
    if (was_present && !same) {  // retrait (ou ré-énumération sous une autre adresse)
      CloseSlot(d);
      {
        std::lock_guard<std::mutex> l(mu);
        SlotOf(d).info = DeviceInfo{};
      }
      notices.push_back({d, false});
      was_present = false;
    }
    if (!seen[i].found) continue;
    bool need_open;
    {
      std::lock_guard<std::mutex> l(mu);
      Slot& sl = SlotOf(d);
      if (!was_present) {
        sl.info = DeviceInfo{};
        sl.info.present = true;
        sl.info.bus = seen[i].bus;
        sl.info.address = seen[i].addr;
        sl.info.bcd_device = seen[i].bcd;
        notices.push_back({d, true});
      }
      need_open = sl.h == nullptr;
    }
    if (!need_open) continue;
    libusb_device_handle* h = nullptr;
    int r = libusb_open(seen[i].dev, &h);
    if (r != 0) {
      std::lock_guard<std::mutex> l(mu);
      SlotOf(d).info.error = OpenHint(r, seen[i].bus, seen[i].addr);
      continue;
    }
    if (d == Device::Camera || d == Device::Audio) libusb_set_auto_detach_kernel_driver(h, 1);
    char buf[128] = {};
    std::string serial, product;
    if (seen[i].iserial &&
        libusb_get_string_descriptor_ascii(h, seen[i].iserial, reinterpret_cast<unsigned char*>(buf),
                                           sizeof(buf)) > 0)
      serial = buf;
    std::memset(buf, 0, sizeof(buf));
    if (seen[i].iproduct &&
        libusb_get_string_descriptor_ascii(h, seen[i].iproduct, reinterpret_cast<unsigned char*>(buf),
                                           sizeof(buf)) > 0)
      product = buf;
    std::lock_guard<std::mutex> l(mu);
    Slot& sl = SlotOf(d);
    sl.h = h;
    sl.info.open = true;
    sl.info.serial = serial;
    sl.info.product = product;
    sl.info.error.clear();
  }
  libusb_free_device_list(list, 1);
  HotplugCallback cb;
  {
    std::lock_guard<std::mutex> l(mu);
    cb = hp_cb;
  }
  if (cb)
    for (auto& nt : notices) cb(nt.d, nt.present);
}

void Host::Impl::Loop() {
  ev_id = std::this_thread::get_id();
  auto last_scan = std::chrono::steady_clock::now();
  while (run) {
    timeval tv{0, 100000};
    libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
    auto now = std::chrono::steady_clock::now();
    bool pending_open;
    {
      std::lock_guard<std::mutex> l(mu);
      pending_open = (cam.info.present && !cam.h) || (motor.info.present && !motor.h) ||
                     (audio.info.present && !audio.h);
    }
    // sondage de secours sans hotplug, ou nouvelle tentative d'ouverture (droits udev tardifs)
    auto period = std::chrono::seconds(hotplug ? 2 : 1);
    bool due = (!hotplug || pending_open) && now - last_scan >= period;
    if (rescan_req.exchange(false) || due) {
      last_scan = now;
      DoRescan();
    }
  }
}

// ---- commandes PS1080 ----------------------------------------------------------------------

bool Host::Impl::Cmd(uint16_t op, const void* in, size_t in_len, void* out, size_t* out_len) {
  std::lock_guard<std::mutex> cl(cmd_mu);
  libusb_device_handle* h = Handle(Device::Camera);
  if (!h) {
    SetError("caméra non ouverte");
    return false;
  }
  if (in_len & 1) {
    SetError("charge utile de commande de longueur impaire");
    return false;
  }
  std::vector<uint8_t> msg(8 + in_len);
  msg[0] = 'G';
  msg[1] = 'M';
  PutLe16(&msg[2], static_cast<uint16_t>(in_len / 2));
  PutLe16(&msg[4], op);
  uint16_t tag = ++seq;
  PutLe16(&msg[6], tag);
  if (in_len) std::memcpy(&msg[8], in, in_len);
  int r = libusb_control_transfer(h, 0x40, 0, 0, 0, msg.data(), static_cast<uint16_t>(msg.size()),
                                  1000);
  if (r != static_cast<int>(msg.size())) {
    char hex[8];
    std::snprintf(hex, sizeof(hex), "0x%02x", op);
    SetError(std::string("envoi de commande ") + hex + " : " + (r < 0 ? UsbErr(r) : "court"));
    return false;
  }
  uint8_t rep[512];
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
  for (;;) {
    r = libusb_control_transfer(h, 0xC0, 0, 0, 0, rep, sizeof(rep), 1000);
    if (r > 0) break;
    if (r < 0 && r != LIBUSB_ERROR_TIMEOUT) {
      SetError("lecture de réponse : " + UsbErr(r));
      return false;
    }
    if (std::chrono::steady_clock::now() > deadline) {
      SetError("pas de réponse à la commande (délai)");
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (r < 8 || rep[0] != 'R' || rep[1] != 'B') {
    SetError("réponse sans en-tête RB");
    return false;
  }
  if (Le16(rep + 4) != op || Le16(rep + 6) != tag) {
    SetError("réponse décalée (opcode ou séquence différents)");
    return false;
  }
  size_t plen = std::min<size_t>(static_cast<size_t>(Le16(rep + 2)) * 2, static_cast<size_t>(r - 8));
  if (out && out_len) {
    size_t n = std::min(plen, *out_len);
    std::memcpy(out, rep + 8, n);
    *out_len = n;
  } else if (out_len) {
    *out_len = plen;
  }
  return true;
}

// ---- flux isochrones -----------------------------------------------------------------------

void Host::Impl::ProcessPacket(Stream& s, const uint8_t* d, size_t n) {
  s.n_pkts++;
  std::memcpy(s.last_hdr, d, std::min<size_t>(n, 12));
  if (n < kHdrLen || d[0] != 'R' || d[1] != 'B') {
    s.n_magic++;
    return;
  }
  uint8_t flag = d[3], seqn = d[5];
  if ((flag >> 4) != s.flag_type) return;
  uint8_t phase = flag & 0x0f;
  size_t len = std::min<size_t>(Le16(d + 6), n - kHdrLen);
  if (phase == 1) {
    s.acc.clear();
    s.in_frame = true;
    s.bad = false;
    s.ts = Le32(d + 8);
    s.last_seq = seqn;
  } else {
    if (!s.in_frame) return;
    uint8_t expect = static_cast<uint8_t>(s.last_seq + 1);
    if (seqn != expect) {
      s.bad = true;
      s.lost += static_cast<uint8_t>(seqn - expect);
    }
    s.last_seq = seqn;
  }
  s.acc.insert(s.acc.end(), d + kHdrLen, d + kHdrLen + len);
  if (s.acc.size() > s.sizes.back() + 4096) s.bad = true;
  if (phase == 5) {
    s.in_frame = false;
    FinishFrame(s);
  }
}

void Host::Impl::FinishFrame(Stream& s) {
  bool size_ok = std::find(s.sizes.begin(), s.sizes.end(), s.acc.size()) != s.sizes.end();
  if (s.bad || !size_ok) {
    std::lock_guard<std::mutex> l(mu);
    s.stats.dropped++;
    s.stats.lost_packets = s.lost;
    if (!size_ok) s.stats.last_bad_size = static_cast<uint32_t>(s.acc.size());
    return;
  }
  auto f = std::make_shared<Frame>();
  f->kind = s.kind;
  f->width = s.width;
  f->height = s.kind == StreamKind::Depth ? s.height
                                          : static_cast<uint32_t>(s.acc.size() / s.width);
  f->timestamp = s.ts;
  f->lost_packets = s.lost;
  f->packed = s.acc;
  if (s.kind == StreamKind::Depth) {
    f->depth.resize(static_cast<size_t>(f->width) * f->height);
    UnpackDepth11(f->packed.data(), f->packed.size(), f->depth.data(), f->depth.size());
  }
  FrameCallback cb;
  {
    std::lock_guard<std::mutex> l(mu);
    f->index = ++s.stats.frames;
    s.stats.lost_packets = s.lost;
    s.last = f;
    cb = s.cb;
  }
  cv.notify_all();
  if (cb) cb(f);
}

void LIBUSB_CALL Host::Impl::IsoCb(libusb_transfer* t) {
  auto* s = static_cast<Stream*>(t->user_data);
  Impl* o = s->owner;
  if (t->status == LIBUSB_TRANSFER_CANCELLED || t->status == LIBUSB_TRANSFER_NO_DEVICE) {
    s->active--;
    return;
  }
  const uint8_t* p = t->buffer;
  for (int i = 0; i < t->num_iso_packets; ++i) {
    auto& pd = t->iso_packet_desc[i];
    if (pd.status == LIBUSB_TRANSFER_COMPLETED) {
      if (pd.actual_length > 0) o->ProcessPacket(*s, p, pd.actual_length);
    } else {
      s->n_err++;
      s->err_status = pd.status;
    }
    p += pd.length;
  }
  if (s->stopping || libusb_submit_transfer(t) != 0) s->active--;
}

bool Host::Impl::StartStream(Stream& s, int mode) {
  std::lock_guard<std::mutex> sl(stream_mu);
  libusb_device_handle* h = Handle(Device::Camera);
  if (!h) {
    SetError("caméra non ouverte : " + OpenError(Device::Camera));
    return false;
  }
  if (s.running) return true;
  const bool is_depth = &s == &depth;
  s.owner = this;
  s.kind = is_depth ? StreamKind::Depth : (mode == 1 ? StreamKind::Infrared : StreamKind::Color);
  s.ep = is_depth ? kEpDepth : kEpVideo;
  s.flag_type = is_depth ? 7 : 8;
  if (is_depth) {
    s.width = mode == 1 ? 320 : 640;
    s.height = mode == 1 ? 240 : 480;
    s.sizes = {static_cast<size_t>(s.width) * s.height * 11 / 8};
  } else {
    s.width = 640;
    s.height = 480;
    s.sizes = mode == 1 ? std::vector<size_t>{307200, 312320} : std::vector<size_t>{307200};
  }
  if (!iface_claimed) {
    int r = libusb_claim_interface(h, 0);
    if (r != 0) {
      SetError("claim_interface : " + OpenHint(r));
      return false;
    }
    // Le descripteur de la 1414 n'a qu'un réglage (0) portant déjà les deux points d'accès
    // isochrones ; pas de set_interface_alt_setting.
    iface_claimed = true;
  }
  libusb_device* dev = libusb_get_device(h);
  int pkt = libusb_get_max_iso_packet_size(dev, s.ep);
  if (pkt <= 0) pkt = is_depth ? 1760 : 1920;

  s.acc.clear();
  s.in_frame = s.bad = false;
  s.lost = 0;
  s.n_pkts = s.n_err = s.n_magic = 0;
  s.err_status = 0;
  {
    std::lock_guard<std::mutex> l(mu);
    s.stats = StreamStats{};
    s.last.reset();
  }
  constexpr int kXfers = 16, kPkts = 16;
  s.stopping = false;
  s.active = 0;
  s.bufs.assign(kXfers, std::vector<uint8_t>(static_cast<size_t>(pkt) * kPkts));
  s.xfers.assign(kXfers, nullptr);
  for (int i = 0; i < kXfers; ++i) {
    libusb_transfer* t = libusb_alloc_transfer(kPkts);
    libusb_fill_iso_transfer(t, h, s.ep, s.bufs[i].data(), static_cast<int>(s.bufs[i].size()), kPkts,
                             &Impl::IsoCb, &s, 1000);
    libusb_set_iso_packet_lengths(t, static_cast<unsigned>(pkt));
    s.xfers[i] = t;
  }
  s.running = true;  // doit précéder la configuration : StopStream s'appuie dessus

  bool ok;
  if (is_depth) {
    ok = WriteReg(kRegProjectorCycle, 0) && WriteReg(kRegDepthStart, 0) &&
         WriteReg(kRegDepthFormat, 3) && WriteReg(kRegDepthRes, mode == 1 ? 0 : 1) &&
         WriteReg(kRegDepthFps, 30) && WriteReg(kRegDepthMirror, 0) &&
         WriteReg(kRegDepthStart, 2);
  } else {
    ok = WriteReg(kRegVideoStart, 0) && WriteReg(kRegVideoRes, 1) && WriteReg(kRegVideoFps, 30) &&
         WriteReg(kRegVideoFormat, mode == 1 ? kVideoFormatIr : 0) && WriteReg(kRegVideoStart, 1);
  }
  if (ok) {
    for (auto* t : s.xfers) {
      s.active++;
      int r = libusb_submit_transfer(t);
      if (r != 0) {
        s.active--;
        SetError("submit_transfer : " + UsbErr(r));
        ok = false;
        break;
      }
    }
  }
  if (!ok) {
    StopStreamLocked(s);
    return false;
  }
  return true;
}

void Host::Impl::WaitStopped(Stream& s) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (s.active > 0 && std::chrono::steady_clock::now() < deadline) {
    if (std::this_thread::get_id() == ev_id) {
      timeval tv{0, 10000};
      libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
}

void Host::Impl::ReleaseInterfaceIfIdle() {
  if (!iface_claimed || depth.running || video.running) return;
  libusb_device_handle* h = Handle(Device::Camera);
  if (h) libusb_release_interface(h, 0);
  iface_claimed = false;
}

void Host::Impl::StopStreamLocked(Stream& s) {
  if (!s.running) return;
  s.stopping = true;
  if (Handle(Device::Camera)) WriteReg(&s == &depth ? kRegDepthStart : kRegVideoStart, 0);
  for (auto* t : s.xfers) libusb_cancel_transfer(t);
  WaitStopped(s);
  if (s.active == 0) {
    for (auto*& t : s.xfers) {
      libusb_free_transfer(t);
      t = nullptr;
    }
    s.xfers.clear();
    s.bufs.clear();
  }  // sinon : fuite volontaire plutôt que libération d'un transfert encore vivant
  s.running = false;
  ReleaseInterfaceIfIdle();
}

void Host::Impl::StopStream(Stream& s) {
  std::lock_guard<std::mutex> sl(stream_mu);
  StopStreamLocked(s);
}

bool Host::Impl::MotorCtrl(uint8_t type, uint8_t req, uint16_t val, uint8_t* data, uint16_t len) {
  std::lock_guard<std::mutex> ml(motor_mu);
  libusb_device_handle* h = Handle(Device::Motor);
  if (!h) {
    SetError("moteur non ouvert : " + OpenError(Device::Motor));
    return false;
  }
  int r = libusb_control_transfer(h, type, req, val, 0, data, len, 1000);
  if (r < 0) {
    SetError("transfert moteur : " + UsbErr(r));
    return false;
  }
  return true;
}

// ---- audio (045e:02ad) ---------------------------------------------------------------------
// Protocole d'après libfreenect (loader.c, audio.c ; Apache 2.0 / GPL v2, faits seulement) : chargeur en ROM sur l'interface 0,
// bulk 0x01 (commandes et données) / 0x81 (réponses) ; firmware actif = au moins 2 interfaces, flux isochrones IN 0x82 (524 o)
// et OUT 0x02 (76 o).

namespace {
constexpr uint32_t kAudioCmdMagic = 0x06022009u, kAudioRepMagic = 0x0A6FE000u, kAudioInMagic = 0x80000080u;
constexpr uint8_t kAudioEpCmd = 0x01, kAudioEpRep = 0x81, kAudioEpIn = 0x82, kAudioEpOut = 0x02;
constexpr int kAudioInPkt = 524, kAudioOutPkt = 76, kAudioXfers = 16, kAudioPkts = 16;

void PutLe32(uint8_t* p, uint32_t v) {
  for (int i = 0; i < 4; ++i) p[i] = static_cast<uint8_t>(v >> (8 * i));
}

// Interface et réglage portant le point d'accès `ep` dans la configuration active.
bool FindEndpoint(libusb_device* dev, uint8_t ep, int* iface, int* alt) {
  libusb_config_descriptor* c = nullptr;
  if (libusb_get_active_config_descriptor(dev, &c) != 0 || !c) return false;
  bool found = false;
  for (int i = 0; i < c->bNumInterfaces && !found; ++i)
    for (int a = 0; a < c->interface[i].num_altsetting && !found; ++a) {
      const libusb_interface_descriptor& d = c->interface[i].altsetting[a];
      for (int e = 0; e < d.bNumEndpoints; ++e)
        if (d.endpoint[e].bEndpointAddress == ep) {
          *iface = d.bInterfaceNumber;
          *alt = d.bAlternateSetting;
          found = true;
          break;
        }
    }
  libusb_free_config_descriptor(c);
  return found;
}
}  // namespace

bool Host::Impl::AudioFwRunning(libusb_device_handle* h) const {
  if (!h) return false;
  libusb_config_descriptor* c = nullptr;
  if (libusb_get_active_config_descriptor(libusb_get_device(h), &c) != 0 || !c) return false;
  const bool r = c->bNumInterfaces >= 2;
  libusb_free_config_descriptor(c);
  return r;
}

// Une commande du chargeur : en-tête 24 o, données éventuelles (out), lecture éventuelle (in), puis réponse 12 o.
bool Host::Impl::AudioBoot(uint32_t cmd, uint32_t addr, const uint8_t* out, uint32_t out_len, uint8_t* in, uint32_t in_len,
                           bool need_reply) {
  std::lock_guard<std::mutex> al(au.cmd_mu);
  libusb_device_handle* h = Handle(Device::Audio);
  if (!h) {
    SetError("audio non ouvert");
    return false;
  }
  if (!au.boot_claimed) {
    const int r = libusb_claim_interface(h, 0);
    if (r != 0) {
      SetError("audio : claim_interface(0) : " + OpenHint(r));
      return false;
    }
    au.boot_claimed = true;
  }
  const uint32_t tag = au.tag++;
  uint8_t hdr[24];
  PutLe32(hdr, kAudioCmdMagic);
  PutLe32(hdr + 4, tag);
  PutLe32(hdr + 8, out ? out_len : in_len);
  PutLe32(hdr + 12, cmd);
  PutLe32(hdr + 16, addr);
  PutLe32(hdr + 20, 0);
  int tx = 0;
  int r = libusb_bulk_transfer(h, kAudioEpCmd, hdr, sizeof(hdr), &tx, 2000);
  if (r != 0 || tx != 24) {
    SetError("audio : commande " + std::to_string(cmd) + " : " + (r ? UsbErr(r) : std::string("courte")));
    return false;
  }
  if (out && out_len) {
    r = libusb_bulk_transfer(h, kAudioEpCmd, const_cast<uint8_t*>(out), static_cast<int>(out_len), &tx, 4000);
    if (r != 0 || tx != static_cast<int>(out_len)) {
      SetError("audio : données de la commande " + std::to_string(cmd) + " : " + (r ? UsbErr(r) : std::string("courtes")));
      return false;
    }
  }
  if (in && in_len) {
    r = libusb_bulk_transfer(h, kAudioEpRep, in, static_cast<int>(in_len), &tx, 2000);
    if (r != 0) {
      SetError("audio : lecture de la commande " + std::to_string(cmd) + " : " + UsbErr(r));
      return false;
    }
  }
  uint8_t rep[512];
  r = libusb_bulk_transfer(h, kAudioEpRep, rep, sizeof(rep), &tx, need_reply ? 2000 : 300);
  if (r != 0 || tx < 12) {
    if (!need_reply) return true;  // exécution : le périphérique peut partir avant de répondre
    SetError("audio : réponse à la commande " + std::to_string(cmd) + " : " + (r ? UsbErr(r) : std::string("courte")));
    return false;
  }
  if (Le32(rep) != kAudioRepMagic || Le32(rep + 4) != tag) {
    SetError("audio : réponse inattendue à la commande " + std::to_string(cmd));
    return false;
  }
  return true;  // statut (rep+8) non nul : avertissement seulement (libfreenect)
}

// Paquet de sortie (référence du haut-parleur, nulle) : {u16 fenêtre, u8 séquence, u8 horodatage, 72 o d'échantillons}.
// Cycle de 128 paquets, sous-fenêtres de 43/43/42 (parité 0/1/2), fenêtre +1 à chaque sous-fenêtre (libfreenect, audio.c).
void Host::Impl::FillOut(uint8_t* p) {
  std::memset(p, 0, kAudioOutPkt);
  PutLe16(p, au.out_win);
  p[2] = au.out_seq;
  auto nib = [](uint16_t v, int k) { return static_cast<uint8_t>((v >> (4 * k)) & 0xF); };
  uint8_t b3 = 0x01;
  if (au.counter < 4)
    b3 = static_cast<uint8_t>((nib(au.weird, au.counter) << 4) | 0x05);
  else if (au.parity == 0 && au.counter < 8)
    b3 = static_cast<uint8_t>((nib(static_cast<uint16_t>(au.weird + 23), au.counter - 4) << 4) | 0x05);
  p[3] = b3;
  au.out_seq++;
  au.counter++;
  au.weird = static_cast<uint16_t>(au.weird + (au.parity == 1 ? 6 : 5));
  if (au.out_seq == 0x80) au.out_seq = 0;
  if (au.out_seq == 0x00 || au.out_seq == 0x2b || au.out_seq == 0x56) {
    au.counter = 0;
    au.out_win++;
    if (++au.parity == 3) au.parity = 0;
  }
  au.out_pkts++;
}

void Host::Impl::ProcessAudio(const uint8_t* d, size_t n) {
  if (n == 60) return;  // signalisation
  au.n_pkts++;
  if (n != static_cast<size_t>(kAudioInPkt) || Le32(d) != kAudioInMagic) {
    au.n_bad++;
    return;
  }
  const uint16_t ch = Le16(d + 4), win = Le16(d + 8);
  if (!au.have) {
    au.have = true;
    au.win = win;
    au.cur = AudioFrame{};
  } else if (win != au.win) {
    const uint16_t diff = static_cast<uint16_t>(win - au.win);
    if (diff > 3) au.lost += (diff - 3) / 3;
    au.cur.window = au.win;
    AudioCallback cb;
    {
      std::lock_guard<std::mutex> l(mu);
      au.cur.index = ++au.frames;
      cb = au.cb;
    }
    if (cb) cb(au.cur);
    au.win = win;
    au.cur.channels = 0;
  }
  const uint8_t* smp = d + 12;
  if (ch == 1) {
    for (int i = 0; i < 256; ++i) au.cur.cancelled[i] = static_cast<int16_t>(Le16(smp + 2 * i));
  } else if (ch >= 2 && ch <= 9) {
    int32_t* dst = au.cur.mic[(ch - 2) / 2] + ((ch & 1) ? 128 : 0);
    for (int i = 0; i < 128; ++i) dst[i] = static_cast<int32_t>(Le32(smp + 4 * i));
  } else {
    au.n_bad++;
    return;
  }
  au.cur.channels = static_cast<uint16_t>(au.cur.channels | (1u << ch));
}

void LIBUSB_CALL Host::Impl::AudioInCb(libusb_transfer* t) {
  Impl* o = static_cast<Impl*>(t->user_data);
  if (t->status == LIBUSB_TRANSFER_CANCELLED || t->status == LIBUSB_TRANSFER_NO_DEVICE) {
    o->au.active--;
    return;
  }
  const uint8_t* p = t->buffer;
  for (int i = 0; i < t->num_iso_packets; ++i) {
    auto& pd = t->iso_packet_desc[i];
    if (pd.status == LIBUSB_TRANSFER_COMPLETED) {
      if (pd.actual_length > 0) o->ProcessAudio(p, pd.actual_length);
    } else {
      o->au.n_err++;
    }
    p += pd.length;
  }
  if (o->au.stopping || libusb_submit_transfer(t) != 0) o->au.active--;
}

void LIBUSB_CALL Host::Impl::AudioOutCb(libusb_transfer* t) {
  Impl* o = static_cast<Impl*>(t->user_data);
  if (t->status == LIBUSB_TRANSFER_CANCELLED || t->status == LIBUSB_TRANSFER_NO_DEVICE || o->au.stopping) {
    o->au.active--;
    return;
  }
  for (int i = 0; i < t->num_iso_packets; ++i) o->FillOut(t->buffer + i * kAudioOutPkt);
  if (libusb_submit_transfer(t) != 0) o->au.active--;
}

void Host::Impl::StopAudioLocked() {
  if (!au.running) return;
  au.stopping = true;
  for (auto* t : au.xfers) libusb_cancel_transfer(t);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (au.active > 0 && std::chrono::steady_clock::now() < deadline) {
    if (std::this_thread::get_id() == ev_id) {
      timeval tv{0, 10000};
      libusb_handle_events_timeout_completed(ctx, &tv, nullptr);
    } else {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  if (au.active == 0) {
    for (auto*& t : au.xfers) libusb_free_transfer(t);
    au.xfers.clear();
    au.bufs.clear();
  }  // sinon : fuite volontaire plutôt que libération d'un transfert encore vivant
  if (libusb_device_handle* h = Handle(Device::Audio))
    for (int i : au.ifaces) libusb_release_interface(h, i);
  au.ifaces.clear();
  au.running = false;
}

// ---- API publique --------------------------------------------------------------------------

Host::Host() : impl_(std::make_unique<Impl>()) {}
Host::~Host() { Stop(); }

bool Host::Start() {
  Impl& o = *impl_;
  if (o.ctx) return true;
  int r = libusb_init(&o.ctx);
  if (r != 0) {
    o.ctx = nullptr;
    o.SetError("libusb_init : " + UsbErr(r));
    return false;
  }
  o.hotplug = libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG) != 0;
  if (o.hotplug) {
    r = libusb_hotplug_register_callback(
        o.ctx, static_cast<libusb_hotplug_event>(LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED |
                                                 LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT),
        LIBUSB_HOTPLUG_NO_FLAGS, kVid, LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY,
        &Impl::HotplugCb, &o, &o.hp_handle);
    if (r != 0) o.hotplug = false;
  }
  o.DoRescan();
  o.run = true;
  o.ev = std::thread([&o] { o.Loop(); });
  return true;
}

void Host::Stop() {
  Impl& o = *impl_;
  if (!o.ctx) return;
  StopStreams();
  o.run = false;
  if (o.ev.joinable()) o.ev.join();
  o.ev_id = std::this_thread::get_id();  // l'arrêt des flux restants pompe les événements ici
  for (Device d : {Device::Camera, Device::Motor, Device::Audio}) o.CloseSlot(d);
  if (o.hotplug) libusb_hotplug_deregister_callback(o.ctx, o.hp_handle);
  libusb_exit(o.ctx);
  o.ctx = nullptr;
}

void Host::Rescan() {
  if (impl_->ctx) impl_->DoRescan();
}

void Host::SetHotplugCallback(HotplugCallback cb) {
  std::lock_guard<std::mutex> l(impl_->mu);
  impl_->hp_cb = std::move(cb);
}

bool Host::HotplugNative() const { return impl_->hotplug; }

DeviceInfo Host::Info(Device d) const {
  std::lock_guard<std::mutex> l(impl_->mu);
  return impl_->SlotOf(d).info;
}

bool Host::Command(uint16_t opcode, const void* in, size_t in_len, void* out, size_t* out_len) {
  return impl_->Cmd(opcode, in, in_len, out, out_len);
}

bool Host::ReadRegister(uint16_t reg, uint16_t* value) {
  uint8_t p[2];
  PutLe16(p, reg);
  uint8_t rep[16];
  size_t n = sizeof(rep);
  if (!impl_->Cmd(0x02, p, 2, rep, &n)) return false;
  // la réponse est {reg, valeur} ; on tolère une réponse réduite à la seule valeur
  if (value) *value = n >= 4 ? Le16(rep + 2) : (n >= 2 ? Le16(rep) : 0);
  return n >= 2;
}

bool Host::WriteRegister(uint16_t reg, uint16_t value) { return impl_->WriteReg(reg, value); }

bool Host::ReadCmosRegister(uint16_t reg, uint16_t* value) {
  uint8_t p[6];
  PutLe16(p, 1);
  PutLe16(p + 2, static_cast<uint16_t>(reg & 0x7FFF));
  PutLe16(p + 4, 0);
  uint8_t rep[16];
  size_t n = sizeof(rep);
  if (!impl_->Cmd(0x95, p, 6, rep, &n) || n < 6) return false;
  if (value) *value = Le16(rep + 4);
  return true;
}

bool Host::WriteCmosRegister(uint16_t reg, uint16_t value) {
  uint8_t p[6];
  PutLe16(p, 1);
  PutLe16(p + 2, static_cast<uint16_t>(reg | 0x8000));
  PutLe16(p + 4, value);
  uint8_t rep[16];
  size_t n = sizeof(rep);
  return impl_->Cmd(0x95, p, 6, rep, &n);
}

bool Host::ReadColorControl(ColorControl* out) {
  uint16_t mode = 0, sw = 0, gain = 0;
  if (!ReadCmosRegister(kCmosOperMode, &mode) || !ReadCmosRegister(kCmosShutterWidth, &sw) ||
      !ReadCmosRegister(kCmosGlobalGain, &gain))
    return false;
  if (out) {
    out->manual = !(mode & kOpModeAutoExposure);
    out->exposure_ms = sw * kShutterRowUs / 1000.0;
    out->gain = static_cast<double>(DecodeGain(gain)) / kGainUnit;
  }
  return true;
}

bool Host::ApplyColorControl(const ColorControl& want, ColorControl* applied) {
  std::lock_guard<std::mutex> l(impl_->color_mu);
  uint16_t mode = 0;
  if (!ReadCmosRegister(kCmosOperMode, &mode)) return false;
  if (impl_->opmode_saved < 0) impl_->opmode_saved = mode;
  bool ok = true;
  if (!want.manual) {
    // Valeurs d'avant le 1er réglage manuel réécrites tant que l'automatique est coupée : elle repart de là.
    if (impl_->shutter_saved >= 0) ok = WriteCmosRegister(kCmosShutterWidth, static_cast<uint16_t>(impl_->shutter_saved)) && ok;
    if (impl_->gain_saved >= 0) ok = WriteCmosRegister(kCmosGlobalGain, static_cast<uint16_t>(impl_->gain_saved)) && ok;
    impl_->shutter_saved = impl_->gain_saved = -1;
    const uint16_t auto_bits = static_cast<uint16_t>(impl_->opmode_saved & (kOpModeAutoExposure | kOpModeAutoFlicker));
    const uint16_t m = static_cast<uint16_t>((mode & ~(kOpModeAutoExposure | kOpModeAutoFlicker)) | auto_bits);
    if (m != mode) ok = WriteCmosRegister(kCmosOperMode, m) && ok;
  } else {
    if (impl_->shutter_saved < 0) {
      uint16_t sw0 = 0, gain0 = 0;
      if (!ReadCmosRegister(kCmosShutterWidth, &sw0) || !ReadCmosRegister(kCmosGlobalGain, &gain0)) return false;
      impl_->shutter_saved = sw0;
      impl_->gain_saved = gain0;
    }
    const uint16_t m = static_cast<uint16_t>(mode & ~(kOpModeAutoExposure | kOpModeAutoFlicker));
    if (m != mode) ok = WriteCmosRegister(kCmosOperMode, m);
    // Temps borné à une période d'image ; le reste du produit gain × temps passe au gain (borné au gain maximal).
    double exp_ms = std::max(want.exposure_ms, kShutterRowUs / 1000.0);
    double gain = want.gain;
    if (exp_ms > kMaxShutterMs) {
      gain *= exp_ms / kMaxShutterMs;
      exp_ms = kMaxShutterMs;
    }
    const auto sw = static_cast<uint16_t>(std::clamp(std::lround(exp_ms * 1000.0 / kShutterRowUs), 1L, 0xFFFFL));
    const int g = static_cast<int>(std::lround(std::max(gain, 0.0) * kGainUnit));
    ok = WriteCmosRegister(kCmosShutterWidth, sw) && ok;
    ok = WriteCmosRegister(kCmosGlobalGain, EncodeGain(g)) && ok;
  }
  if (applied && !ReadColorControl(applied)) return false;
  return ok;
}
bool Host::EnsureColorAutoExposure(std::string* state) {
  std::lock_guard<std::mutex> l(impl_->color_mu);
  uint16_t mode = 0, sw = 0, gain = 0;
  if (!ReadCmosRegister(kCmosOperMode, &mode) || !ReadCmosRegister(kCmosShutterWidth, &sw) ||
      !ReadCmosRegister(kCmosGlobalGain, &gain))
    return false;
  const uint16_t want = static_cast<uint16_t>(mode | kOpModeAutoExposure | kOpModeAutoFlicker);
  const bool ok = want == mode || WriteCmosRegister(kCmosOperMode, want);
  if (state) {
    char buf[160];
    std::snprintf(buf, sizeof(buf), "mode 0x%04X%s, obturateur 0x%04X (%.1f ms), gain 0x%04X (%.2fx)", mode,
                  want == mode ? "" : ok ? " (automatique coupée, rétablie)" : " (automatique coupée, rétablissement en échec)", sw,
                  sw * kShutterRowUs / 1000.0, gain, static_cast<double>(DecodeGain(gain)) / kGainUnit);
    *state = buf;
  }
  return ok;
}

// Registration (OpenKinect : opcode 0x16, id 0x40, résolution 1 = VGA, 30 i/s) : réponse de 118 octets attendue.
bool Host::FetchRegInfoRaw(std::vector<uint8_t>* out) { return FetchAlgorithmParam(0x40, 1, 30, out) && out->size() >= 118; }
bool Host::FetchAlgorithmParam(uint16_t id, uint16_t resolution, uint16_t fps, std::vector<uint8_t>* out) {
  uint8_t p[10];
  PutLe16(p, id);
  PutLe16(p + 2, 0);
  PutLe16(p + 4, resolution);
  PutLe16(p + 6, fps);
  PutLe16(p + 8, 0);
  std::vector<uint8_t> buf(512);
  size_t n = buf.size();
  if (!impl_->Cmd(0x16, p, sizeof(p), buf.data(), &n)) return false;
  buf.resize(n);
  *out = std::move(buf);
  return true;
}
// Paramètres fixes : opcode 0x04, cinq mots nuls (comme le noyau, kernel_kinect.cpp Cal) ; les quatre valeurs utiles finissent à 110.
bool Host::FetchZeroPlaneRaw(std::vector<uint8_t>* out) {
  const uint8_t zero[10] = {};
  std::vector<uint8_t> buf(512);
  size_t n = buf.size();
  if (!impl_->Cmd(0x04, zero, sizeof(zero), buf.data(), &n)) return false;
  buf.resize(n);
  *out = std::move(buf);
  if (n >= 110) return true;
  impl_->SetError("paramètres fixes : réponse courte (" + std::to_string(n) + " octets)");
  return false;
}

bool Host::StartDepth(DepthMode m) {
  return impl_->StartStream(impl_->depth, m == DepthMode::Qvga320x240 ? 1 : 0);
}
bool Host::StartVideo(VideoMode m) {
  return impl_->StartStream(impl_->video, m == VideoMode::InfraredVga ? 1 : 0);
}
void Host::StopDepth() { impl_->StopStream(impl_->depth); }
void Host::StopVideo() { impl_->StopStream(impl_->video); }
void Host::StopStreams() {
  StopDepth();
  StopVideo();
}
bool Host::DepthRunning() const { return impl_->depth.running; }
bool Host::VideoRunning() const { return impl_->video.running; }

void Host::SetDepthCallback(FrameCallback cb) {
  std::lock_guard<std::mutex> l(impl_->mu);
  impl_->depth.cb = std::move(cb);
}
void Host::SetVideoCallback(FrameCallback cb) {
  std::lock_guard<std::mutex> l(impl_->mu);
  impl_->video.cb = std::move(cb);
}
FramePtr Host::LastDepth() const {
  std::lock_guard<std::mutex> l(impl_->mu);
  return impl_->depth.last;
}
FramePtr Host::LastVideo() const {
  std::lock_guard<std::mutex> l(impl_->mu);
  return impl_->video.last;
}
static StreamStats Snapshot(std::mutex& mu, Host::Impl::Stream& s) {
  std::lock_guard<std::mutex> l(mu);
  StreamStats st = s.stats;
  st.iso_packets = s.n_pkts;
  st.iso_errors = s.n_err;
  st.bad_magic = s.n_magic;
  st.last_iso_status = s.err_status;
  std::memcpy(st.last_header, s.last_hdr, 12);
  return st;
}
StreamStats Host::DepthStats() const { return Snapshot(impl_->mu, impl_->depth); }
StreamStats Host::VideoStats() const { return Snapshot(impl_->mu, impl_->video); }

static FramePtr WaitFor(Host::Impl& o, std::mutex& mu, std::condition_variable& cv, FramePtr* last,
                        uint32_t after, int timeout_ms) {
  std::unique_lock<std::mutex> l(mu);
  cv.wait_for(l, std::chrono::milliseconds(timeout_ms),
              [&] { return *last && (*last)->index > after; });
  (void)o;
  return (*last && (*last)->index > after) ? *last : nullptr;
}
FramePtr Host::WaitDepth(uint32_t after, int timeout_ms) {
  return WaitFor(*impl_, impl_->mu, impl_->cv, &impl_->depth.last, after, timeout_ms);
}
FramePtr Host::WaitVideo(uint32_t after, int timeout_ms) {
  return WaitFor(*impl_, impl_->mu, impl_->cv, &impl_->video.last, after, timeout_ms);
}

bool Host::SetTilt(int degrees) {
  degrees = std::clamp(degrees, -31, 31);
  return impl_->MotorCtrl(0x40, 0x31, static_cast<uint16_t>(static_cast<int16_t>(degrees * 2)),
                          nullptr, 0);
}

bool Host::StopMotor() {
  MotorState st;
  if (!GetMotorState(&st)) return false;
  return impl_->MotorCtrl(0x40, 0x31,
                          static_cast<uint16_t>(static_cast<int16_t>(std::lround(st.angle_deg * 2))),
                          nullptr, 0);
}

bool Host::GetMotorState(MotorState* s) {
  uint8_t b[10] = {};
  int r;
  {
    std::lock_guard<std::mutex> ml(impl_->motor_mu);
    libusb_device_handle* h = impl_->Handle(Device::Motor);
    if (!h) {
      impl_->SetError("moteur non ouvert : " + impl_->OpenError(Device::Motor));
      return false;
    }
    r = libusb_control_transfer(h, 0xC0, 0x32, 0, 0, b, sizeof(b), 1000);
  }
  if (r < 10) {
    impl_->SetError("état du moteur : " + (r < 0 ? UsbErr(r) : std::string("réponse courte")));
    return false;
  }
  auto be16 = [&](int i) { return static_cast<int16_t>((b[i] << 8) | b[i + 1]); };
  MotorState m;
  m.valid = true;
  m.accel_x = be16(2);
  m.accel_y = be16(4);
  m.accel_z = be16(6);
  // Octet d'angle : demi-degrés signés, ±27° au plus (±54) ; 0x80 (= -64°) = inconnu, rendu pendant le mouvement (Deck 5/12 : -64.0
  // statut 4, 2,5 s après une demande de -25°). Remplacé par l'angle de l'accéléromètre, convention de XAM (atan2(z, y), degrés).
  m.angle_known = b[8] != 0x80;
  m.angle_deg = m.angle_known ? static_cast<int8_t>(b[8]) / 2.0 : std::atan2(double(m.accel_z), double(m.accel_y)) * 180.0 / M_PI;
  m.status = b[9];
  if (s) *s = m;
  return true;
}

bool Host::SetLed(int mode) {
  if (mode < 0 || mode > 6) return false;
  return impl_->MotorCtrl(0x40, 0x06, static_cast<uint16_t>(mode), nullptr, 0);
}

bool Host::AudioFirmwareRunning() const { return impl_->AudioFwRunning(impl_->Handle(Device::Audio)); }

bool Host::AudioBootVersion(std::string* out) {
  uint8_t buf[0x60] = {};
  if (!impl_->AudioBoot(0, 0x15, nullptr, 0, buf, sizeof(buf), true)) return false;
  if (out) out->assign(reinterpret_cast<const char*>(buf), strnlen(reinterpret_cast<const char*>(buf), sizeof(buf)));
  return true;
}

bool Host::AudioWritePage(uint32_t addr, const uint8_t* data, size_t n) {
  if (!data || n == 0 || n > 0x4000) return false;
  return impl_->AudioBoot(3, addr, data, static_cast<uint32_t>(n), nullptr, 0, true);
}

bool Host::AudioExecute(uint32_t entry) {
  const bool ok = impl_->AudioBoot(4, entry, nullptr, 0, nullptr, 0, false);
  std::lock_guard<std::mutex> al(impl_->au.cmd_mu);
  impl_->au.boot_claimed = false;  // ré-énumération : nouvelle poignée
  return ok;
}

bool Host::WaitAudioFirmware(int timeout_ms) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  for (;;) {
    Rescan();
    if (impl_->AudioFwRunning(impl_->Handle(Device::Audio))) return true;
    if (std::chrono::steady_clock::now() > end) return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
  }
}

bool Host::StartAudio() {
  Impl& o = *impl_;
  std::lock_guard<std::mutex> sl(o.stream_mu);
  if (o.au.running) return true;
  libusb_device_handle* h = o.Handle(Device::Audio);
  if (!h || !o.AudioFwRunning(h)) {
    o.SetError("audio : firmware non actif");
    return false;
  }
  auto release = [&] {
    for (int i : o.au.ifaces) libusb_release_interface(h, i);
    o.au.ifaces.clear();
  };
  libusb_device* dev = libusb_get_device(h);
  for (uint8_t ep : {kAudioEpIn, kAudioEpOut}) {
    int iface = -1, alt = 0;
    if (!FindEndpoint(dev, ep, &iface, &alt)) {
      o.SetError("audio : point d'accès " + std::to_string(ep) + " absent du descripteur");
      release();
      return false;
    }
    if (std::find(o.au.ifaces.begin(), o.au.ifaces.end(), iface) == o.au.ifaces.end()) {
      const int r = libusb_claim_interface(h, iface);
      if (r != 0) {
        o.SetError("audio : claim_interface(" + std::to_string(iface) + ") : " + OpenHint(r));
        release();
        return false;
      }
      o.au.ifaces.push_back(iface);
      if (alt != 0) libusb_set_interface_alt_setting(h, iface, alt);
    }
  }
  o.au.have = false;
  o.au.out_win = o.au.weird = 0;
  o.au.out_seq = o.au.counter = o.au.parity = 0;
  o.au.n_pkts = o.au.n_err = o.au.n_bad = o.au.lost = o.au.out_pkts = 0;
  {
    std::lock_guard<std::mutex> l(o.mu);
    o.au.frames = 0;
  }
  o.au.stopping = false;
  o.au.active = 0;
  o.au.bufs.clear();
  o.au.xfers.clear();
  o.au.bufs.reserve(2 * kAudioXfers);
  for (int k = 0; k < 2 * kAudioXfers; ++k) {
    const bool in = k < kAudioXfers;
    const int pkt = in ? kAudioInPkt : kAudioOutPkt;
    o.au.bufs.emplace_back(static_cast<size_t>(pkt) * kAudioPkts);
    libusb_transfer* t = libusb_alloc_transfer(kAudioPkts);
    libusb_fill_iso_transfer(t, h, in ? kAudioEpIn : kAudioEpOut, o.au.bufs.back().data(), pkt * kAudioPkts, kAudioPkts,
                             in ? &Impl::AudioInCb : &Impl::AudioOutCb, &o, 1000);
    libusb_set_iso_packet_lengths(t, static_cast<unsigned>(pkt));
    if (!in)
      for (int i = 0; i < kAudioPkts; ++i) o.FillOut(o.au.bufs.back().data() + i * pkt);
    o.au.xfers.push_back(t);
  }
  o.au.running = true;
  for (auto* t : o.au.xfers) {
    o.au.active++;
    const int r = libusb_submit_transfer(t);
    if (r != 0) {
      o.au.active--;
      o.SetError("audio : submit_transfer : " + UsbErr(r));
      o.StopAudioLocked();
      return false;
    }
  }
  return true;
}

void Host::StopAudio() {
  std::lock_guard<std::mutex> sl(impl_->stream_mu);
  impl_->StopAudioLocked();
}

bool Host::AudioRunning() const {
  std::lock_guard<std::mutex> sl(impl_->stream_mu);
  return impl_->au.running;
}

void Host::SetAudioCallback(AudioCallback cb) {
  std::lock_guard<std::mutex> l(impl_->mu);
  impl_->au.cb = std::move(cb);
}

AudioStats Host::GetAudioStats() const {
  const Impl& o = *impl_;
  AudioStats st;
  {
    std::lock_guard<std::mutex> l(o.mu);
    st.frames = o.au.frames;
  }
  st.iso_packets = o.au.n_pkts;
  st.iso_errors = o.au.n_err;
  st.bad_packets = o.au.n_bad;
  st.lost_windows = o.au.lost;
  st.out_packets = o.au.out_pkts;
  return st;
}

std::string Host::LastError() const {
  std::lock_guard<std::mutex> l(impl_->mu);
  return impl_->last_error;
}

}  // namespace dash::kinect
