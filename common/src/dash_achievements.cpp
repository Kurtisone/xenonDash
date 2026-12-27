// dash - jeux joués, succès et images de jeu, lus dans les GPD du profil.
//
// Données : dash/assets/profiles/<XUID>/
//   FFFE07D1.gpd   liste des jeux joués (copiée d'un vrai profil, ou tools/make_test_gpd.py)
//   <TitleID>.gpd  succès et images de chaque jeu
//
// Appels du Dashboard 6770 (relevés dans le code recompilé) :
//   XamUserCreateTitlesPlayedEnumerator(0, utilisateur, xuid, départ, n, &taille, &handle)
//       puis XamEnumerate : 168 octets par jeu (0x28 de compteurs + nom UTF-16 sur 64 car.)
//   XamUserCreateAchievementEnumerator(titre, utilisateur, xuid, champs, départ, n, &taille, &handle)
//       puis XamEnumerate : X_ACHIEVEMENT_DETAILS (36 octets), chaînes après les structures
//   XamReadTile(type, titre, id, utilisateur, tampon, &taille, overlapped)

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <runtime/cvar.h>
#include "dash_launch.h"

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/user_module.h>
#include <runtime/system/xenumerator.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xtypes.h>
#include <runtime/types.h>

#include "dash_file.h"
#include "dash_gpd.h"
#include "dash_gpd_lang.h"
#include "dash_xam_redirect.h"

namespace dash::profile {
std::filesystem::path ProfileDir(uint64_t xuid);
uint64_t LocalXuid();
std::vector<uint8_t> LoadGamerPic(uint64_t xuid, bool small);
}  // namespace dash::profile

namespace dash::xconfig {
uint32_t Language();
}

namespace dash::disc {
std::vector<uint8_t> IconFor(const launch::Game& g);
}

