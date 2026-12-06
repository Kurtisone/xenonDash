// kinect_probe - outil de test du pilote hôte Kinect (common/src/kinect/kinect_host.cpp).
//
//   kinect_probe info
//   kinect_probe depth out.pgm      une image de profondeur (PGM 16 bits, valeurs x32)
//   kinect_probe color out.ppm      une image couleur (dématriçage simple)
//   kinect_probe tilt <degrés>      inclinaison, puis retour LED verte
//   kinect_probe led <0..6>
//   kinect_probe accel
//   kinect_probe calib              écrit les données de registration brutes (.bin)
//   kinect_probe audio [s] [f.wav]  micros : firmware chargé si besoin (audios.bin de l'utilisateur), flux s secondes (3),
//                                   trames/s, erreurs, niveaux ; f.wav : 16 kHz, 5 voies int16 (traité, micros 1..4)
//   kinect_probe check              bilan : périphériques, profondeur 2 s, moteur, micros 3 s ; code 0 si tout va bien
//
// Les noms de sortie sans « / » vont dans $KINECT_PROBE_OUT (sinon le dossier courant). Firmware audio : $KINECT_AUDIOS_BIN,
// sinon la copie faite par le Dashboard (${DASH_XAM_STATE:-${XDG_DATA_HOME:-~/.local/share}/xenondash/xam}/natal/audios.bin).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>
#include <mutex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "kinect_host.h"

using namespace dash::kinect;

namespace {

std::string OutPath(const char* name) {
  std::string s = name;
  if (s.find('/') != std::string::npos) return s;
  const char* d = std::getenv("KINECT_PROBE_OUT");
  return d && *d ? std::string(d) + "/" + s : s;
}

std::string AudiosBinPath() {
  if (const char* e = std::getenv("KINECT_AUDIOS_BIN"); e && *e) return e;
  if (const char* e = std::getenv("DASH_XAM_STATE"); e && *e) return std::string(e) + "/natal/audios.bin";
  if (const char* x = std::getenv("XDG_DATA_HOME"); x && *x) return std::string(x) + "/xenondash/xam/natal/audios.bin";
  const char* home = std::getenv("HOME");
  return std::string(home ? home : ".") + "/.local/share/xenondash/xam/natal/audios.bin";
}

uint32_t Le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | static_cast<uint32_t>(p[3]) << 24; }

// Firmware des micros : déjà actif, sinon envoyé au chargeur (pages de 0x4000 depuis l'offset 0, en-tête compris, comme XAM).
bool EnsureAudioFirmware(Host& h) {
  if (h.AudioFirmwareRunning()) {
    std::printf("audio : firmware déjà actif\n");
    return true;
  }
  const std::string path = AudiosBinPath();
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> fw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (fw.size() < 48 || Le32(fw.data()) != 0xCA77F00Du || Le32(fw.data() + 0x10) != fw.size()) {
    std::printf("audio : %s absent ou invalide (lancer le Dashboard une fois avec le Kinect : il en fait la copie)\n", path.c_str());
    return false;
  }
  const uint32_t base = Le32(fw.data() + 0x0C), entry = Le32(fw.data() + 0x14);
  std::string v;
  h.AudioBootVersion(&v);
  std::printf("audio : chargeur en ROM (« %s ») ; envoi de %zu o à 0x%08X\n", v.c_str(), fw.size(), base);
  for (size_t off = 0; off < fw.size(); off += 0x4000) {
    const size_t n = std::min<size_t>(0x4000, fw.size() - off);
    if (!h.AudioWritePage(base + static_cast<uint32_t>(off), fw.data() + off, n)) return false;
  }
  if (!h.AudioExecute(entry)) return false;
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  const auto t0 = std::chrono::steady_clock::now();
  if (!h.WaitAudioFirmware(10000)) return false;
  std::printf("audio : firmware actif après %.1f s\n",
              std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() + 0.5);
  return true;
}

double Dbfs(double rms) { return rms > 0 ? 20.0 * std::log10(rms) : -200.0; }

