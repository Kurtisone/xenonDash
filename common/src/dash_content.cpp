// dash - contenu des jeux (sauvegardes, téléchargements, démos...) lu dans l'arbre du profil.
//
// Données : assets/profiles/<XUID>/Content/<TitleID>/<ContentType>/<fichier STFS>
// (et assets/profiles/0000000000000000/Content/... pour le contenu partagé), comme sur le disque dur
// de la console : Content/<XUID>/<TitleID>/<ContentType>/<paquet>. L'en-tête STFS (CON/LIVE/PIRS) donne
// le nom affiché, la description, la miniature, le type et le TitleID (tools/content_import.py).
//
// Appels du Dashboard 6770 (relevés dans le code recompilé) :
//   XamContentAggregateCreateEnumerator(xuid, appareil, type, titre, &handle)
//       r3 = XUID (0 = profil local), r4 = appareil (0 = tous), r5 = type de contenu (-1 = tous),
//       r6 = TitleID (0 = tous), r7 = &handle. Éléments XCONTENT_AGGREGATE_DATA (0x148 octets).
//   XamContentCreateEnumeratorInternal(utilisateur, appareil, type, titre, indicateurs, nombre,
//                                      &taille_tampon, &handle)   éléments XCONTENT_DATA (0x134 octets)
//   XamContentCreateEnumerator(utilisateur, appareil, type, indicateurs, nombre, &taille, &handle)

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "dash_export.h"
#include "dash_launch.h"

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/runtime.h>
#include <runtime/string/utf8.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xam/content_manager.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xtypes.h>
#include <runtime/types.h>
#include "dash_xam_redirect.h"
#include "dash_xam_runtime.h"

namespace dash::achievements {
std::u16string Utf8ToUtf16(const std::string& s);
}

namespace dash::profile {
std::filesystem::path ProfileDir(uint64_t xuid);
uint64_t LocalXuid();
std::string Gamertag();
}  // namespace dash::profile

namespace dash::library {
void SyncPackages();  // dash_library.cpp
}

namespace dash::disc {
std::vector<uint8_t> IconFor(const launch::Game& g);
}