namespace dash::achievements {

using namespace runtime;

// --- Données du profil, chargées une fois ---------------------------------------

struct ProfileData {
  bool loaded = false;
  gpd::File dash;                                  // FFFE07D1.gpd
  std::map<uint32_t, std::unique_ptr<gpd::File>> titles;  // <TitleID>.gpd
};

std::mutex g_mutex;
ProfileData g_data;

ProfileData& Data() {
  if (!g_data.loaded) {
    g_data.loaded = true;
    auto dir = profile::ProfileDir(profile::LocalXuid());
    if (g_data.dash.Load(dir / "FFFE07D1.gpd")) {
      for (auto& t : g_data.dash.Titles()) {
        auto f = std::make_unique<gpd::File>();
        if (f->Load(dir / fmt::format("{:08X}.gpd", t.title_id))) g_data.titles[t.title_id] = std::move(f);
      }
      RTLOG_INFO("[dash] GPD : {} jeux joués, {} fichiers de jeu", g_data.dash.Titles().size(),
                  g_data.titles.size());
    }
  }
  return g_data;
}

// Jeux de la bibliothèque jamais joués : pas d'entrée dans FFFE07D1.gpd (profil neuf, ou jeu ajouté depuis). Ils sont ajoutés
// en mémoire à la liste des jeux joués (nom, icône du registre ; 0 succès) pour apparaître dans Recent Games et les
// collections de la Games Library. La date de dernier lancement vient de <profil>/library_played.txt (« TitleID FILETIME »).
std::map<uint32_t, uint64_t> ReadPlayed(const std::filesystem::path& dir) {
  std::map<uint32_t, uint64_t> m;
  FILE* f = std::fopen((dir / "library_played.txt").string().c_str(), "r");
  if (!f) return m;
  unsigned id;
  unsigned long long ft;
  while (std::fscanf(f, "%x %llu", &id, &ft) == 2) m[id] = ft;
  std::fclose(f);
  return m;
}

std::u16string Utf8ToUtf16(const std::string& s) {
  std::u16string u;
  for (size_t i = 0; i < s.size();) {
    uint32_t c = uint8_t(s[i]);
    int n = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    c = n == 0 ? c : (c & (0x3F >> n));
    for (int k = 0; k < n && i + 1 + k < s.size(); k++) c = (c << 6) | (uint8_t(s[i + 1 + k]) & 0x3F);
    i += 1 + n;
    if (c >= 0x10000) {
      c -= 0x10000;
      u += char16_t(0xD800 + (c >> 10));
      u += char16_t(0xDC00 + (c & 0x3FF));
    } else {
      u += char16_t(c);
    }
  }
  return u;
}

std::vector<gpd::TitlePlayed> AllTitles() {
  auto titles = Data().dash.Titles();
  auto played = ReadPlayed(profile::ProfileDir(profile::LocalXuid()));
  for (auto& g : launch::Games()) {
    auto it = std::find_if(titles.begin(), titles.end(), [&](auto& t) { return t.title_id == g.title_id; });
    if (it != titles.end()) {
      if (played.count(g.title_id) && played[g.title_id] > it->last_played) it->last_played = played[g.title_id];
      continue;
    }
    gpd::TitlePlayed t;
    t.title_id = g.title_id;
    t.last_played = played.count(g.title_id) ? played[g.title_id] : 0;
    t.name = Utf8ToUtf16(g.name);
    titles.push_back(std::move(t));
  }
  return titles;
}

const gpd::File* TitleGpd(uint32_t title_id) {
  auto& d = Data();
  auto it = d.titles.find(title_id);
  return it == d.titles.end() ? nullptr : it->second.get();
}

void PutW(be<uint16_t>* out, const std::u16string& s, size_t max_chars) {
  size_t n = std::min(s.size(), max_chars - 1);
  for (size_t i = 0; i < n; i++) out[i] = uint16_t(s[i]);
  for (size_t i = n; i < max_chars; i++) out[i] = 0;
}

// --- Jeux joués -------------------------------------------------------------------

#pragma pack(push, 4)
struct TitlePlayedItem {  // 168 octets
  be<uint32_t> title_id;
  be<uint32_t> achievements_possible;
  be<uint32_t> achievements_earned;
  be<uint32_t> gamerscore_total;
  be<uint32_t> gamerscore_earned;
  be<uint16_t> reserved;
  uint8_t avatar_awards[6];
  be<uint32_t> flags;
  be<uint32_t> last_played_hi;
  be<uint32_t> last_played_lo;
  be<uint16_t> name[64];
};
#pragma pack(pop)
static_assert(sizeof(TitlePlayedItem) == 168);

u32 XamUserCreateTitlesPlayedEnumerator_entry(u32 title_id, u32 user_index, u64 xuid, u32 offset,
                                              u32 count, mapped_u32 buffer_size, mapped_u32 handle) {
  (void)title_id; (void)xuid;
  if (!count || !buffer_size || !handle) return X_ERROR_INVALID_PARAMETER;
  if (user_index >= 4) return X_ERROR_INVALID_PARAMETER;
  std::lock_guard lock(g_mutex);
  auto titles = AllTitles();
  // Les plus récents d'abord, comme sur la console.
  std::sort(titles.begin(), titles.end(),
            [](auto& a, auto& b) { return a.last_played > b.last_played; });

  auto e = system::make_object<system::XStaticUntypedEnumerator>(system::kernel_state(), count,
                                                                 sizeof(TitlePlayedItem));
  auto result = e->Initialize(user_index, 0xFE, 0x23004, 0x23005, 0);
  if (XFAILED(result)) return result;
  for (size_t i = offset; i < titles.size(); i++) {
    const auto& t = titles[i];
    auto* item = reinterpret_cast<TitlePlayedItem*>(e->AppendItem());
    std::memset(item, 0, sizeof(*item));
    item->title_id = t.title_id;
    item->achievements_possible = t.achievements_possible;
    item->achievements_earned = t.achievements_earned;
    item->gamerscore_total = t.gamerscore_total;
    item->gamerscore_earned = t.gamerscore_earned;
    item->reserved = t.reserved;
    std::memcpy(item->avatar_awards, t.avatar, 6);
    item->flags = t.flags;
    item->last_played_hi = uint32_t(t.last_played >> 32);
    item->last_played_lo = uint32_t(t.last_played);
    PutW(item->name, t.name, 64);
  }
  *buffer_size = uint32_t(count * sizeof(TitlePlayedItem));
  *handle = e->handle();
  RTLOG_INFO("[dash] XamUserCreateTitlesPlayedEnumerator -> {} jeux", titles.size());
  return X_ERROR_SUCCESS;
}

// --- Succès -----------------------------------------------------------------------

struct AchievementDetails {  // X_ACHIEVEMENT_DETAILS, 36 octets
  be<uint32_t> id;
  be<uint32_t> label_ptr;
  be<uint32_t> description_ptr;
  be<uint32_t> unachieved_ptr;
  be<uint32_t> image_id;
  be<uint32_t> gamerscore;
  be<uint32_t> unlock_time_hi;
  be<uint32_t> unlock_time_lo;
  be<uint32_t> flags;
};
static_assert(sizeof(AchievementDetails) == 36);
constexpr size_t kStringBufferSize = 464;  // par succès, comme le runtime

class AchievementEnumerator : public system::XEnumerator {
 public:
  AchievementEnumerator(system::KernelState* ks, size_t per_enumerate, uint32_t fields,
                        std::vector<gpd::Achievement> items)
      : XEnumerator(ks, per_enumerate,
                    sizeof(AchievementDetails) + ((fields & 7) ? kStringBufferSize : 0)),
        fields_(fields), items_(std::move(items)) {}