// Flux des micros pendant `secs` : trames, erreurs, niveaux RMS/crête (dBFS) ; WAV facultatif. Vrai si des trames arrivent.
bool AudioTest(Host& h, double secs, const char* wav) {
  if (!EnsureAudioFirmware(h)) {
    std::printf("audio : ÉCHEC firmware (%s)\n", h.LastError().c_str());
    return false;
  }
  std::mutex mu;
  std::vector<AudioFrame> frames;
  frames.reserve(static_cast<size_t>(secs * 70));
  h.SetAudioCallback([&](const AudioFrame& f) {
    std::lock_guard<std::mutex> l(mu);
    frames.push_back(f);
  });
  if (!h.StartAudio()) {
    std::printf("audio : ÉCHEC démarrage du flux (%s)\n", h.LastError().c_str());
    return false;
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(static_cast<int>(secs * 1000)));
  h.StopAudio();
  h.SetAudioCallback(nullptr);
  const AudioStats st = h.GetAudioStats();
  std::lock_guard<std::mutex> l(mu);
  std::printf("audio : %zu trames en %.1f s (%.1f/s, 62,5 attendues), %u paquets IN, %u erreurs, %u rejetés, %u fenêtres perdues\n",
              frames.size(), secs, frames.size() / secs, st.iso_packets, st.iso_errors, st.bad_packets, st.lost_windows);
  if (frames.empty()) return false;
  double sum[5] = {}, peak[5] = {};
  uint32_t partial = 0;
  for (const auto& f : frames) {
    if ((f.channels & 0x3FE) != 0x3FE) partial++;
    for (int i = 0; i < 256; ++i) {
      const double c = f.cancelled[i] / 32768.0;
      sum[0] += c * c;
      peak[0] = std::max(peak[0], std::fabs(c));
      for (int m = 0; m < 4; ++m) {
        const double v = f.mic[m][i] / 2147483648.0;
        sum[m + 1] += v * v;
        peak[m + 1] = std::max(peak[m + 1], std::fabs(v));
      }
    }
  }
  const double n = frames.size() * 256.0;
  const char* names[5] = {"traité ", "micro 1", "micro 2", "micro 3", "micro 4"};
  for (int c = 0; c < 5; ++c)
    std::printf("  %s : RMS %6.1f dBFS, crête %6.1f dBFS\n", names[c], Dbfs(std::sqrt(sum[c] / n)), Dbfs(peak[c]));
  if (partial) std::printf("  %u trames incomplètes (canaux manquants)\n", partial);
  if (wav) {
    const std::string path = OutPath(wav);
    std::ofstream o(path, std::ios::binary);
    const uint32_t data = static_cast<uint32_t>(frames.size() * 256 * 5 * 2);
    auto u32 = [&](uint32_t v) { o.write(reinterpret_cast<const char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { o.write(reinterpret_cast<const char*>(&v), 2); };
    o.write("RIFF", 4); u32(36 + data); o.write("WAVEfmt ", 8); u32(16); u16(1); u16(5); u32(16000); u32(16000 * 10); u16(10); u16(16);
    o.write("data", 4); u32(data);
    for (const auto& f : frames)
      for (int i = 0; i < 256; ++i) {
        u16(static_cast<uint16_t>(f.cancelled[i]));
        for (int m = 0; m < 4; ++m) u16(static_cast<uint16_t>(f.mic[m][i] >> 16));
      }
    std::printf("écrit %s\n", path.c_str());
  }
  return frames.size() / secs > 40;
}

void PrintDev(const char* label, const DeviceInfo& i) {
  if (!i.present) {
    std::printf("%-7s absent\n", label);
    return;
  }
  std::printf("%-7s bus %d adresse %d  bcdDevice %04x  série \"%s\"  produit \"%s\"  %s\n", label,
              i.bus, i.address, i.bcd_device, i.serial.c_str(), i.product.c_str(),
              i.open ? "ouvert" : "NON OUVERT");
  if (!i.open && !i.error.empty()) std::printf("        %s\n", i.error.c_str());
}

bool WriteFile(const std::string& path, const char* hdr, const void* data, size_t n) {
  FILE* f = std::fopen(path.c_str(), "wb");
  if (!f) {
    std::perror(path.c_str());
    return false;
  }
  std::fputs(hdr, f);
  std::fwrite(data, 1, n, f);
  std::fclose(f);
  std::printf("écrit %s\n", path.c_str());
  return true;
}

// Dématriçage simple de la mosaïque Bayer GRBG : chaque pixel prend, pour chaque canal,
// la moyenne des voisins de cette couleur dans la fenêtre 3x3.
std::vector<uint8_t> Demosaic(const std::vector<uint8_t>& b, int w, int h) {
  std::vector<uint8_t> rgb(static_cast<size_t>(w) * h * 3);
  auto color_at = [](int x, int y) {  // 0 R, 1 G, 2 B ; ligne paire : G R, impaire : B G
    if ((y & 1) == 0) return (x & 1) == 0 ? 1 : 0;
    return (x & 1) == 0 ? 2 : 1;
  };
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      int sum[3] = {0, 0, 0}, cnt[3] = {0, 0, 0};
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
          int xx = x + dx, yy = y + dy;
          if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
          int c = color_at(xx, yy);
          sum[c] += b[static_cast<size_t>(yy) * w + xx];
          cnt[c]++;
        }
      for (int c = 0; c < 3; ++c)
        rgb[(static_cast<size_t>(y) * w + x) * 3 + c] =
            static_cast<uint8_t>(cnt[c] ? sum[c] / cnt[c] : 0);
    }
  return rgb;
}

