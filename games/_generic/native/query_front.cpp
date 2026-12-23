// Requetes d'occlusion D3D9 (« combien de pixels de cet objet sont visibles ? »).
//
// D3DQuery::Issue(fin) pose un marqueur « pas pret » dans deux compteurs, puis demande au GPU d'y ecrire les siens (EVENT_WRITE_ZPD). Les commandes
// du jeu ne sont pas executees : GetData repondait « pas pret » pour toujours. Unreal Engine 3 dessine alors l'objet, mais ne le note pas affiche
// (LastRenderTime) et cesse au bout d'une seconde d'animer son squelette : l'avatar de Kinect Adventures! restait fige.
// Reponse donnee ici : objet visible. Aucun objet cache n'est donc ecarte (? cout en performances, halos vus a travers les murs).
#include <cstdint>

#include "xd_front.h"
#include "xd_project.h"

namespace {
constexpr uint32_t kType = 4, kBuffers = 28, kTiles = 148, kMaxTiles = 30;   // D3DQuery : nature, compteurs par bande, nombre de bandes
constexpr uint32_t kOcclusion = 9, kIssueEnd = 1;
constexpr uint32_t kEndPassA = 16, kEndPassB = 20, kBeginPassA = 48, kBeginPassB = 52;   // compteurs petit-boutistes ; resultat = fin - debut
constexpr uint32_t kVisiblePixels = 0x10000;

// Meme calcul que GetData : adresse du jeu -> vue physique non cachee C0000000.
uint32_t Uncached(uint32_t address) { return 0xC0000000u + (((address >> 20) + 512) & 0x1000) + (address & 0x1FFFFFFF); }
}  // namespace

// Apres D3DQuery::Issue (role QueryIssue).
void XdFrontOnQueryIssued(uint8_t* base, uint32_t query, uint32_t flags) {
  if (XdFrontPm4Mode()) return;   // le flux du jeu est lu et execute (Trials Fusion)
  if (!query || !(flags & kIssueEnd) || RT_LOAD_U32(query + kType) != kOcclusion) return;
  const uint32_t tiles = RT_LOAD_U32(query + kTiles);
  if (!tiles || tiles > kMaxTiles) return;
  for (uint32_t i = 0; i < tiles; ++i) {
    const uint32_t buffer = RT_LOAD_U32(query + kBuffers + 4 * i);
    if (!buffer) return;
    const uint32_t counters = Uncached(buffer);
    RT_STORE_U32(counters + kBeginPassA, 0);
    RT_STORE_U32(counters + kBeginPassB, 0);
    RT_STORE_U32(counters + kEndPassA, i ? 0 : __builtin_bswap32(kVisiblePixels));
    RT_STORE_U32(counters + kEndPassB, 0);
  }
}