  uint32_t WriteItems(uint32_t buffer_ptr, uint8_t* buffer_data, uint32_t* written) override {
    size_t count = std::min(items_.size() - next_, items_per_enumerate());
    if (!count) return X_ERROR_NO_MORE_FILES;
    auto* details = reinterpret_cast<AchievementDetails*>(buffer_data);
    size_t str_off = items_per_enumerate() * sizeof(AchievementDetails);
    uint32_t str_ptr = buffer_ptr + uint32_t(str_off);
    uint8_t* str_data = buffer_data + str_off;
    size_t remaining = count * kStringBufferSize;
    auto append = [&](const std::u16string& s) -> uint32_t {
      size_t bytes = (s.size() + 1) * 2;
      if (bytes > remaining) return 0;
      auto* w = reinterpret_cast<be<uint16_t>*>(str_data);
      for (size_t i = 0; i < s.size(); i++) w[i] = uint16_t(s[i]);
      w[s.size()] = 0;
      uint32_t p = str_ptr;
      str_ptr += uint32_t(bytes); str_data += bytes; remaining -= bytes;
      return p;
    };
    for (size_t i = 0; i < count; i++, next_++) {
      const auto& a = items_[next_];
      auto& d = details[i];
      d.id = a.id;
      d.label_ptr = (fields_ & 1) ? append(a.name) : 0;
      d.description_ptr = (fields_ & 2) ? append(a.unlocked_desc) : 0;
      d.unachieved_ptr = (fields_ & 4) ? append(a.locked_desc) : 0;
      d.image_id = a.image_id;
      d.gamerscore = uint32_t(a.gamerscore);
      d.unlock_time_hi = uint32_t(a.unlock_time >> 32);
      d.unlock_time_lo = uint32_t(a.unlock_time);
      d.flags = a.flags;
    }
    if (written) *written = uint32_t(count);
    return X_ERROR_SUCCESS;
  }

