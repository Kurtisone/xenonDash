// kinect_probe - outil de test du pilote hôte Kinect (common/src/kinect/kinect_host.cpp).
//
//   kinect_probe info
//   kinect_probe depth out.pgm      une image de profondeur (PGM 16 bits, valeurs x32)
//   kinect_probe color out.ppm      une image couleur (dématriçage simple)
//   kinect_probe tilt <degrés>      inclinaison, puis retour LED verte
//   kinect_probe led <0..6>
//   kinect_probe accel
//   kinect_probe calib              écrit les données de registration brutes (.bin)
//
// Les noms de sortie sans « / » vont dans /home/kurtisone/.claude/jobs/76fefb46/tmp/kinect/.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "kinect_host.h"

using namespace dash::kinect;

namespace {

const char* kOutDir = "/home/kurtisone/.claude/jobs/76fefb46/tmp/kinect/";

std::string OutPath(const char* name) {
  std::string s = name;
  return s.find('/') == std::string::npos ? kOutDir + s : s;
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
                 "accel | calib\n");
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
      std::printf("audio : firmware requis, hors périmètre (présence seule)\n");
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