int Fail(Host& h, const char* what) {
  std::fprintf(stderr, "échec : %s (%s)\n", what, h.LastError().c_str());
  return 1;
}

bool NeedOpen(Host& h, Device d, const char* label) {
  DeviceInfo i = h.Info(d);
  if (i.open) return true;
  std::fprintf(stderr, "%s : %s\n", label,
               !i.present ? "périphérique absent"
                          : (i.error.empty() ? "non ouvert" : i.error.c_str()));
  if (i.present)
    std::fprintf(stderr, "=> installer la règle udev tools/kinect/60-xenondash-kinect.rules\n");
  return false;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr,
                 "usage : kinect_probe info | depth f.pgm | color f.ppm | tilt <deg> | led <0..6> | "
                 "accel | calib | audio [s] [f.wav] | check\n");
    return 2;
  }
  std::string cmd = argv[1];
  Host h;
  if (!h.Start()) return Fail(h, "initialisation libusb");
  int rc = 0;

  if (cmd == "info") {
    std::printf("hotplug libusb : %s\n", h.HotplugNative() ? "oui" : "non (sondage)");
    PrintDev("caméra", h.Info(Device::Camera));
    PrintDev("moteur", h.Info(Device::Motor));
    PrintDev("audio", h.Info(Device::Audio));
    if (h.Info(Device::Audio).present)
      std::printf("audio : firmware %s\n", h.AudioFirmwareRunning() ? "actif" : "non chargé (chargeur en ROM)");
    if (h.Info(Device::Camera).open) {
      uint16_t v = 0;
      if (h.ReadRegister(0x06, &v))
        std::printf("registre 0x06 = 0x%04x\n", v);
      else
        std::printf("lecture de registre : %s\n", h.LastError().c_str());
    }
  } else if (cmd == "depth" || cmd == "color") {
    if (argc < 3) return 2;
    if (!NeedOpen(h, Device::Camera, "caméra")) return 1;
    bool depth = cmd == "depth";
    bool ok = depth ? h.StartDepth() : h.StartVideo();
    if (!ok) return Fail(h, "démarrage du flux");
    FramePtr f;
    // quelques images d'échauffement, la première étant souvent partielle
    uint32_t idx = 0;
    for (int n = 0; n < 5; ++n) {
      FramePtr g = depth ? h.WaitDepth(idx, 5000) : h.WaitVideo(idx, 5000);
      if (!g) break;
      f = g;
      idx = f->index;
    }
    StreamStats st = depth ? h.DepthStats() : h.VideoStats();
    std::printf("images %u, rejetées %u, paquets perdus %u, dernière taille rejetée %u\n", st.frames,
                st.dropped, st.lost_packets, st.last_bad_size);
    std::printf("paquets %u, erreurs %u (statut %d), sans magie %u, en-tête :", st.iso_packets,
                st.iso_errors, st.last_iso_status, st.bad_magic);
    for (uint8_t b : st.last_header) std::printf(" %02x", b);
    std::printf("\n");
    h.StopStreams();
    if (!f) {
      std::fprintf(stderr, "aucune image reçue\n");
      rc = 1;
    } else if (depth) {
      std::vector<uint8_t> out(f->depth.size() * 2);
      uint16_t mn = 0xffff, mx = 0;
      for (size_t i = 0; i < f->depth.size(); ++i) {
        uint16_t v = f->depth[i];
        if (v != 2047) {
          mn = std::min(mn, v);
          mx = std::max(mx, v);
        }
        v = static_cast<uint16_t>(v << 5);
        out[i * 2] = static_cast<uint8_t>(v >> 8);
        out[i * 2 + 1] = static_cast<uint8_t>(v);
      }
      std::printf("profondeur %ux%u, valeurs valides %u..%u\n", f->width, f->height, mn, mx);
      char hdr[64];
      std::snprintf(hdr, sizeof(hdr), "P5\n%u %u\n65535\n", f->width, f->height);
      rc = WriteFile(OutPath(argv[2]), hdr, out.data(), out.size()) ? 0 : 1;
    } else {
      auto rgb = Demosaic(f->packed, static_cast<int>(f->width), static_cast<int>(f->height));
      char hdr[64];
      std::snprintf(hdr, sizeof(hdr), "P6\n%u %u\n255\n", f->width, f->height);
      rc = WriteFile(OutPath(argv[2]), hdr, rgb.data(), rgb.size()) ? 0 : 1;
    }
  } else if (cmd == "tilt") {
    if (argc < 3) return 2;
    if (!NeedOpen(h, Device::Motor, "moteur")) return 1;
    if (!h.SetTilt(std::atoi(argv[2]))) return Fail(h, "inclinaison");
    for (int i = 0; i < 30; ++i) {  // attente bornée (6 s) de la fin du mouvement
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      MotorState s;
      if (h.GetMotorState(&s)) {
        std::printf("angle %.1f statut %u\n", s.angle_deg, s.status);
        if ((s.status == 0 || s.status == 1) && i > 1) break;  // 4 en mouvement, 8 angle indéfini
      }
    }
  } else if (cmd == "led") {
    if (argc < 3) return 2;
    if (!NeedOpen(h, Device::Motor, "moteur")) return 1;
    if (!h.SetLed(std::atoi(argv[2]))) return Fail(h, "LED");
    h.Stop();
    return 0;
  } else if (cmd == "accel") {
    if (!NeedOpen(h, Device::Motor, "moteur")) return 1;
    MotorState s;
    if (!h.GetMotorState(&s)) return Fail(h, "état du moteur");
    std::printf("accéléromètre brut x=%d y=%d z=%d  (m/s2 : %.2f %.2f %.2f)  angle %.1f  statut %u\n",
                s.accel_x, s.accel_y, s.accel_z, s.accel_x / 819.0 * 9.81, s.accel_y / 819.0 * 9.81,
                s.accel_z / 819.0 * 9.81, s.angle_deg, s.status);
  } else if (cmd == "audio") {
    if (!NeedOpen(h, Device::Audio, "audio")) return 1;
    rc = AudioTest(h, argc > 2 ? std::max(0.5, std::atof(argv[2])) : 3.0, argc > 3 ? argv[3] : nullptr) ? 0 : 1;
  } else if (cmd == "check") {
    int bad = 0;
    auto verdict = [&](const char* what, bool ok, const std::string& detail) {
      std::printf("[%s] %s%s%s\n", ok ? "OK" : "ÉCHEC", what, detail.empty() ? "" : " : ", detail.c_str());
      if (!ok) bad++;
    };
    for (auto [d, n] : {std::pair{Device::Camera, "caméra"}, std::pair{Device::Motor, "moteur"}, std::pair{Device::Audio, "audio"}}) {
      const DeviceInfo i = h.Info(d);
      verdict(n, i.open, !i.present ? "absent du bus USB" : (i.open ? "" : (i.error.empty() ? "non ouvert" : i.error)));
    }
    if (h.IsOpen(Device::Motor)) {
      MotorState m;
      const bool ok = h.GetMotorState(&m);
      char b[96];
      std::snprintf(b, sizeof(b), "angle %.1f°, accéléromètre %d %d %d", m.angle_deg, m.accel_x, m.accel_y, m.accel_z);
      verdict("moteur / accéléromètre", ok, ok ? b : h.LastError());
    }
    if (h.IsOpen(Device::Camera)) {
      const bool started = h.StartDepth();
      uint32_t n = 0, last = 0;
      double valid = 0;
      const auto t0 = std::chrono::steady_clock::now();
      while (started && std::chrono::steady_clock::now() - t0 < std::chrono::seconds(2)) {
        FramePtr f = h.WaitDepth(last, 500);
        if (!f) continue;
        last = f->index;
        n++;
        size_t ok = 0;
        for (uint16_t d : f->depth) ok += d < 2047;
        valid = f->depth.empty() ? 0 : 100.0 * ok / f->depth.size();
      }
      h.StopDepth();
      char b[96];
      std::snprintf(b, sizeof(b), "%.1f images/s, %.0f %% de pixels valides", n / 2.0, valid);
      verdict("profondeur", started && n >= 20, started ? b : h.LastError());
    }
    if (h.IsOpen(Device::Audio)) verdict("micros", AudioTest(h, 3.0, nullptr), "");
    std::printf("%s\n", bad ? "=> au moins un échec" : "=> capteur complet utilisable");
    rc = bad ? 1 : 0;
  } else if (cmd == "calib") {
    if (!NeedOpen(h, Device::Camera, "caméra")) return 1;
    std::vector<uint8_t> v;
    if (h.FetchRegInfoRaw(&v)) {
      std::printf("reg info : %zu octets\n", v.size());
      WriteFile(OutPath("reginfo.bin"), "", v.data(), v.size());
    } else {
      std::printf("reg info : %s\n", h.LastError().c_str());
    }
    if (h.FetchZeroPlaneRaw(&v)) {
      std::printf("zero plane : %zu octets\n", v.size());
      WriteFile(OutPath("zeroplane.bin"), "", v.data(), v.size());
    } else {
      std::printf("zero plane : %s\n", h.LastError().c_str());
    }
  } else {
    std::fprintf(stderr, "commande inconnue : %s\n", cmd.c_str());
    rc = 2;
  }
  h.StopStreams();
  if (h.Info(Device::Motor).open) h.SetLed(1);  // LED remise au vert
  h.Stop();
  return rc;
}
