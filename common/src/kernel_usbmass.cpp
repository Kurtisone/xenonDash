// xenondash common - périphériques USB de stockage de l'hôte vus comme \Device\Mass0..2 par XAM recompilé.
//
// Chaîne de la console (mesurée par désassemblage de xam.xex 13604) : le thread de stockage de XAM (sub_8185C5E0) lit
// DrvGetContentStorageNotification en boucle (tampon : +0xC nom ANSI invité, +0x10 1 = arrivée / 2 = retrait, +0x14 type, 0x10 =
// stockage de masse USB) ; DrvSetContentStorageCallback(sub_81859768 = KeSetEvent 0x81BE0DE8) prévient XAM qu'il y a une nouvelle
// notification. Pour chaque arrivée XAM (sub_8185C0E0) référence l'objet \Device\MassN (ObReferenceObjectByName), crée
// \Device\MassN\test.tmp (en écriture : sinon périphérique de type 7, inutilisable), cherche \Device\MassN\Xbox360\Data0000
// (absent : clé ordinaire), puis diffuse 0x8000000F au lecteur multimédia (XMP), qui analyse le volume (vidéos .wmv .avi .mp4...).
//
// Ici : les points de montage de supports amovibles de l'hôte (/run/media/<utilisateur>/*, /media/<utilisateur>/*, ou les dossiers
// de DASH_MASS_DIR séparés par « : ») deviennent \Device\Mass0..2 (HostPathDevice, écriture permise), la file de notifications
// est servie au thread de stockage, l'événement de XAM est signalé au branchement. DASH_USB=0 : désactivé.
// ⚠ XAM crée test.tmp à la racine du support (écriture réelle sur la clé de l'utilisateur) : retiré par le thread de surveillance.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <rex/filesystem/devices/host_path_device.h>
#include <rex/filesystem/vfs.h>
#include <rex/hook.h>
#include <rex/logging.h>
#include <rex/memory.h>
#include <rex/ppc/context.h>
#include <rex/runtime.h>
#include <rex/system/kernel_state.h>
#include <rex/system/xevent.h>
#include <rex/system/xobject.h>
#include <rex/types.h>

#include "kernel_usbmass.h"

uint32_t DashObNewBody(uint8_t* base, uint32_t size);  // kernel_ob.cpp

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kSlots = 3;
constexpr uint32_t kStatusUnsuccessful = 0xC0000001u;
constexpr uint32_t kStorageCallback13604 = 0x81859768u;  // KeSetEvent(0x81BE0DE8)
constexpr uint32_t kStorageEvent13604 = 0x81BE0DE8u;
constexpr uint32_t kTypeMass = 0x10;

struct Slot {
  std::string host;     // dossier hôte ; vide = libre
  std::string device;   // \Device\MassN
  uint32_t name_ptr = 0;  // chaîne ANSI invitée
  uint32_t body = 0;      // corps d'objet invité (ObReferenceObjectByName)
};

struct Notification {
  uint32_t name_ptr;
  uint32_t state;  // 1 arrivée, 2 retrait
};

std::mutex g_mutex;
Slot g_slot[kSlots];
std::deque<Notification> g_queue;
std::atomic<uint32_t> g_callback{0};
std::atomic<bool> g_started{false};

uint32_t* Word(uint8_t* base, uint32_t guest) { return reinterpret_cast<uint32_t*>(base + guest); }
void Put(uint8_t* base, uint32_t guest, uint32_t v) { *Word(base, guest) = __builtin_bswap32(v); }

bool Enabled() {
  const char* e = std::getenv("DASH_USB");
  return !(e && std::string_view(e) == "0");
}

