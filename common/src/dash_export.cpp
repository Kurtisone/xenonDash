// dash - copie d'une sauvegarde de jeu vers une clé USB ou un dossier du PC, depuis l'explorateur de stockage
// (Copy -> « Select a Device »). Le XAM recompilé n'y propose que le disque dur : une clé ordinaire est montée protégée en
// écriture et sans Xbox360\Data0000 (kernel_usbmass.cpp). Les destinations sont donc ajoutées à l'énumération que lit
// deviceselector.xex, et l'hôte écrit lui-même les fichiers : les périphériques invités restent en lecture seule et rien
// n'est écrit sans copie demandée.

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

#include <fmt/format.h>

#include <runtime/logging.h>
#include <runtime/string/utf8.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xtypes.h>

#include "dash_export.h"
#include "dash_i18n.h"
#include "dash_xam_runtime.h"
#include "kernel_usbmass.h"

namespace dash::exportsave {

using namespace runtime;  // X_RESULT des codes X_ERROR_*

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kIdBase = 0x58440000;  // « XD » ; + rang dans g_dirs (+1)
constexpr uint32_t kDeviceDataSize = 80;  // XCONTENT_DEVICE_DATA : id, type, total, libre, nom[28]
constexpr uint32_t kTypeHdd = 1;
constexpr uint32_t kDiskFull = 0x70;  // ERROR_DISK_FULL
// Sous-dossier d'une clé, et du dossier du PC : distinct, car à côté d'une AppImage posée dans $HOME, « XenonDash » est le
// dossier de l'utilisateur (jeux, mise à jour).
constexpr const char* kKeySubdir = "XenonDash";
constexpr const char* kPcSubdir = "XenonDash-export";

thread_local bool t_copy = false;

std::mutex g_mutex;
std::vector<fs::path> g_dirs;    // destinations déjà vues : un identifiant ne change jamais de dossier
std::vector<uint32_t> g_listed;  // identifiants de l'énumération en cours
bool g_offer = false;            // le sélecteur ouvert est celui d'une copie
uint32_t g_handle = 0;           // énumérateur de périphériques de ce sélecteur
size_t g_next = 0;

uint32_t Load(const uint8_t* base, uint32_t at) {
  uint32_t v;
  std::memcpy(&v, base + at, 4);
  return __builtin_bswap32(v);
}

void Store(uint8_t* base, uint32_t at, uint64_t value, int bytes) {
  for (int i = 0; i < bytes; i++) base[at + i] = uint8_t(value >> (8 * (bytes - 1 - i)));
}

// Dossier de l'AppImage ($APPIMAGE, seulement si l'exécutable tourne depuis son montage $APPDIR : sinon la variable vient
// d'une autre AppImage, un terminal par exemple), sinon celui de l'exécutable.
fs::path ProgramDir() {
  std::error_code ec;
  const fs::path exe = fs::read_symlink("/proc/self/exe", ec);
  const char* image = std::getenv("APPIMAGE");
  const char* mount = std::getenv("APPDIR");
  if (image && *image && mount && *mount && exe.string().starts_with(fs::weakly_canonical(mount, ec).string() + "/")) {
    const fs::path real = fs::canonical(image, ec);
    if (!ec) return real.parent_path();
  }
  return exe.parent_path();
}

bool Writable(const fs::path& dir) {
  std::error_code ec;
  if (!fs::is_directory(dir, ec) || access(dir.c_str(), W_OK | X_OK) != 0) return false;
  const fs::path sub = dir / kPcSubdir;
  return !fs::exists(sub, ec) || (fs::is_directory(sub, ec) && access(sub.c_str(), W_OK | X_OK) == 0);
}

// Destination « PC » : DASH_EXPORT_DIR, sinon à côté du programme, sinon (dossier protégé) <données>/export.
const fs::path& PcFolder() {
  static const fs::path folder = [] {
    const char* env = std::getenv("DASH_EXPORT_DIR");
    fs::path dir = env && *env ? fs::path(env) : ProgramDir();
    if (!(env && *env) && !Writable(dir)) {
      RTLOG_WARN("[dash] {} : écriture impossible, exportation dans le dossier de données", dir.string());
      dir = dash::xamrt::DataRoot() / "export";
    }
    RTLOG_INFO("[dash] dossier d'exportation PC : {}", (dir / kPcSubdir).string());
    return dir;
  }();
  return folder;
}

uint32_t IdOf(const fs::path& dir) {
  auto it = std::find(g_dirs.begin(), g_dirs.end(), dir);
  if (it == g_dirs.end()) it = g_dirs.insert(g_dirs.end(), dir);
  return kIdBase + uint32_t(it - g_dirs.begin()) + 1;
}

// Clés branchées et inscriptibles, puis le dossier du PC.
std::vector<uint32_t> Destinations() {
  std::vector<uint32_t> out;
  for (const std::string& host : usbmass::HostDirs()) {
    if (access(host.c_str(), W_OK) == 0) out.push_back(IdOf(host));
  }
  std::error_code ec;
  const fs::path& pc = PcFolder();
  fs::create_directories(pc, ec);
  if (ec) return out;
  const uint32_t id = IdOf(pc);  // AppImage à la racine d'une clé : une seule entrée
  if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
  return out;
}

// Dossier d'un identifiant, vide si la destination n'est plus là (clé retirée).
fs::path DirOf(uint32_t id) {
  std::lock_guard lock(g_mutex);
  if (id <= kIdBase || id - kIdBase > g_dirs.size()) return {};
  const fs::path dir = g_dirs[id - kIdBase - 1];
  if (dir == PcFolder()) return dir;
  const auto hosts = usbmass::HostDirs();
  return std::find(hosts.begin(), hosts.end(), dir.string()) != hosts.end() ? dir : fs::path();
}

bool FillDevice(uint8_t* base, uint32_t at, uint32_t id) {
  const fs::path dir = DirOf(id);
  if (dir.empty()) return false;
  std::error_code ec;
  const fs::space_info space = fs::space(dir, ec);
  if (ec) return false;
  const bool pc = dir == PcFolder();
  std::memset(base + at, 0, kDeviceDataSize);
  Store(base, at, id, 4);
  Store(base, at + 4, kTypeHdd, 4);
  Store(base, at + 8, space.capacity, 8);
  Store(base, at + 16, space.available, 8);
  const std::u16string name = runtime::string::to_utf16(
      pc ? std::string(dash::i18n::French() ? "Dossier PC" : "PC Folder") : "USB " + dir.filename().string());
  for (size_t i = 0; i < name.size() && i < 27; i++) Store(base, at + 24 + 2 * uint32_t(i), name[i], 2);
  return true;
}

// Nom accepté par FAT et exFAT.
std::string Sanitize(std::string name) {
  std::erase(name, ':');
  for (char& c : name)
    if (uint8_t(c) < 0x20 || std::strchr("<>\"/\\|?*", c)) c = '_';
  while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
  return name.empty() ? "_" : name;
}

// Écrit sur le support tout ce que le système de fichiers de `dir` retient en mémoire.
bool Flush(const fs::path& dir) {
  const int fd = open(dir.c_str(), O_RDONLY | O_DIRECTORY);
  if (fd < 0) return false;
  const bool ok = syncfs(fd) == 0;
  close(fd);
  return ok;
}

}  // namespace

