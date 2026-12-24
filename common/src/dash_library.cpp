// dash - « My Games » de la Games Library : jeux du registre vus comme jeux installés (phase P5b).
//
// Analyse du Dashboard 6770 (voir docs/technique.md) : la Games Library est une scène « Arcade:: » (2500_LiveArcadeHome.xur,
// Arcade::CMyArcadeMetaScene, Arcade::CTitleSelectorScene). Pour chaque jeu énuméré (13604 : 0x4000 jeu complet, 0xD0000 Arcade),
// une tâche CLoaderTask (vtable 0x9201F8B8, thread de travail) :
//   1. XamContentGetAttributesInternal(contenu, attributs[36 octets], 0) doit réussir (dash_content.cpp) ;
//   2. XamContentCreateInternal(« racine: », contenu, 3 = ouvrir l'existant, ...) monte le paquet ;
//   3. lit « racine:\ArcadeInfo.xml » : élément <ArcadeInfo> > <TitleInfo Id Name Path ImagePath MaxCred ScoreName
//      CameraEnabled ContentNotDownloadable> (+ <Description>, <Locale> > <GameInfo>) ;
//   4. XamContentClose.
// Sur console, un jeu Arcade installé est un paquet STFS contenant ArcadeInfo.xml et l'image du jeu ; ici le paquet
// n'existe pas : XamContentCreateInternal est intercepté pour les contenus virtuels du registre (`library = true`),
// un répertoire contenant l'ArcadeInfo.xml généré est monté sous le nom de racine demandé, et XamContentClose le
// démonte. Les autres contenus passent au runtime.

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <unistd.h>

#include <runtime/filesystem/devices/host_path_device.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/system/kernel_state.h>
#include <runtime/types.h>

#include "../../runtime/thirdparty/crypto/TinySHA1.hpp"

#include "dash_launch.h"
#include "dash_xam_redirect.h"
#include "dash_xam_runtime.h"

namespace dash::achievements {
std::u16string Utf8ToUtf16(const std::string& s);
}
namespace dash::localkey {
void Sign(const uint8_t* hash, uint8_t* sig);  // kernel_localkey.cpp
}
namespace dash::content {
uint64_t InstalledSize(const dash::launch::Game& g);
}

namespace dash::disc {
std::vector<uint8_t> IconFor(const launch::Game& g);
}

namespace runtime::kernel::xam {
uint32_t XamContentCreateInternal_entry(mapped_string root_name, mapped_void content_data_ptr, uint32_t flags,
                                        mapped_u32 disposition_ptr, mapped_u32 license_mask_ptr,
                                        uint32_t cache_size, uint64_t content_size, mapped_void overlapped_ptr);
uint32_t XamContentClose_entry(mapped_string root_name, mapped_void overlapped_ptr);
}  // namespace runtime::kernel::xam