// Dossiers hôte à présenter comme supports USB.
std::vector<std::string> HostMounts() {
  std::vector<std::string> out;
  if (const char* e = std::getenv("DASH_MASS_DIR"); e && *e) {
    std::stringstream ss(e);
    for (std::string item; std::getline(ss, item, ':');)
      if (!item.empty() && fs::is_directory(item)) out.push_back(fs::absolute(item).string());
    return out;
  }
  const char* user = std::getenv("USER");
  std::vector<std::string> roots{"/run/media/" + std::string(user ? user : ""), "/media/" + std::string(user ? user : "")};
  std::ifstream mi("/proc/self/mountinfo");
  for (std::string line; std::getline(mi, line);) {
    // « id parent maj:min racine point-de-montage options ... - type source options »
    std::istringstream is(line);
    std::string id, parent, dev, root, mount;
    if (!(is >> id >> parent >> dev >> root >> mount)) continue;
    // \040 = espace dans mountinfo
    for (size_t p; (p = mount.find("\\040")) != std::string::npos;) mount.replace(p, 4, " ");
    for (const auto& r : roots) {
      if (mount.size() > r.size() + 1 && mount.compare(0, r.size() + 1, r + "/") == 0 &&
          mount.find('/', r.size() + 1) == std::string::npos)
        out.push_back(mount);
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

uint32_t GuestString(uint8_t* base, const std::string& s) {
  const uint32_t ea = REX_KERNEL_MEMORY()->SystemHeapAlloc(uint32_t(s.size() + 1));
  if (ea) std::memcpy(base + ea, s.c_str(), s.size() + 1);
  return ea;
}

// Compare les supports de l'hôte aux emplacements : monte les nouveaux, démonte les disparus, empile les notifications.
// Retourne true si la file a changé.
bool Refresh(uint8_t* base) {
  const auto hosts = HostMounts();
  bool changed = false;
  std::lock_guard lock(g_mutex);
  for (uint32_t i = 0; i < kSlots; ++i) {  // retraits
    Slot& s = g_slot[i];
    if (s.host.empty() || std::find(hosts.begin(), hosts.end(), s.host) != hosts.end()) continue;
    REXLOG_INFO("[usb] retrait de {} ({})", s.device, s.host);
    g_queue.push_back({s.name_ptr, 2});
    REX_KERNEL_FS()->UnregisterDevice(s.device);
    s.host.clear();
    changed = true;
  }
  for (const auto& h : hosts) {  // arrivées
    bool known = false;
    for (const Slot& s : g_slot) known |= (s.host == h);
    if (known) continue;
    for (uint32_t i = 0; i < kSlots; ++i) {
      Slot& s = g_slot[i];
      if (!s.host.empty()) continue;
      s.device = "\\Device\\Mass" + std::to_string(i);
      auto dev = std::make_unique<rex::filesystem::HostPathDevice>(s.device, h, /*read_only=*/false);
      if (!dev->Initialize() || !REX_KERNEL_FS()->RegisterDevice(std::move(dev))) {
        REXLOG_WARN("[usb] {} : montage de {} impossible", s.device, h);
        break;
      }
      if (!s.name_ptr) s.name_ptr = GuestString(base, s.device);
      if (!s.body) s.body = DashObNewBody(base, 0x40);
      s.host = h;
      REXLOG_INFO("[usb] {} monté sur {}", s.device, h);
      g_queue.push_back({s.name_ptr, 1});
      changed = true;
      break;
    }
  }
  return changed;
}

void Notify(uint8_t* base) {
  const uint32_t cb = g_callback.load();
  if (cb != kStorageCallback13604) return;  // le rappel de XAM 13604 = KeSetEvent(0x81BE0DE8)
  if (auto ev = rex::system::XObject::GetNativeObject<rex::system::XEvent>(REX_KERNEL_STATE(), base + kStorageEvent13604))
    ev->Set(1, false);
}

void Start(uint8_t* base) {
  if (g_started.exchange(true) || !Enabled()) return;
  Refresh(base);  // supports déjà branchés : servis à la première lecture
  std::thread([base] {
    for (;;) {
      std::this_thread::sleep_for(std::chrono::seconds(2));
      if (Refresh(base)) Notify(base);
      // test.tmp : fichier d'essai d'écriture de XAM (sub_81869BB0), jamais supprimé par lui ; vide, il est retiré pour ne rien laisser sur
      // la clé de l'utilisateur (XAM l'a déjà fermé : créé et fermé dans le même appel).
      std::lock_guard lock(g_mutex);
      for (const Slot& s : g_slot) {
        if (s.host.empty()) continue;
        std::error_code ec;
        const fs::path t = fs::path(s.host) / "test.tmp";
        if (fs::is_regular_file(t, ec) && fs::file_size(t, ec) == 0) fs::remove(t, ec);
      }
    }
  }).detach();
}

}  // namespace

namespace dash::usbmass {

uint32_t DeviceBody(uint8_t* base, std::string_view name) {
  (void)base;
  std::lock_guard lock(g_mutex);
  for (const Slot& s : g_slot) {
    if (s.host.empty() || s.device.size() != name.size()) continue;
    if (std::equal(name.begin(), name.end(), s.device.begin(), [](char a, char b) { return std::tolower(a) == std::tolower(b); }))
      return s.body;
  }
  return 0;
}

}  // namespace dash::usbmass

// DrvSetContentStorageCallback(rappel) : le stub du runtime laisse r3 (⚠ ne pas renvoyer 0, voir xboxkrnl_hid.cpp) ; on mémorise le
// rappel pour signaler les branchements.
REX_HOOK_RAW(__imp__DrvSetContentStorageCallback) {
  g_callback.store(ctx.r3.u32);
  (void)base;
}

// DrvGetContentStorageNotification(tampon) : sert la file ; échec quand elle est vide (le thread de stockage de XAM termine alors
// son passage : sub_8185C5E0).
REX_HOOK_RAW(__imp__DrvGetContentStorageNotification) {
  Start(base);
  std::lock_guard lock(g_mutex);
  const uint32_t buf = ctx.r3.u32;
  if (g_queue.empty() || !buf) {
    ctx.r3.u64 = kStatusUnsuccessful;
    return;
  }
  const Notification n = g_queue.front();
  g_queue.pop_front();
  std::memset(base + buf, 0, 0x20);
  Put(base, buf + 0xC, n.name_ptr);
  Put(base, buf + 0x10, n.state);
  Put(base, buf + 0x14, kTypeMass);
  ctx.r3.u64 = 0;
}