 private:
  uint32_t fields_;
  std::vector<gpd::Achievement> items_;
  size_t next_ = 0;
};

u32 XamUserCreateAchievementEnumerator_entry(u32 title_id, u32 user_index, u64 xuid, u32 fields,
                                             u32 offset, u32 count, mapped_u32 buffer_size,
                                             mapped_u32 handle) {
  (void)xuid;
  if (!count || !buffer_size || !handle || user_index >= 4) return X_ERROR_INVALID_PARAMETER;
  std::lock_guard lock(g_mutex);
  std::vector<gpd::Achievement> items;
  if (auto* f = TitleGpd(title_id)) {
    items = f->Achievements();
    std::sort(items.begin(), items.end(), [](auto& a, auto& b) { return a.id < b.id; });
    if (offset < items.size()) items.erase(items.begin(), items.begin() + offset);
    else items.clear();
  }
  size_t entry = sizeof(AchievementDetails) + ((fields & 7) ? kStringBufferSize : 0);
  *buffer_size = uint32_t(entry * count);
  auto e = system::object_ref<AchievementEnumerator>(
      new AchievementEnumerator(system::kernel_state(), count, fields, std::move(items)));
  auto result = e->Initialize(user_index, 0xFB, 0xB000A, 0xB000B, 0);
  if (XFAILED(result)) return result;
  *handle = e->handle();
  return X_ERROR_SUCCESS;
}

// --- Images : icônes de jeu et de succès --------------------------------------------

constexpr uint32_t kTileGameIcon = 1, kTileGamer = 2, kTileGamerSmall = 3;

std::vector<uint8_t> FindTile(uint32_t type, uint32_t title_id, uint64_t tile_id) {
  if (type == kTileGamer || type == kTileGamerSmall) {
    return profile::LoadGamerPic(profile::LocalXuid(), type == kTileGamerSmall);
  }
  // Type 10 (hub 13604) : tuile du porteur du profil courant, tile_id = XUID (0xb13e07dff9ab6772
  // observe dans toutes les sessions). On ne sert l'image que si l'id correspond au profil local :
  // tout autre id garde le chemin normal (GPD du titre), pour ne pas masquer une tuile de jeu.
  // Sans ce cas la tuile reste blanche (X_ERROR_FILE_NOT_FOUND, 18 fois par session).
  // Écran « Sign In » : la même tuile pour chaque profil du disque, connecté ou non (reconnu à son fichier Account).
  std::error_code exists;
  if (type == 10 && (tile_id == profile::LocalXuid() ||
                     std::filesystem::exists(profile::ProfileDir(tile_id) / "Account", exists))) {
    if (auto pic = profile::LoadGamerPic(tile_id, false); !pic.empty()) return pic;
  }
  std::lock_guard lock(g_mutex);
  if (auto* f = TitleGpd(title_id)) {
    uint64_t id = type == kTileGameIcon ? gpd::kTitleImageId : tile_id;
    if (auto img = f->Get(gpd::kImage, id)) return *img;
  }
  if (type == kTileGameIcon) {  // icône aussi stockée dans le GPD du Dashboard (id = TitleID)
    if (auto img = Data().dash.Get(gpd::kImage, title_id)) return *img;
    if (auto g = launch::Find(title_id)) return dash::disc::IconFor(*g);  // jeu de la bibliothèque (PNG du scan)
  }
  return {};
}

u32 XamReadTile_entry(u32 tile_type, u32 title_id, u64 tile_id, u32 user_index,
                      mapped_void buffer, mapped_u32 buffer_size, u32 overlapped) {
  (void)user_index;
  auto img = FindTile(tile_type, title_id, tile_id);
  X_RESULT result = X_ERROR_FILE_NOT_FOUND;
  uint32_t length = uint32_t(img.size());
  if (!img.empty() && buffer_size) {
    if (!buffer) {
      result = X_ERROR_SUCCESS;  // demande de taille seule
    } else if (*buffer_size < length) {
      result = 122;  // ERROR_INSUFFICIENT_BUFFER
    } else {
      std::memcpy(buffer, img.data(), length);
      result = X_ERROR_SUCCESS;
    }
    *buffer_size = length;
  }
  RTLOG_INFO("[dash] XamReadTile(type={}, titre={:08X}, id={:#x}, tampon={}) -> {:#x}, {} octets",
              uint32_t(tile_type), uint32_t(title_id), uint64_t(tile_id), buffer ? "oui" : "non",
              result, length);
  if (overlapped) {
    system::kernel_state()->CompleteOverlappedImmediateEx(overlapped, result, result, length);
    return X_ERROR_IO_PENDING;
  }
  return result;
}

// Titre système ? (Dashboard 0xFFFExxxx, applications système 0x58xxxxxx sauf les jeux Arcade
// 0x5841xxxx). Le stub du runtime renvoyait l'identifiant lui-même : tout jeu passait pour système.
u32 XamIsSystemTitleId_entry(u32 title_id) {
  if (title_id == 0) return 1;
  if ((title_id >> 16) == 0xFFFE) return 1;
  if ((title_id & 0xFF000000) == 0x58000000) return ((title_id >> 16) & 0xFF) != 0x41;
  return 0;
}

// Jeu Xbox originale ? Les titres Xbox 360 ont un numéro de jeu (16 bits bas) >= 0x7D0.
// Même piège que ci-dessus : le stub renvoyait l'identifiant, tout jeu passait pour Xbox 1
// (le Dashboard cherchait alors ses sauvegardes dans fusion:\UDATA).
u32 XamIsXbox1TitleId_entry(u32 title_id) {
  if (title_id == 0xFFFE0000) return 1;  // Dashboard Xbox 1
  if (title_id == 0 || (title_id >> 16) == 0xFFFE) return 0;
  return (title_id & 0xFFFF) < 0x7D0;
}

// Date « dernier joué » d'un jeu absent du GPD du Dashboard (écrite au lancement, voir dash_launch.cpp).
void MarkPlayed(uint32_t title_id, uint64_t filetime) {
  auto path = profile::ProfileDir(profile::LocalXuid()) / "library_played.txt";
  auto m = ReadPlayed(path.parent_path());
  m[title_id] = filetime;
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::string text;
  for (auto& [id, ft] : m) text += fmt::format("{:08X} {}\n", id, ft);
  if (!WriteFileAtomic(path, text)) RTLOG_WARN("[dash] {} non écrit : date « dernier joué » de {:08X} perdue", path.string(), title_id);
}

// Gamerscore obtenu, d'après les GPD (0 sans données).
int32_t GpdGamerscore() {
  std::lock_guard lock(g_mutex);
  int32_t total = 0;
  for (auto& t : Data().dash.Titles()) total += int32_t(t.gamerscore_earned);
  return total;
}

// Profil monté par un jeu : les textes de ses succès passent dans la langue de la console, d'après ses données de titre (XAM les
// laisse dans la langue de leur dernière écriture, voir dash_gpd_lang.h). La version d'avant est gardée dans
// <données>/gpd-backup/<XUID>/, hors du volume du profil.
void LocalizeTitleGpd(const std::filesystem::path& profile_dir) {
  auto* ks = system::kernel_state();
  auto module = ks->GetExecutableModule();
  if (!module) return;
  const auto db = ks->title_xdbf();
  if (!db.is_valid()) return;
  const auto name = fmt::format("{:08X}.gpd", module->title_id());
  const auto path = profile_dir / name;
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) return;  // jeu jamais lancé : XAM le créera dans la bonne langue
  gpd::File file;
  if (!file.Load(path)) return;