namespace dash::content {

using namespace runtime;

constexpr uint32_t kDeviceHdd = 1;  // identifiant du disque dur factice du runtime (DummyDeviceId::HDD)
constexpr uint32_t kAnyType = 0xFFFFFFFF;

struct Item {
  uint64_t xuid = 0;  // 0 = contenu partagé
  uint32_t title_id = 0;
  uint32_t type = 0;
  std::string file_name;  // nom du paquet sur le disque
  std::u16string name;    // nom affiché
  std::u16string desc;
  std::u16string title_name;  // nom du jeu porté par l'en-tête (+0x1691)
  std::vector<uint8_t> thumb;  // PNG
  uint64_t file_size = 0;
  std::filesystem::path path;  // vide pour le paquet de profil virtuel
};

constexpr uint32_t kTypeGamerProfile = 0x10000;
constexpr uint32_t kTypeSavedGame = 1;
constexpr uint32_t kTitleDash = 0xFFFE07D1;

namespace {

uint32_t BE32(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

std::u16string WStr(const uint8_t* p, size_t bytes) {
  std::u16string s;
  for (size_t i = 0; i + 1 < bytes; i += 2) {
    char16_t c = char16_t((p[i] << 8) | p[i + 1]);
    if (!c) break;
    s.push_back(c);
  }
  return s;
}

// Lit l'en-tête d'un paquet STFS ; faux si ce n'en est pas un.
bool ReadHeader(const std::filesystem::path& path, Item& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  std::vector<uint8_t> h(0x171A + 0x4000);
  f.read(reinterpret_cast<char*>(h.data()), h.size());
  size_t got = size_t(f.gcount());
  if (got < 0x171A) return false;
  if (std::memcmp(h.data(), "CON ", 4) && std::memcmp(h.data(), "LIVE", 4) && std::memcmp(h.data(), "PIRS", 4)) return false;
  out.type = BE32(&h[0x344]);
  out.title_id = BE32(&h[0x360]);
  // 18 langues de 0x80 octets : première non vide (l'anglais est en tête).
  for (int i = 0; i < 18 && out.name.empty(); i++) out.name = WStr(&h[0x411 + i * 0x80], 0x80);
  for (int i = 0; i < 18 && out.desc.empty(); i++) out.desc = WStr(&h[0xD11 + i * 0x80], 0x80);
  out.title_name = WStr(&h[0x1691], 0x80);
  uint32_t tsize = BE32(&h[0x1712]);
  if (tsize && tsize <= 0x4000 && 0x171A + tsize <= got) out.thumb.assign(h.begin() + 0x171A, h.begin() + 0x171A + tsize);
  std::error_code ec;
  out.file_size = std::filesystem::file_size(path, ec);
  out.path = path;
  return true;
}

// Propriétaires : dossiers dont le nom est un XUID (16 chiffres hexadécimaux, non nul) sous `root`.
std::vector<uint64_t> Owners(const std::filesystem::path& root) {
  std::vector<uint64_t> out;
  std::error_code ec;
  for (auto& e : std::filesystem::directory_iterator(root, ec)) {
    const std::string n = e.path().filename().string();
    if (!e.is_directory(ec) || n.size() != 16 || n.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) continue;
    if (const uint64_t x = std::strtoull(n.c_str(), nullptr, 16)) out.push_back(x);
  }
  return out;
}

// Gamertag du compte d'un profil : profiles/<XUID>/Account = 24 octets d'en-tête local (kernel_obfuscate.cpp) puis
// X_XAMACCOUNTINFO, gamertag UTF-16BE à +8. Vide si illisible.
std::u16string AccountGamertag(uint64_t xuid) {
  std::ifstream f(profile::ProfileDir(xuid) / "Account", std::ios::binary);
  char head[8] = {};
  uint8_t tag[32] = {};
  if (!f.read(head, sizeof(head)) || std::memcmp(head, "XDASHOBF", 8) != 0) return {};
  if (!f.seekg(24 + 8) || !f.read(reinterpret_cast<char*>(tag), sizeof(tag))) return {};
  return WStr(tag, sizeof(tag));
}

// Volume d'un paquet écrit par XAM (kernel_stfs.cpp) : .stfs/<chemin du paquet sous Content>. Vide hors de Content.
std::filesystem::path VolumeOf(const std::filesystem::path& package) {
  const auto root = dash::xamrt::DataRoot();
  const auto rel = package.lexically_relative(root / "Content");
  if (rel.empty() || *rel.begin() == ".." || *rel.begin() == ".") return {};
  return root / ".stfs" / rel;
}

// Disque dur de la console, écrit par XAM recompilé : Content/<XUID>/<TitleID>/<type>/<paquet> (profils, sauvegardes des
// jeux). XUID 0 = contenu partagé.
void ScanConsole(std::vector<Item>& out) {
  namespace fs = std::filesystem;
  const fs::path root = dash::xamrt::DataRoot() / "Content";
  std::vector<uint64_t> owners = Owners(root);
  owners.push_back(0);
  std::error_code ec;
  for (uint64_t xuid : owners) {
    const std::string id = fmt::format("{:016X}", xuid);
    for (auto& t : fs::directory_iterator(root / id, ec)) {
      if (!t.is_directory(ec)) continue;
      const uint32_t tid = uint32_t(std::strtoul(t.path().filename().string().c_str(), nullptr, 16));
      for (auto& ty : fs::directory_iterator(t.path(), ec)) {
        if (!ty.is_directory(ec)) continue;
        const uint32_t type = uint32_t(std::strtoul(ty.path().filename().string().c_str(), nullptr, 16));
        for (auto& p : fs::directory_iterator(ty.path(), ec)) {
          Item it;
          if (!p.is_regular_file(ec) || !ReadHeader(p.path(), it)) continue;  // caches du système : pas des paquets
          it.xuid = xuid;
          it.title_id = tid;
          it.type = type;
          it.file_name = p.path().filename().string();
          if (type == kTypeGamerProfile && tid == kTitleDash) {
            if (auto tag = AccountGamertag(xuid); !tag.empty()) it.name = tag;  // l'en-tête du paquet porte le XUID
          } else {  // données dans le volume, le paquet n'a que son en-tête
            for (auto& f : fs::recursive_directory_iterator(VolumeOf(p.path()), ec))
              if (f.is_regular_file(ec)) it.file_size += f.file_size(ec);
          }
          if (it.name.empty()) it.name = std::u16string(it.file_name.begin(), it.file_name.end());
          out.push_back(std::move(it));
        }
      }
    }
  }
}

void ScanDir(uint64_t xuid, std::vector<Item>& out) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::path root = profile::ProfileDir(xuid) / "Content";
  for (auto& t : fs::directory_iterator(root, ec)) {
    if (!t.is_directory(ec)) continue;
    uint32_t tid = uint32_t(std::strtoul(t.path().filename().string().c_str(), nullptr, 16));
    for (auto& ty : fs::directory_iterator(t.path(), ec)) {
      if (!ty.is_directory(ec)) continue;
      uint32_t type = uint32_t(std::strtoul(ty.path().filename().string().c_str(), nullptr, 16));
      for (auto& p : fs::directory_iterator(ty.path(), ec)) {
        if (!p.is_regular_file(ec)) continue;
        Item it;
        if (!ReadHeader(p.path(), it)) {
          RTLOG_WARN("[dash] contenu ignoré (pas un paquet STFS) : {}", p.path().string());
          continue;
        }
        // Le dossier fait foi (comme sur la console) ; l'en-tête sert de repli.
        it.xuid = xuid;
        it.title_id = tid;
        it.type = type;
        it.file_name = p.path().filename().string();
        if (it.name.empty()) it.name = std::u16string(it.file_name.begin(), it.file_name.end());
        out.push_back(std::move(it));
      }
    }
  }
}

}  // namespace

// Taille d'un jeu de la bibliothèque : sa source (`recipe` : dossier, ISO, ou dossier du .xex), sinon `cwd`.
// Calculée une fois par source (un dossier extrait compte des milliers de fichiers).
uint64_t InstalledSize(const launch::Game& g) {
  namespace fs = std::filesystem;
  static std::mutex mutex;
  static std::map<std::string, uint64_t> cache;
  fs::path source = g.recipe.empty() ? g.cwd : g.recipe;
  if (source.empty()) return 0;
  std::lock_guard lock(mutex);
  if (auto it = cache.find(source.string()); it != cache.end()) return it->second;
  std::error_code ec;
  if (fs::is_regular_file(source, ec) && source.extension() == ".xex") source = source.parent_path();
  uint64_t size = 0;
  if (fs::is_regular_file(source, ec)) {
    size = fs::file_size(source, ec);
  } else {
    for (fs::recursive_directory_iterator f(source, fs::directory_options::skip_permission_denied, ec), end;
         !ec && f != end; f.increment(ec)) {
      std::error_code entry;
      if (f->is_regular_file(entry)) size += f->file_size(entry);
    }
  }
  return cache[(g.recipe.empty() ? g.cwd : g.recipe)] = size;
}

// Contenu filtré : titre 0 = tous, type kAnyType = tous. `every_owner` : celui de tous les profils (explorateur de
// stockage) ; sinon profil local et contenu partagé. Les profils eux-mêmes sont toujours tous listés.
std::vector<Item> List(uint32_t title_id, uint32_t type, bool every_owner) {
  std::vector<Item> all, out;
  uint64_t local = profile::LocalXuid();
  ScanDir(local, all);
  if (local != 0) ScanDir(0, all);
  if (every_owner) {
    for (uint64_t xuid : Owners(dash::xamrt::DataRoot() / "profiles"))
      if (xuid != local) ScanDir(xuid, all);
  }
  // Disque de la console : les profils sont toujours listés ; le reste suit la règle des propriétaires.
  const size_t before = all.size();
  ScanConsole(all);
  if (!every_owner) {
    all.erase(std::remove_if(all.begin() + before, all.end(),
                             [&](const Item& i) { return i.type != kTypeGamerProfile && i.xuid && i.xuid != local; }),
              all.end());
  }
  // Profil virtuel : seulement hors XAM recompilé (profil unique du HLE), et s'il n'a pas de paquet réel. En mode
  // profil XAM les paquets font foi : une console sans profil n'en montre aucun.
  const bool real = std::any_of(all.begin(), all.end(), [&](const Item& i) {
    return i.type == kTypeGamerProfile && i.title_id == kTitleDash && i.xuid == local;
  });
  if (local != 0 && !real && !dash::xamredir::ProfileModeXam()) {
    // Paquet du profil (Content/<XUID>/FFFE07D1/00010000/<XUID> sur la console). Le Dashboard bâtit sa
    // liste de profils (nom du propriétaire d'un contenu) à partir de ces éléments, via
    // XamProfileLoadAccountInfo : sans lui, tout contenu a pour propriétaire « Unknown Profile ».
    Item p;
    p.xuid = local;
    p.title_id = kTitleDash;
    p.type = kTypeGamerProfile;
    p.file_name = fmt::format("{:016X}", local);
    auto g = profile::Gamertag();
    p.name = std::u16string(g.begin(), g.end());
    all.push_back(std::move(p));
  }
  // Jeux du registre games.toml (Games Library : démos, Arcade, Xbox Originals...) : éléments virtuels, seulement
  // dans les énumérations, seulement avec `library = true` (« My Games » : voir dash_library.cpp et docs/technique.md).
  if (launch::LibraryEnabled()) {
    for (auto& g : launch::Games()) {
      Item v;
      // Jeu installé : contenu partagé (XUID 0), comme sur la console. Avec le XUID local, un changement de compte
      // rendait la liste déjà bâtie introuvable (« ! » dans le Stockage).
      v.xuid = 0;
      v.file_size = InstalledSize(g);
      v.title_id = g.title_id;
      v.type = g.content_type;
      v.file_name = fmt::format("{:08X}", g.title_id);
      v.name = achievements::Utf8ToUtf16(g.name);
      all.push_back(std::move(v));
    }
  }
  for (auto& it : all) {
    if (title_id && it.title_id != title_id) continue;
    if (type != kAnyType && it.type != type) continue;
    out.push_back(std::move(it));
  }
  std::sort(out.begin(), out.end(), [](const Item& a, const Item& b) {
    if (a.title_id != b.title_id) return a.title_id < b.title_id;
    if (a.type != b.type) return a.type < b.type;
    return a.name < b.name;
  });
  return out;
}

namespace {

template <typename T>
void FillData(T* d, const Item& it) {
  std::memset(d, 0, sizeof(T));
  d->device_id = kDeviceHdd;
  d->content_type = system::XContentType(it.type);
  d->set_display_name(it.name);
  d->set_file_name(it.file_name);
}

// --- Énumération agrégée (tous les jeux ou un jeu) ---------------------------------

// Élément réel : XCONTENT_AGGREGATE_DATA (0x148 octets) suivi de la taille du paquet (BE64, +0x148),
// que le Dashboard affiche (« File Size ») ; il copie 512 octets par élément. Le Dashboard Kinect (13604) lit aussi la fin de
// ces 512 octets (mot de 16 bits à +506 : la Game Library ignore l'élément si ses bits 0 ou 1 sont posés, sub_922ADC88) :
// l'élément fait donc 512 octets, à zéro au-delà de la taille (un élément plus court laissait lire la pile de l'appelant).
constexpr size_t kAggregateItemSize = 0x200;

// Nom du jeu : la bibliothèque, sinon celui que porte l'en-tête du paquet.
std::u16string TitleName(const Item& it) {
  for (auto& g : launch::Games())
    if (g.title_id == it.title_id) return achievements::Utf8ToUtf16(g.name);
  return it.title_name;
}

class AggregateEnumerator : public system::XStaticUntypedEnumerator {
 public:
  AggregateEnumerator(system::KernelState* ks) : XStaticUntypedEnumerator(ks, 1, kAggregateItemSize) {}
};

u32 XamContentAggregateCreateEnumerator_entry(u64 xuid, u32 device_id, u32 content_type, u32 title_id,
                                              mapped_u32 handle_out) {
  if (!handle_out) return X_E_INVALIDARG;
  auto e = system::make_object<AggregateEnumerator>(system::kernel_state());
  system::X_KENUMERATOR_CONTENT_AGGREGATE* extra;
  auto result = e->Initialize(0xFF, 0xFE, 0x2000E, 0x20010, 0, &extra);
  if (XFAILED(result)) return result;
  extra->magic = system::kXObjSignature;
  extra->handle = e->handle();

  size_t n = 0;
  if (device_id == 0 || device_id == kDeviceHdd) {
    for (auto& it : List(title_id, content_type, true)) {
      if (xuid && it.xuid && it.xuid != xuid) continue;
      auto* raw = e->AppendItem();
      auto* d = reinterpret_cast<system::xam::XCONTENT_AGGREGATE_DATA*>(raw);
      std::memset(raw, 0, kAggregateItemSize);
      FillData(d, it);
      d->xuid = it.xuid;
      d->title_id = it.title_id;
      *reinterpret_cast<be<uint64_t>*>(raw + 0x148) = it.file_size;
      // +0x158 : nom du jeu, titre du groupe dans l'explorateur de stockage (« Unknown Game » sinon ; sub_922D3268). +506 reste nul.
      const std::u16string game = TitleName(it);
      for (size_t i = 0; i < game.size() && i < 80; i++)
        *reinterpret_cast<be<uint16_t>*>(raw + 0x158 + 2 * i) = static_cast<uint16_t>(game[i]);
      n++;
    }
  }
  RTLOG_INFO("[dash] XamContentAggregateCreateEnumerator(xuid={:#x}, appareil={}, type={:#x}, titre={:08X}) -> {} éléments",
              uint64_t(xuid), uint32_t(device_id), uint32_t(content_type), uint32_t(title_id), n);
  *handle_out = e->handle();
  return X_ERROR_SUCCESS;
}

// --- Énumération simple (XCONTENT_DATA) -------------------------------------------

u32 CreateSimple(u32 device_id, u32 content_type, u32 title_id, u32 items_per_enumerate,
                 mapped_u32 buffer_size_ptr, mapped_u32 handle_out, const char* who) {
  if (!handle_out || !items_per_enumerate) return X_E_INVALIDARG;
  if (buffer_size_ptr) *buffer_size_ptr = uint32_t(sizeof(system::xam::XCONTENT_DATA) * items_per_enumerate);
  auto e = system::make_object<system::XStaticEnumerator<system::xam::XCONTENT_DATA>>(
      system::kernel_state(), items_per_enumerate);
  auto result = e->Initialize(0xFF, 0xFE, 0x20005, 0x20007, 0);
  if (XFAILED(result)) return result;
  size_t n = 0;
  if (device_id == 0 || device_id == kDeviceHdd) {
    for (auto& it : List(title_id, content_type, false)) {
      FillData(e->AppendItem(), it);
      n++;
    }
  }
  RTLOG_INFO("[dash] {}(appareil={}, type={:#x}, titre={:08X}, nombre={}) -> {} éléments", who,
              uint32_t(device_id), uint32_t(content_type), uint32_t(title_id), uint32_t(items_per_enumerate), n);
  *handle_out = e->handle();
  return X_ERROR_SUCCESS;
}

u32 XamContentCreateEnumeratorInternal_entry(u32 user_index, u32 device_id, u32 content_type, u32 title_id,
                                             u32 flags, u32 items_per_enumerate, mapped_u32 buffer_size_ptr,
                                             mapped_u32 handle_out) {
  (void)user_index; (void)flags;
  return CreateSimple(device_id, content_type, title_id, items_per_enumerate, buffer_size_ptr, handle_out,
                      "XamContentCreateEnumeratorInternal");
}

u32 XamContentCreateEnumerator_entry(u32 user_index, u32 device_id, u32 content_type, u32 flags,
                                     u32 items_per_enumerate, mapped_u32 buffer_size_ptr, mapped_u32 handle_out) {
  (void)user_index; (void)flags;
  return CreateSimple(device_id, content_type, 0, items_per_enumerate, buffer_size_ptr, handle_out,
                      "XamContentCreateEnumerator");
}

// --- Métadonnées d'un paquet --------------------------------------------------------
//
// XamContentGetMetaDataInternal(élément, tampon, 0) : élément = XCONTENT_AGGREGATE_DATA (0x148 octets,
//   celui de l'énumération), tampon de 0x93D6 octets = l'en-tête STFS de 0x344 à 0x971A (type de contenu,
//   TitleID à +0x1C, noms à +0xCD, descriptions à +0xFCD, miniature à +0x13D6...). Renvoie 0 ou une erreur.
// XamContentGetLocalizedString(métadonnées, nom, nb_car_nom, description, nb_car_description) : copie
//   le nom affiché et la description (UTF-16BE) dans les tampons non nuls.

constexpr uint32_t kMetaStart = 0x344, kMetaEnd = 0x971A, kMetaSize = kMetaEnd - kMetaStart;
static_assert(kMetaSize == 0x93D6);

// Nom du jeu (+0x1691) : l'explorateur de stockage le lit dans les métadonnées d'un élément par jeu (« Unknown Game » s'il
// manque : élément virtuel de la bibliothèque, paquet écrit par un jeu recompilé) ; il est repris de la bibliothèque.
static void FillTitleName(uint8_t* meta, uint32_t title_id) {
  uint8_t* out = meta + 0x1691 - kMetaStart;
  if (out[0] || out[1]) return;
  for (auto& g : launch::Games()) {
    if (g.title_id != title_id) continue;
    const auto name = achievements::Utf8ToUtf16(g.name);
    for (size_t i = 0; i < name.size() && i < 0x3F; i++) {
      out[i * 2] = uint8_t(name[i] >> 8);
      out[i * 2 + 1] = uint8_t(name[i]);
    }
    return;
  }
}

u32 XamContentGetMetaDataInternal_entry(mapped_void item_ptr, mapped_void out, u32 flags) {
  (void)flags;
  if (!item_ptr || !out) return X_E_INVALIDARG;
  auto* d = static_cast<system::xam::XCONTENT_AGGREGATE_DATA*>(static_cast<void*>(item_ptr));
  std::string file = d->file_name();
  uint32_t type = uint32_t(system::XContentType(d->content_type));
  uint32_t title = uint32_t(d->title_id);
  const uint64_t owner = uint64_t(d->xuid);  // deux profils peuvent avoir un paquet de même nom
  for (auto& it : List(title, type, true)) {
    if (it.file_name != file || (owner && it.xuid && it.xuid != owner)) continue;
    auto* m = static_cast<uint8_t*>(static_cast<void*>(out));
    std::memset(m, 0, kMetaSize);
    if (it.path.empty()) {  // paquet de profil virtuel : en-tête minimal
      auto put32 = [&](size_t o, uint32_t v) { for (int i = 0; i < 4; i++) m[o + i] = uint8_t(v >> (24 - 8 * i)); };
      put32(0, it.type);
      put32(0x360 - kMetaStart, it.title_id);
      for (size_t i = 0; i < it.name.size() && i < 0x3F; i++) {
        m[0x411 - kMetaStart + i * 2] = uint8_t(it.name[i] >> 8);
        m[0x411 - kMetaStart + i * 2 + 1] = uint8_t(it.name[i]);
      }
      FillTitleName(m, it.title_id);
      // Vignette du jeu de la bibliothèque (en-tête : tailles à +0x1712 / +0x1716, images à +0x171A / +0x571A).
      if (auto g = launch::Find(it.title_id)) {
        const auto icon = dash::disc::IconFor(*g);
        if (!icon.empty() && icon.size() <= 0x4000) {
          put32(0x1712 - kMetaStart, uint32_t(icon.size()));
          put32(0x1716 - kMetaStart, uint32_t(icon.size()));
          std::memcpy(m + 0x171A - kMetaStart, icon.data(), icon.size());
          std::memcpy(m + 0x571A - kMetaStart, icon.data(), icon.size());
        }
      }
      return X_ERROR_SUCCESS;
    }
    std::ifstream f(it.path, std::ios::binary);
    f.seekg(kMetaStart);
    f.read(reinterpret_cast<char*>(m), kMetaSize);
    FillTitleName(m, it.title_id);
    if (it.type == kTypeGamerProfile && it.title_id == kTitleDash) {  // nom affiché : le gamertag, pas le XUID de l'en-tête
      uint8_t* name = m + 0x411 - kMetaStart;
      std::memset(name, 0, 0x80);
      for (size_t i = 0; i < it.name.size() && i < 0x3F; i++) {
        name[i * 2] = uint8_t(it.name[i] >> 8);
        name[i * 2 + 1] = uint8_t(it.name[i]);
      }
    }
    return X_ERROR_SUCCESS;
  }
  RTLOG_WARN("[dash] XamContentGetMetaDataInternal : '{}' (titre {:08X}, type {:#x}) introuvable", file, title, type);
  return X_ERROR_FILE_NOT_FOUND;
}

void CopyLocalized(const uint8_t* meta, size_t offset, be<uint16_t>* out, u32 chars) {
  if (!out || !chars) return;
  std::u16string s;
  for (int i = 0; i < 18 && s.empty(); i++) s = WStr(meta + offset + i * 0x80, 0x80);
  size_t n = std::min<size_t>(s.size(), chars - 1);
  for (size_t i = 0; i < n; i++) out[i] = uint16_t(s[i]);
  out[n] = 0;
}

u32 XamContentGetLocalizedString_entry(mapped_void meta_ptr, mapped_void name, u32 name_chars,
                                       mapped_void desc, u32 desc_chars) {
  if (!meta_ptr) return X_E_INVALIDARG;
  auto* meta = static_cast<const uint8_t*>(static_cast<void*>(meta_ptr));
  CopyLocalized(meta, 0x411 - kMetaStart, static_cast<be<uint16_t>*>(static_cast<void*>(name)), name_chars);
  CopyLocalized(meta, 0xD11 - kMetaStart, static_cast<be<uint16_t>*>(static_cast<void*>(desc)), desc_chars);
  return X_ERROR_SUCCESS;
}

// --- Suppression d'un profil --------------------------------------------------------
// Export de XAM recompilé qui déconnecte et oublie le compte : XamProfileDelete(périphérique, XUID) efface aussi tout
// Content/<XUID> ; XamContentDeleteInternal(élément, 0) n'efface que le paquet du profil. Sans XAM (mode HLE) : rien à appeler, succès.
static uint32_t XamForgetProfile(const char* name, uint64_t r3, uint64_t r4) {
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts || !dash::xamredir::ProfileModeXam()) return X_ERROR_SUCCESS;
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x400;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  const bool called = dash::xamredir::CallXamExport(name, ctx, system::kernel_state()->memory()->virtual_membase());
  RTLOG_INFO("[dash] {}({:#x}, {:016X}) de XAM recompilé {} -> {:#x}", name, r3, r4, called ? "appelé" : "absent", ctx.r3.u32);
  return called ? ctx.r3.u32 : uint32_t(X_ERROR_SUCCESS);
}

// « Delete Profile Only » : paquet et volume (profiles/<XUID> sauf son dossier Content), les sauvegardes restent.
// « Delete Profile and Items » (with_items) : tout ce qui appartient à ce compte ; le contenu partagé (XUID 0) reste.
static bool RemoveProfileFiles(uint64_t xuid, bool with_items) {
  namespace fs = std::filesystem;
  if (!xuid) return false;  // XUID 0 = contenu partagé
  const std::string id = fmt::format("{:016X}", xuid);
  const fs::path root = dash::xamrt::DataRoot();
  const fs::path volume = profile::ProfileDir(xuid);
  std::error_code ec, failed;
  if (with_items) {
    for (const fs::path& dir : {root / "Content" / id, root / ".stfs" / id, volume}) {
      fs::remove_all(dir, ec);
      if (ec) failed = ec;
    }
  } else {
    fs::remove(root / "Content" / id / fmt::format("{:08X}", kTitleDash) / fmt::format("{:08X}", kTypeGamerProfile) / id, failed);
    for (auto& e : fs::directory_iterator(volume, ec))
      if (e.path().filename() != "Content") {
        std::error_code rm;
        fs::remove_all(e.path(), rm);
      }
    fs::remove(volume, ec);  // seulement s'il est vide
  }
  if (failed) {
    RTLOG_WARN("[dash] profil {} : suppression incomplète ({})", id, failed.message());
    return false;
  }
  RTLOG_INFO("[dash] profil {} supprimé{}", id, with_items ? " avec ses éléments" : "");
  dash::xamredir::Notify(0x0000000B, 0);  // liste du stockage
  return true;
}

// --- Suppression ------------------------------------------------------------------
// XamContentDeleteInternal(élément, overlapped) : supprime le paquet (ou renvoie une erreur).
u32 XamContentDeleteInternal_entry(mapped_void item_ptr, u32 overlapped) {
  X_RESULT result = X_ERROR_FILE_NOT_FOUND;
  if (item_ptr) {
    auto* d = static_cast<system::xam::XCONTENT_AGGREGATE_DATA*>(static_cast<void*>(item_ptr));
    std::string file = d->file_name();
    uint32_t type = uint32_t(system::XContentType(d->content_type));
    uint32_t title = uint32_t(d->title_id);
    const uint64_t owner = uint64_t(d->xuid);
    for (auto& it : List(title, type, true)) {
      if (it.file_name != file || (owner && it.xuid && it.xuid != owner)) continue;
      if (it.path.empty()) { result = X_ERROR_ACCESS_DENIED; break; }  // élément virtuel
      // Profil (« Delete Profile Only ») : XAM recompilé d'abord, puis le paquet et son volume.
      if (it.type == kTypeGamerProfile && it.title_id == kTitleDash) {
        XamForgetProfile("XamContentDeleteInternal", item_ptr.guest_address(), 0);
        std::error_code rm;
        std::filesystem::remove(it.path, rm);  // paquet hors de Content/ (profiles/<XUID>/Content)
        result = !rm && RemoveProfileFiles(it.xuid, false) ? X_ERROR_SUCCESS : X_ERROR_ACCESS_DENIED;
        break;
      }
      std::error_code ec;
      const auto volume = VolumeOf(it.path);
      std::filesystem::remove(it.path, ec);
      result = ec ? X_ERROR_ACCESS_DENIED : X_ERROR_SUCCESS;
      if (!ec && !volume.empty()) std::filesystem::remove_all(volume, ec);  // données du paquet
      RTLOG_INFO("[dash] XamContentDeleteInternal : {} -> {:#x}", it.path.string(), uint32_t(result));
      break;
    }
  }
  if (overlapped) {
    system::kernel_state()->CompleteOverlappedImmediate(overlapped, result);
    return X_ERROR_IO_PENDING;
  }
  return result;
}

// --- Copie et déplacement -----------------------------------------------------------
// XamContentCopyInternal / XamContentMoveInternal(&nouveau_propriétaire ou 0, &appareil_destination ou 0,
//   élément, routine, contexte, 0, overlapped) : relevé dans l'explorateur de stockage. Le premier pointeur
//   n'est donné que si l'utilisateur n'est pas déjà propriétaire (« vous deviendrez le nouveau propriétaire »),
//   le second que si l'appareil change. Un seul disque est inscriptible : les autres appareils (lecteur
//   optique factice) refusent l'écriture ; sur le disque, seul un changement de propriétaire est possible
//   (le paquet passe d'un profil à l'autre ; DLC partagés = XUID 0). Clé USB et dossier du PC (dash_export.cpp) :
//   copie d'une sauvegarde seule.
u32 CopyOrMove(mapped_void owner_ptr, mapped_void device_ptr, mapped_void item_ptr, u32 overlapped, bool move) {
  X_RESULT result = X_ERROR_FUNCTION_FAILED;
  const char* what = move ? "Move" : "Copy";
  if (item_ptr) {
    auto* d = static_cast<system::xam::XCONTENT_AGGREGATE_DATA*>(static_cast<void*>(item_ptr));
    std::string file = d->file_name();
    uint32_t type = uint32_t(system::XContentType(d->content_type));
    uint32_t title = uint32_t(d->title_id);
    uint32_t dest_device = device_ptr ? uint32_t(*static_cast<be<uint32_t>*>(static_cast<void*>(device_ptr))) : 0;
    bool has_owner = bool(owner_ptr);
    uint64_t new_owner = has_owner ? uint64_t(*static_cast<be<uint64_t>*>(static_cast<void*>(owner_ptr))) : 0;
    const uint64_t owner = uint64_t(d->xuid);
    for (auto& it : List(title, type, true)) {
      if (it.file_name != file || (owner && it.xuid && it.xuid != owner) || it.path.empty()) continue;
      if (exportsave::IsDestination(dest_device)) {
        if (move || it.type != kTypeSavedGame) { result = X_ERROR_ACCESS_DENIED; break; }
        exportsave::Save save{it.path, VolumeOf(it.path), string::to_utf8(TitleName(it)), it.file_name, it.title_id};
        if (!overlapped) return exportsave::Write(dest_device, save);
        // Écriture et vidage sur une clé : plusieurs secondes, hors du thread du Dashboard.
        system::kernel_state()->CompleteOverlappedDeferred(
            [dest_device, save = std::move(save)]() -> X_RESULT { return exportsave::Write(dest_device, save); }, overlapped);
        return X_ERROR_IO_PENDING;
      }
      // Un profil ne change pas de propriétaire ; un paquet de XAM a un en-tête et un volume liés à son propriétaire.
      if (it.type == kTypeGamerProfile || !VolumeOf(it.path).empty()) { result = X_ERROR_ACCESS_DENIED; break; }
      if (device_ptr && dest_device != kDeviceHdd) {
        result = X_ERROR_ACCESS_DENIED;  // appareil en lecture seule
      } else if (!has_owner || new_owner == it.xuid) {
        result = X_ERROR_ALREADY_EXISTS;  // même appareil, même propriétaire : rien à faire
      } else {
        namespace fs = std::filesystem;
        fs::path dest_dir = profile::ProfileDir(new_owner) / "Content" / fmt::format("{:08X}", it.title_id) /
                            fmt::format("{:08X}", it.type);
        std::error_code ec;
        fs::create_directories(dest_dir, ec);
        fs::path dest = dest_dir / it.file_name;
        if (fs::exists(dest, ec)) {
          result = X_ERROR_ALREADY_EXISTS;
        } else {
          if (move) fs::rename(it.path, dest, ec);
          else fs::copy_file(it.path, dest, ec);
          result = ec ? X_ERROR_ACCESS_DENIED : X_ERROR_SUCCESS;
        }
      }
      RTLOG_INFO("[dash] XamContent{}Internal : {} (propriétaire {:#x} -> {}, appareil -> {}) -> {:#x}", what,
                  it.path.string(), it.xuid, has_owner ? fmt::format("{:#x}", new_owner) : "inchangé",
                  device_ptr ? std::to_string(dest_device) : "inchangé", uint32_t(result));
      break;
    }
  }
  if (overlapped) {
    system::kernel_state()->CompleteOverlappedImmediate(overlapped, result);
    return X_ERROR_IO_PENDING;
  }
  return result;
}

u32 XamContentCopyInternal_entry(mapped_void owner, mapped_void device, mapped_void item, u32 routine, u32 context,
                                 u32 unused, u32 overlapped) {
  (void)routine; (void)context; (void)unused;
  return CopyOrMove(owner, device, item, overlapped, false);
}

u32 XamContentMoveInternal_entry(mapped_void owner, mapped_void device, mapped_void item, u32 routine, u32 context,
                                 u32 unused, u32 overlapped) {
  (void)routine; (void)context; (void)unused;
  return CopyOrMove(owner, device, item, overlapped, true);
}

// --- Comparaison de chaînes ---------------------------------------------------------
// XamUniSortCmpString(a, b, nb_car_max, indicateurs) : compare deux chaînes UTF-16BE (au plus nb_car_max
// caractères) ; < 0, 0 ou > 0. Le Dashboard s'en sert pour trier et regrouper la liste Games de
// l'explorateur de stockage : il y cherche le jeu par son nom avec une recherche dichotomique. Le stub du
// runtime renvoyait r3 (jamais 0), donc aucun regroupement : une ligne par paquet. Indicateur 1 = sans casse.
int32_t XamUniSortCmpString_entry(mapped_void a, mapped_void b, u32 max_chars, u32 flags) {
  auto* pa = static_cast<const be<uint16_t>*>(static_cast<void*>(a));
  auto* pb = static_cast<const be<uint16_t>*>(static_cast<void*>(b));
  if (!pa || !pb) return pa == pb ? 0 : (pa ? 1 : -1);
  for (uint32_t i = 0; i < max_chars; i++) {
    uint32_t ca = pa[i], cb = pb[i];
    if (flags & 1) {
      if (ca < 0x80) ca = uint32_t(std::tolower(int(ca)));
      if (cb < 0x80) cb = uint32_t(std::tolower(int(cb)));
    }
    if (ca != cb) return ca < cb ? -1 : 1;
    if (!ca) return 0;
  }
  return 0;
}

}  // namespace
}  // namespace dash::content