CopyScope::CopyScope() { t_copy = true; }
CopyScope::~CopyScope() { t_copy = false; }

bool IsDestination(uint32_t device_id) {
  std::lock_guard lock(g_mutex);
  return device_id > kIdBase && device_id - kIdBase <= g_dirs.size();
}

bool Describe(uint32_t device_id, uint8_t* base, uint32_t at) { return FillDevice(base, at, device_id); }

bool Import(std::string_view name, PPCContext& ctx, uint8_t* base, PPCFunc* fn) {
  if (name == "XamShowDeviceSelectorUI" || name == "XamShowNuiDeviceSelectorUI") {
    std::lock_guard lock(g_mutex);
    g_offer = t_copy && !dash::xamrt::TitleMode();
    g_handle = 0;
    return false;
  }
  if (name == "XamContentCreateDeviceEnumerator") {
    const uint32_t handle_out = ctx.r7.u32;
    if (!fn || !handle_out) return false;
    fn(ctx, base);
    std::lock_guard lock(g_mutex);
    if (g_offer && ctx.r3.u32 == 0) {
      g_handle = Load(base, handle_out);
      g_next = 0;
      g_listed = Destinations();
    }
    return true;
  }
  if (name == "XamEnumerate") {
    const uint32_t handle = ctx.r3.u32, buffer = ctx.r5.u32, size = ctx.r6.u32, count = ctx.r7.u32, overlapped = ctx.r8.u32;
    {
      std::lock_guard lock(g_mutex);
      if (!fn || !g_handle || handle != g_handle || overlapped || !buffer || !count) return false;
    }
    fn(ctx, base);
    if (ctx.r3.u32 == 0) return true;  // périphériques de XAM d'abord
    std::vector<uint32_t> batch;
    {
      std::lock_guard lock(g_mutex);
      while (g_next < g_listed.size() && (batch.size() + 1) * kDeviceDataSize <= size) batch.push_back(g_listed[g_next++]);
    }
    uint32_t n = 0;
    for (uint32_t id : batch) n += FillDevice(base, buffer + n * kDeviceDataSize, id);
    if (n) {
      Store(base, count, n, 4);
      ctx.r3.u64 = 0;
    }
    return true;
  }
  const uint32_t id = ctx.r3.u32;
  if (name == "XamContentGetDeviceData") {
    if (!IsDestination(id) || !ctx.r4.u32) return false;
    ctx.r3.u64 = FillDevice(base, ctx.r4.u32, id) ? X_ERROR_SUCCESS : X_ERROR_DEVICE_NOT_CONNECTED;
    return true;
  }
  if (name == "XamContentGetDeviceState") {
    if (!IsDestination(id)) return false;
    const uint32_t result = DirOf(id).empty() ? X_ERROR_DEVICE_NOT_CONNECTED : X_ERROR_SUCCESS;
    if (ctx.r4.u32) {
      runtime::system::kernel_state()->CompleteOverlappedImmediate(ctx.r4.u32, result);
      ctx.r3.u64 = X_ERROR_IO_PENDING;
    } else {
      ctx.r3.u64 = result;
    }
    return true;
  }
  return false;
}

