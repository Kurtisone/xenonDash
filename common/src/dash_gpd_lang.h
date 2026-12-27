// dash - textes des succès d'un GPD dans la langue de la console.
//
// XAM n'ajoute à un GPD que les succès qui n'y sont pas, et ne réécrit que celui qu'on débloque : chaque entrée garde la
// langue de sa dernière écriture (docs/xam_services.md « Achievement language »). Ici : réécriture des trois chaînes de chaque
// succès (nom, description obtenu, description non obtenu). Les 28 octets de tête (id, image, score, drapeaux, date) et les
// autres entrées sont recopiés tels quels. Format XDBF : dash_gpd.h.

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace dash::gpd {

struct AchievementText {
  std::u16string name, unlocked_desc, locked_desc;
};

// Vrai si `file` a été modifié. Un fichier qui n'a pas la forme attendue n'est jamais touché.
inline bool Localize(std::vector<uint8_t>& file, const std::map<uint32_t, AchievementText>& texts) {
  constexpr size_t kHeader = 0x18, kEntry = 0x12, kFree = 8, kAchievementHead = 0x1C;
  auto be = [](const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; i++) v = v << 8 | p[i];
    return v;
  };
  auto put = [](uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) p[i] = uint8_t(v >> (24 - 8 * i));
  };
  if (file.size() < kHeader || std::memcmp(file.data(), "XDBF", 4) != 0) return false;
  const size_t cap = size_t(be(&file[8], 4)), count = size_t(be(&file[12], 4)), free_cap = size_t(be(&file[16], 4));
  if (count > cap || !free_cap || cap > file.size() / kEntry || free_cap > file.size() / kFree) return false;
  const size_t start = kHeader + cap * kEntry + free_cap * kFree;
  if (start > file.size()) return false;

  std::vector<std::vector<uint8_t>> blobs(count);
  bool changed = false;
  for (size_t i = 0; i < count; i++) {
    const uint8_t* e = &file[kHeader + i * kEntry];
    const uint64_t ns = be(e, 2), id = be(e + 2, 8), off = be(e + 10, 4), len = be(e + 14, 4);
    if (off > file.size() - start || len > file.size() - start - off) return false;
    const uint8_t* data = file.data() + start + off;
    blobs[i].assign(data, data + len);
    // Les entrées de synchronisation du même espace (id 0x1_0000_0000 et 0x2_0000_0000) ne sont pas des succès.
    if (ns != 1 || id > 0xFFFFFFFFu || len < kAchievementHead || be(data, 4) != kAchievementHead) continue;
    const auto text = texts.find(uint32_t(id));
    if (text == texts.end()) continue;
    std::vector<uint8_t> blob(data, data + kAchievementHead);
    size_t p = kAchievementHead;
    for (const std::u16string* wanted : {&text->second.name, &text->second.unlocked_desc, &text->second.locked_desc}) {
      std::u16string old;
      while (p + 1 < len) {
        const char16_t c = char16_t(be(data + p, 2));
        p += 2;
        if (!c) break;
        old += c;
      }
      // Une chaîne vide reste vide, et un texte absent des données du jeu ne remplace rien.
      const std::u16string& s = old.empty() || wanted->empty() ? old : *wanted;
      for (char16_t c : s) {
        blob.push_back(uint8_t(c >> 8));
        blob.push_back(uint8_t(c));
      }
      blob.insert(blob.end(), 2, 0);
    }
    if (blob != blobs[i]) {
      blobs[i] = std::move(blob);
      changed = true;
    }
  }
  if (!changed) return false;

  // Données recopiées à la suite, dans l'ordre de la table ; une seule zone libre, après elles.
  std::vector<uint8_t> out(file.begin(), file.begin() + start);
  uint32_t end = 0;
  for (size_t i = 0; i < count; i++) {
    uint8_t* e = &out[kHeader + i * kEntry];
    put(e + 10, end);
    put(e + 14, uint32_t(blobs[i].size()));
    end += uint32_t(blobs[i].size());
    out.insert(out.end(), blobs[i].begin(), blobs[i].end());
  }
  uint8_t* free_table = &out[kHeader + cap * kEntry];
  std::memset(free_table, 0, free_cap * kFree);
  put(&out[20], 1);
  put(free_table, end);
  put(free_table + 4, 0xFFFFFFFFu - end);
  file = std::move(out);
  return true;
}

}  // namespace dash::gpd