// Énumérateurs de contenu : avec XAM recompilé, les jeux de la bibliothèque sont d'abord mis à jour comme paquets de la console
// (dash_library.cpp), puis XAM énumère son disque.
#define DASH_CONTENT_ENUMERATOR(name)                                                                  \
  RT_HOOK_RAW(__imp__##name) {                                                                        \
    DASH_XAM_TITLE(name);                                                                              \
    if (dash::xamredir::ContentViaXam() && dash::xamredir::WaitXam()) {                                \
      dash::library::SyncPackages();                                                          \
      if (dash::xamredir::CallXamExport(#name, ctx, base)) return;                                     \
    }                                                                                                  \
    runtime::ppc::HostToGuestFunction<dash::content::name##_entry>(ctx, base);                             \
  }
DASH_CONTENT_ENUMERATOR(XamContentAggregateCreateEnumerator)
DASH_CONTENT_ENUMERATOR(XamContentCreateEnumeratorInternal)
DASH_XAM_FAMILY_HOOK(ContentViaXam, XamContentGetMetaDataInternal, dash::content::XamContentGetMetaDataInternal_entry)
DASH_XAM_FAMILY_HOOK(ContentViaXam, XamContentDeleteInternal, dash::content::XamContentDeleteInternal_entry)
DASH_XAM_FAMILY_HOOK(ContentViaXam, XamContentGetLocalizedString, dash::content::XamContentGetLocalizedString_entry)
// Copie et déplacement : XAM recompilé, sauf vers une destination d'exportation (inconnue de lui).
#define DASH_CONTENT_TRANSFER(name)                                                                    \
  RT_HOOK_RAW(__imp__##name) {                                                                        \
    const bool to_export = ctx.r4.u32 && dash::exportsave::IsDestination(                              \
        __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + ctx.r4.u32)));                     \
    if (!to_export) { DASH_XAM_FAMILY(ContentViaXam, name); }                                          \
    runtime::ppc::HostToGuestFunction<dash::content::name##_entry>(ctx, base);                             \
  }