  const auto wanted = static_cast<system::XLanguage>(dash::xconfig::Language());
  const auto lang = db.GetExistingLanguage(wanted);
  std::map<uint32_t, gpd::AchievementText> texts;
  for (const auto& a : db.GetAchievements()) {
    auto text = [&](uint16_t id) { return Utf8ToUtf16(db.GetStringTableEntry(lang, id)); };
    texts[a.id] = {text(a.label_id), text(a.description_id), text(a.unachieved_id)};
  }
  std::vector<uint8_t> bytes = file.Bytes();
  if (!gpd::Localize(bytes, texts)) return;

  const auto backup = profile_dir.parent_path().parent_path() / "gpd-backup" / profile_dir.filename();
  std::filesystem::create_directories(backup, ec);
  if (!ec) std::filesystem::copy_file(path, backup / name, std::filesystem::copy_options::overwrite_existing, ec);
  const auto tmp = backup / (name + ".tmp");
  bool written = false;
  if (!ec) {
    if (FILE* f = std::fopen(tmp.string().c_str(), "wb")) {
      written = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
      written = std::fclose(f) == 0 && written;
    }
    if (written) std::filesystem::rename(tmp, path, ec);
  }
  if (!written || ec) {
    RTLOG_WARN("[succes] textes de {} laisses tels quels : ecriture impossible ({})", name, ec.message());
    return;
  }
  RTLOG_INFO("[succes] textes de {} reecrits dans la langue {} (avant : {})", name, static_cast<uint32_t>(lang),
              (backup / name).string());
}

}  // namespace dash::achievements

DASH_XAM_FAMILY_HOOK(GamesViaXam, XamUserCreateTitlesPlayedEnumerator, dash::achievements::XamUserCreateTitlesPlayedEnumerator_entry)
DASH_XAM_FAMILY_HOOK(GamesViaXam, XamUserCreateAchievementEnumerator, dash::achievements::XamUserCreateAchievementEnumerator_entry)
DASH_XAM_FAMILY_HOOK(GamesViaXam, XamReadTile, dash::achievements::XamReadTile_entry)
DASH_XAM_FWD_HOOK(XamIsSystemTitleId, dash::achievements::XamIsSystemTitleId_entry)
DASH_XAM_FWD_HOOK(XamIsXbox1TitleId, dash::achievements::XamIsXbox1TitleId_entry)