namespace dash::library {

namespace fs = std::filesystem;

namespace {

constexpr char kPrefix[] = "xdlib_";

std::mutex g_mutex;
std::set<std::string> g_roots;  // racines montées par nous

std::string Xml(const std::string& s) {
  std::string o;
  for (char c : s) {
    switch (c) {
      case '&': o += "&amp;"; break;
      case '<': o += "&lt;"; break;
      case '>': o += "&gt;"; break;
      case '"': o += "&quot;"; break;
      default: o += c;
    }
  }
  return o;
}

fs::path PackageDir(const launch::Game& g) {
  auto dir = fs::temp_directory_path() / fmt::format("xenondash-content-{}", getuid()) / fmt::format("{:08X}", g.title_id);
  std::error_code ec;
  fs::create_directories(dir, ec);
  {
    // UTF-16 big-endian avec BOM (sub_92224fe0 saute un BOM 0xFEFF/0xFFFE puis lit des caractères larges).
    std::string utf8 = fmt::format(
        "<?xml version=\"1.0\" encoding=\"utf-16\"?>\n<ArcadeInfo>\n"
        "  <TitleInfo Id=\"{:08X}\" Name=\"{}\" Path=\"default.xex\" ImagePath=\"icon.png\" MaxCred=\"0\" "
        "ScoreName=\"\" CameraEnabled=\"false\" ContentNotDownloadable=\"true\">\n"
        "    <Description>{}</Description>\n  </TitleInfo>\n</ArcadeInfo>\n",
        g.title_id, Xml(g.name), Xml(g.name));
    std::string out = "\xFE\xFF";
    for (size_t i = 0; i < utf8.size();) {
      uint32_t c = uint8_t(utf8[i]);
      int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
      c = n == 0 ? c : (c & (0x3F >> n));
      for (int k = 0; k < n && i + 1 + k < utf8.size(); k++) c = (c << 6) | (uint8_t(utf8[i + 1 + k]) & 0x3F);
      i += 1 + n;
      auto put = [&](uint32_t u) { out += char(u >> 8), out += char(u & 0xFF); };
      if (c >= 0x10000) {
        c -= 0x10000;
        put(0xD800 + (c >> 10));
        put(0xDC00 + (c & 0x3FF));
      } else {
        put(c);
      }
    }
    std::ofstream x(dir / "ArcadeInfo.xml", std::ios::binary | std::ios::trunc);
    x.write(out.data(), std::streamsize(out.size()));
  }
  auto icon = dash::disc::IconFor(g);
  if (!icon.empty()) {
    std::ofstream i(dir / "icon.png", std::ios::binary | std::ios::trunc);
    i.write(reinterpret_cast<const char*>(icon.data()), std::streamsize(icon.size()));
  }
  return dir;
}

}  // namespace

// Nom de racine et contenu virtuel (TitleID + « %08X » en nom de fichier) -> montage ; sinon std::nullopt.
// XCONTENT_DATA : nom de fichier (42 octets) après le nom affiché.
bool IsHostPackage(const uint8_t* content) { return std::strncmp(reinterpret_cast<const char*>(content + 0x108), kPrefix, sizeof kPrefix - 1) == 0; }

bool TryMount(const std::string& root, uint8_t* content, uint32_t flags, uint32_t* result) {
  if (!launch::LibraryEnabled()) return false;
  uint32_t title = __builtin_bswap32(*reinterpret_cast<uint32_t*>(content + 0x140));
  auto g = launch::Find(title);
  if (!g) return false;
  auto dir = PackageDir(*g);
  auto* ks = runtime::system::kernel_state();
  auto* vfs = ks->file_system();
  std::string device = fmt::format("\\Device\\DashGame_{:08X}", g->title_id);
  std::lock_guard lock(g_mutex);
  static std::set<uint32_t> registered;
  if (!registered.count(g->title_id)) {
    auto dev = std::make_unique<runtime::filesystem::HostPathDevice>(device, dir, true);
    if (!dev->Initialize() || !vfs->RegisterDevice(std::move(dev))) {
      RTLOG_ERROR("[dash] bibliothèque : montage de {} impossible", dir.string());
      return false;
    }
    registered.insert(g->title_id);
  }
  vfs->RegisterSymbolicLink(root + ":", device);
  g_roots.insert(root);
  RTLOG_INFO("[dash] bibliothèque : contenu virtuel {:08X} « {} » monté sous {}: -> {} (indicateurs {:#x})",
              g->title_id, g->name, root, dir.string(), flags);
  *result = 0;
  return true;
}

bool TryUnmount(const std::string& root) {
  std::lock_guard lock(g_mutex);
  if (!g_roots.erase(root)) return false;
  runtime::system::kernel_state()->file_system()->UnregisterSymbolicLink(root + ":");
  return true;
}

// --- Jeux de la bibliothèque comme paquets de la console (contenu tenu par XAM recompilé) -----------------------
//
// Sur console, un jeu installé est un paquet du disque dur que XAM énumère, monte, décrit et supprime. Chaque jeu du registre est
// donc « installé » comme tel : en-tête de paquet (Content/0000000000000000/<titre>/<type>/xdlib_<titre>, même disposition que les
// paquets écrits par XAM) et volume (.stfs/<chemin>, kernel_stfs.cpp) portant ArcadeInfo.xml et l'icône. XAM ne laisse pas le
// Dashboard créer le contenu d'un autre titre (XamContentCreateInternal : 5, mesuré au banc), d'où l'écriture par l'hôte.
// Le préfixe « xdlib_ » désigne les paquets de l'hôte : les seuls qu'il réécrit ou supprime.
namespace {

constexpr size_t kHeaderSize = 0xA000;

// Taille de contenu (+0x34C) laissée à 0 : XAM prend alors la taille du fichier (sub_81860B18). Annoncée, elle doit tenir sur 32 bits
// (sinon « corrompu », sub_8185E1F8), ce qu'un jeu sur disque dépasse.
std::vector<uint8_t> PackageHeader(const launch::Game& g) {
  std::vector<uint8_t> h(kHeaderSize, 0);
  auto be32 = [&](size_t o, uint32_t v) { h[o] = v >> 24, h[o + 1] = v >> 16, h[o + 2] = v >> 8, h[o + 3] = uint8_t(v); };
  auto wide = [&](size_t o, const std::u16string& t) {
    for (size_t i = 0; i < t.size() && i < 63; ++i) h[o + 2 * i] = uint8_t(t[i] >> 8), h[o + 2 * i + 1] = uint8_t(t[i]);
  };
  std::memcpy(h.data(), "CON ", 4);
  std::memset(h.data() + 0x22C, 0xFF, 8);  // licence 0 : sans restriction (jeu complet)
  be32(0x340, 0x971A);                     // taille des métadonnées
  be32(0x344, g.content_type);
  be32(0x360, g.title_id);
  h[0x379] = 0x24, h[0x37B] = 0x01;        // descripteur de volume STFS (aucun bloc : données dans le volume)
  const auto name = dash::achievements::Utf8ToUtf16(g.name);
  wide(0x411, name);                       // nom affiché
  wide(0x1691, name);                      // nom du jeu
  const auto icon = dash::disc::IconFor(g);
  if (!icon.empty() && icon.size() <= 0x4000) {
    be32(0x1712, uint32_t(icon.size())), be32(0x1716, uint32_t(icon.size()));
    std::memcpy(h.data() + 0x171A, icon.data(), icon.size());
    std::memcpy(h.data() + 0x571A, icon.data(), icon.size());
  }
  auto sha1_of = [&](size_t from, size_t to, uint8_t (&digest)[20]) {
    sha1::SHA1 sha;
    sha.processBytes(h.data() + from, to - from);
    sha.finalize(digest);
  };
  uint8_t digest[20];
  sha1_of(0x344, kHeaderSize, digest);  // empreinte des métadonnées
  std::memcpy(h.data() + 0x32C, digest, sizeof digest);
  sha1_of(0x22C, 0x344, digest);        // licences + empreinte : ce que XAM signe (sub_8185A5B0) et vérifie à la lecture
  dash::localkey::Sign(digest, h.data() + 4);
  return h;
}

}  // namespace

// En-tête de paquet écrit À TRAVERS le disque monté : l'arbre du VFS est construit au montage, un fichier créé ensuite par le seul hôte
// reste absent des listes de dossiers (XAM ne le voit pas en énumérant Content). `content` = DataRoot()/Content.
static runtime::filesystem::Entry* ContentEntry(const fs::path& rel, bool create) {
  auto* entry = RT_KERNEL_FS()->ResolvePath("\\Device\\Harddisk0\\Partition1");
  std::vector<std::string> parts{"Content"};
  for (const auto& part : rel) parts.push_back(part.string());
  for (size_t i = 0; entry && i < parts.size(); ++i) {
    auto* child = entry->GetChild(parts[i]);
    if (!child && create)
      child = entry->CreateEntry(parts[i], i + 1 < parts.size() ? runtime::filesystem::kFileAttributeDirectory : runtime::filesystem::kFileAttributeNormal);
    entry = child;
  }
  return entry;
}

void SyncPackages() {
  static std::mutex mutex;
  static std::string done;
  std::lock_guard lock(mutex);
  const auto games = launch::LibraryEnabled() ? launch::Games() : std::vector<launch::Game>{};
  std::string signature = "v1";
  for (const auto& g : games)
    signature += fmt::format("|{:08X}:{:08X}:{}:{}", g.title_id, g.content_type, g.name, dash::content::InstalledSize(g));
  if (signature == done) return;
  done = signature;

  const fs::path root = dash::xamrt::DataRoot();
  const fs::path shared = root / "Content" / "0000000000000000";
  std::set<fs::path> kept;  // chemins relatifs au contenu partagé
  std::error_code ec;
  for (const auto& g : games) {
    const std::string name = fmt::format("{}{:08X}", kPrefix, g.title_id);
    const fs::path rel = fs::path(fmt::format("{:08X}", g.title_id)) / fmt::format("{:08X}", g.content_type) / name;
    const fs::path volume = root / ".stfs" / "0000000000000000" / rel;
    fs::create_directories(volume, ec);
    const fs::path source = PackageDir(g);
    for (const char* file : {"ArcadeInfo.xml", "icon.png"})
      fs::copy_file(source / file, volume / file, fs::copy_options::overwrite_existing, ec);
    const uint64_t size = dash::content::InstalledSize(g);
    const auto header = PackageHeader(g);
    auto* entry = ContentEntry(fs::path("0000000000000000") / rel, true);
    if (!entry) fs::create_directories((shared / rel).parent_path(), ec);  // disque non monté : fichier hôte seul
    std::ofstream out(shared / rel, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(header.data()), std::streamsize(header.size()));
    out.close();
    // Fichier creux à la taille du jeu, sans occuper le disque : c'est la taille que le Stockage affiche.
    fs::resize_file(shared / rel, header.size() + size, ec);
    if (entry) entry->update();  // taille vue par le VFS
    if (!out) {
      RTLOG_ERROR("[dash] bibliothèque : paquet {} non écrit", (shared / rel).string());
      continue;
    }
    kept.insert(rel);
    RTLOG_INFO("[dash] bibliothèque : jeu {:08X} « {} » installé comme paquet {}", g.title_id, g.name, name);
  }
  // Jeux retirés de la bibliothèque : seuls les paquets de l'hôte (préfixe) sont supprimés.
  std::vector<fs::path> stale;
  for (fs::recursive_directory_iterator it(shared, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path rel = it->path().lexically_relative(shared);
    if (it->is_regular_file(ec) && it->path().filename().string().rfind(kPrefix, 0) == 0 && !kept.count(rel)) stale.push_back(rel);
  }
  for (const auto& rel : stale) {
    if (auto* entry = ContentEntry(fs::path("0000000000000000") / rel, false)) entry->Delete();
    fs::remove(shared / rel, ec);
    fs::remove_all(root / ".stfs" / "0000000000000000" / rel, ec);
    RTLOG_INFO("[dash] bibliothèque : paquet {} retiré", rel.string());
  }
}

}  // namespace dash::library

// XamContentCreateInternal(racine, XCONTENT_AGGREGATE_DATA*, indicateurs, &disposition, &licences, cache, taille, overlapped)
RT_HOOK_RAW(__imp__XamContentCreateInternal) {
  DASH_XAM_TITLE(XamContentCreateInternal);
  // Paquets fabriqués par l'hôte (xdlib_) : montés par l'hôte, XAM refuse d'ouvrir le contenu d'un autre titre (erreur 5). Tout le
  // reste (profils, sauvegardes, contenus des jeux) est à XAM.
  if (dash::xamredir::ContentViaXam() && !(ctx.r4.u32 && dash::library::IsHostPackage(base + ctx.r4.u32)) &&
      dash::xamredir::WaitXam() && dash::xamredir::CallXamExport("XamContentCreateInternal", ctx, base))
    return;
  uint32_t root_ptr = ctx.r3.u32, content = ctx.r4.u32, flags = ctx.r5.u32, disp = ctx.r6.u32, lic = ctx.r7.u32,
           ov = ctx.r10.u32;
  if (root_ptr && content) {
    std::string root(reinterpret_cast<const char*>(base + root_ptr));
    uint32_t r = 0;
    if (dash::library::TryMount(root, base + content, flags, &r)) {
      auto put = [&](uint32_t a, uint32_t v) {
        if (a) *reinterpret_cast<uint32_t*>(base + a) = __builtin_bswap32(v);
      };
      put(disp, 2);          // ouvert (existant)
      put(lic, 0xFFFFFFFFu);  // toutes les licences
      if (ov) {
        runtime::system::kernel_state()->CompleteOverlappedImmediate(ov, r);
        r = 0x3E5;  // ERROR_IO_PENDING
      }
      ctx.r3.u64 = r;
      return;
    }
  }
  runtime::ppc::HostToGuestFunction<runtime::kernel::xam::XamContentCreateInternal_entry>(ctx, base);
}

// Licence du titre : toutes les copies sont traitées comme des jeux complets (bit 0), y compris les dossiers extraits,
// qui n'ont plus l'en-tête de paquet portant la licence. RT_LICENSE_MASK=0 rend la version d'essai. Sans
// DASH_XAM_TITLE : XAM recompilé hébergé par le jeu répondrait « aucune licence ».
// XamContentGetLicenseMask(&masque, overlapped)
RT_HOOK_RAW(__imp__XamContentGetLicenseMask) {
  const uint32_t mask_ptr = ctx.r3.u32, ov = ctx.r4.u32;
  const char* env = std::getenv("RT_LICENSE_MASK");
  const uint32_t mask = env && *env ? static_cast<uint32_t>(std::strtoul(env, nullptr, 0)) : 1u;
  if (mask_ptr) *reinterpret_cast<uint32_t*>(base + mask_ptr) = __builtin_bswap32(mask);
  RTLOG_INFO("[dash] XamContentGetLicenseMask -> {:08X}", mask);
  if (ov) {
    runtime::system::kernel_state()->CompleteOverlappedImmediate(ov, 0);
    ctx.r3.u64 = 0x3E5;  // ERROR_IO_PENDING
    return;
  }
  ctx.r3.u64 = 0;
}

RT_HOOK_RAW(__imp__XamContentClose) {
  DASH_XAM_TITLE(XamContentClose);
  if (ctx.r3.u32) {
    std::string root(reinterpret_cast<const char*>(base + ctx.r3.u32));
    if (dash::library::TryUnmount(root)) {
      uint32_t ov = ctx.r4.u32;
      if (ov) {
        runtime::system::kernel_state()->CompleteOverlappedImmediate(ov, 0);
        ctx.r3.u64 = 0x3E5;
      } else {
        ctx.r3.u64 = 0;
      }
      return;
    }
  }
  if (dash::xamredir::ContentViaXam() && dash::xamredir::WaitXam() && dash::xamredir::CallXamExport("XamContentClose", ctx, base)) return;
  runtime::ppc::HostToGuestFunction<runtime::kernel::xam::XamContentClose_entry>(ctx, base);
}

// XamContentLaunchImageInternal(XCONTENT_AGGREGATE_DATA*, indicateurs) : « Play Game » d'un jeu de « My Games »
// (sub_921A6128). Jeu construit : superviseur + retour au Dashboard, ne revient pas. Sinon (construction, refus, suivi),
// LaunchGame revient et le Dashboard reste en place (contrairement au hub, il ne reste pas noir) ; il lit E_FAIL comme un
// lancement raté et demande sa boîte d'erreur, refermée sans affichage (DismissNextMessageBox).
RT_HOOK_RAW(__imp__XamContentLaunchImageInternal) {
  DASH_XAM_TITLE(XamContentLaunchImageInternal);
  uint32_t content = ctx.r3.u32;
  RTLOG_INFO("[dash] XamContentLaunchImageInternal(contenu={:#x}, indicateurs={:#x})", content, ctx.r4.u32);
  if (content) {
    uint32_t title = __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + content + 0x140));
    if (auto g = dash::launch::Find(title)) {
      if (dash::launch::LaunchGame(*g)) dash::xamredir::DismissNextMessageBox();
    }
  }
  ctx.r3.u64 = 0x80004005u;  // E_FAIL
}

// Kinect/Metro : variante Ex (contenu, indicateurs, masque) de « Play Game » ; même traitement.
RT_HOOK_RAW(__imp__XamContentLaunchImageInternalEx) {
  DASH_XAM_TITLE(XamContentLaunchImageInternalEx);
  uint32_t content = ctx.r3.u32;
  RTLOG_INFO("[dash] XamContentLaunchImageInternalEx(contenu={:#x}, indicateurs={:#x}, {:#x})", content, ctx.r4.u32,
              ctx.r5.u32);
  if (content) {
    uint32_t title = __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + content + 0x140));
    if (auto g = dash::launch::Find(title)) {
      if (dash::launch::LaunchGame(*g)) dash::xamredir::DismissNextMessageBox();
    }
  }
  ctx.r3.u64 = 0x80004005u;  // E_FAIL
}