DASH_CONTENT_TRANSFER(XamContentCopyInternal)
DASH_CONTENT_TRANSFER(XamContentMoveInternal)
DASH_XAM_FWD_HOOK(XamUniSortCmpString, dash::content::XamUniSortCmpString_entry)
DASH_CONTENT_ENUMERATOR(XamContentCreateEnumerator)

// « Delete Profile and Items » : le Dashboard appelle XamProfileDelete (les sauvegardes avec).
RT_HOOK_RAW(__imp__XamProfileDelete) {
  DASH_XAM_TITLE(XamProfileDelete);
  (void)base;
  const uint32_t device = ctx.r3.u32;
  const uint64_t xuid = ctx.r4.u64;
  uint32_t result = dash::content::XamForgetProfile("XamProfileDelete", device, xuid);
  // Sauf appareil refusé, XAM a oublié le compte même s'il n'a pas pu tout effacer : l'hôte finit.
  if (result != 0x8007048F) result = dash::content::RemoveProfileFiles(xuid, true) ? 0 : 0x80070005;  // ERROR_DEVICE_NOT_CONNECTED ; E_ACCESSDENIED
  ctx.r3.u64 = result;
}

// Fonctions encore en stub : journalisées (r3 conservé, comme RT_EXPORT_STUB).
#define DASH_LOG_STUB(name)                                                                              \
  RT_HOOK_RAW(__imp__##name) {                                                                          \
    (void)base;                                                                                          \
    RTLOG_INFO("[dash] " #name "(r3={:#x} r4={:#x} r5={:#x} r6={:#x} r7={:#x} r8={:#x}) STUB", ctx.r3.u64, \
                ctx.r4.u64, ctx.r5.u64, ctx.r6.u64, ctx.r7.u64, ctx.r8.u64);                             \
  }
// XamContentGetAttributesInternal(contenu XCONTENT_DATA*, attributs*, 0) : le Dashboard réserve 36 octets
// (sub_922293F0 : memset(+38364, 0, 36) dans l'enregistrement d'une tâche de chargement CLoaderTask) ; sans
// réussite de l'appel (sub_9222B550), la tâche échoue et « My Games » reste grisé. Contenu : zéros (voir docs/technique.md).
RT_HOOK_RAW(__imp__XamContentGetAttributesInternal) {
  DASH_XAM_FAMILY(ContentViaXam, XamContentGetAttributesInternal);
  DASH_XAM_TITLE(XamContentGetAttributesInternal);
  uint32_t out = ctx.r4.u32;
  if (out) std::memset(base + out, 0, 36);
  RTLOG_INFO("[dash] XamContentGetAttributesInternal(contenu={:#x}, attributs={:#x}, {:#x}) -> 0", ctx.r3.u32, out,
              ctx.r5.u32);
  ctx.r3.u64 = 0;
}
DASH_LOG_STUB(XamContentResolveInternal)
DASH_LOG_STUB(XamContentGetDefaultDevice)
DASH_LOG_STUB(XamContentOpenFileInternal)