uint32_t Write(uint32_t device_id, const Save& save) {
  const fs::path dest = DirOf(device_id);
  if (dest.empty()) return X_ERROR_DEVICE_NOT_CONNECTED;
  const fs::path game = dest / (dest == PcFolder() ? kPcSubdir : kKeySubdir) / Sanitize(fmt::format("{} [{:08X}]", save.game, save.title_id));
  const fs::path final_dir = game / Sanitize(save.name);
  fs::path partial = final_dir, old = final_dir;
  partial += ".partial";
  old += ".old";

  std::error_code ec, ignored;
  fs::remove_all(partial, ignored);
  fs::create_directories(partial / "data", ec);
  if (!ec) fs::copy_file(save.package, partial / "header", ec);
  if (!ec && !save.volume.empty()) fs::copy(save.volume, partial / "data", fs::copy_options::recursive, ec);
  // Contenu sur le support avant le renommage, puis le renommage lui-même (clé retirée juste après).
  if (!ec && !Flush(partial)) ec.assign(errno, std::generic_category());
  if (!ec) {
    fs::remove_all(old, ignored);
    if (fs::exists(final_dir, ignored)) fs::rename(final_dir, old, ec);
    if (!ec) {
      fs::rename(partial, final_dir, ec);
      if (ec) fs::rename(old, final_dir, ignored);
    }
    if (!ec) {
      fs::remove_all(old, ignored);
      if (!Flush(game)) ec.assign(errno, std::generic_category());
    }
  }
  if (ec) {
    fs::remove_all(partial, ignored);
    RTLOG_ERROR("[dash] sauvegarde non exportée vers {} : {}", final_dir.string(), ec.message());
    return ec == std::errc::no_space_on_device ? X_RESULT_FROM_WIN32(kDiskFull) : X_ERROR_ACCESS_DENIED;
  }
  RTLOG_INFO("[dash] sauvegarde exportée : {} -> {}", save.package.string(), final_dir.string());
  return X_ERROR_SUCCESS;
}

}  // namespace dash::exportsave
