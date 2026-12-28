// Requetes d'occlusion : compteurs invites d'une D3DQuery (EVENT_WRITE_ZPD) et conversion des echantillons de l'hote.
//
// D3DQuery::GetData relit, dans cet ordre, la fin de la passe B (+20) puis celle de la passe A (+16) : « pas prete » tant que les deux valent le
// marqueur ; sinon resultat = somme (fin - debut) des deux passes, en petit-boutiste. Le jeu lit pendant que le fil de rendu ecrit : la reponse
// tient donc en UNE ecriture de 32 bits. La fin B garde le marqueur pour toujours et son debut (+52) porte les memes octets : elle s'annule.
#pragma once

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>

namespace ngpu_core::occlusion {

constexpr uint32_t kEndPassA = 16, kEndPassB = 20, kBeginPassA = 48, kBeginPassB = 52;
constexpr uint32_t kNotReady = 0xFFFFFEED;   // -275, lu en gros-boutiste par le jeu
constexpr uint32_t kVisible = 0x10000;       // reponse « visible » quand la mesure manque

inline void StoreWord(uint8_t* at, uint32_t value) {
  std::atomic_ref<uint32_t>(*reinterpret_cast<uint32_t*>(at)).store(value, std::memory_order_release);
}
inline uint32_t LittleEndian(uint32_t v) { return std::endian::native == std::endian::little ? v : __builtin_bswap32(v); }
inline uint32_t BigEndian(uint32_t v) { return std::endian::native == std::endian::little ? __builtin_bswap32(v) : v; }

// Compteurs d'une bande a la fin de la requete. Seule la derniere bande porte le marqueur ; les autres valent zero.
inline void Arm(uint8_t* counters, bool last) {
  const uint32_t mark = last ? BigEndian(kNotReady) : 0;
  StoreWord(counters + kBeginPassA, 0);
  StoreWord(counters + kBeginPassB, mark);
  StoreWord(counters + kEndPassB, mark);
  StoreWord(counters + kEndPassA, mark);
}
// Reponse, dans la derniere bande.
inline void Answer(uint8_t* counters, uint32_t samples) { StoreWord(counters + kEndPassA, LittleEndian(std::min(samples, 0x7FFFFFFFu))); }

// Flux PM4 : le D3D lie au jeu emet EVENT_WRITE_ZPD avec RB_SAMPLE_COUNT_ADDR = un enregistrement de 32 octets (Total, ZFail, ZPass, StencilFail ;
// passes A et B) : la fin de la requete aux compteurs, son debut 32 octets plus loin. D3D pose le marqueur dans la ZPass de la fin avant
// l'evenement (derniere bande seulement).
constexpr uint32_t kRecordBytes = 32;
inline bool Marked(const uint8_t* record) {
  uint32_t word;
  std::memcpy(&word, record + kEndPassA, 4);
  return word == BigEndian(kNotReady);
}
// Fin d'une requete (ou d'une bande) : Total, ZFail et StencilFail a zero, puis comme Arm ; Answer() donne les echantillons.
inline void ArmEnd(uint8_t* record) {
  const bool last = Marked(record);
  std::memset(record, 0, kEndPassA);
  std::memset(record + kEndPassB + 4, 0, kRecordBytes - kEndPassB - 4);
  Arm(record, last);
}

// Echantillons de l'hote -> echantillons de l'EDRAM : `scale_x`/`scale_y` = pixels hotes par pixel du jeu, `msaa` = RB_SURFACE_INFO (0, 1, 2 : 1x, 2x,
// 4x ; la console compte des echantillons). Un seul echantillon visible ne s'arrondit jamais a zero.
inline double GuestSamples(uint64_t host, float scale_x, float scale_y, uint32_t msaa) {
  if (!host) return 0.0;
  return std::max(1.0, double(host) * double(1u << std::min(msaa, 2u)) / (double(scale_x) * double(scale_y)));
}

}  // namespace ngpu_core::occlusion
