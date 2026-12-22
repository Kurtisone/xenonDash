// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - videos CRI Mana (.usm) d'un jeu : course de la bibliotheque entre l'affichage et le decodeur.
//
// Une video garde ses images dans une file a quatre listes (0 libres, 1 a afficher, 2 affichee mais encore reference du decodeur, 3 reference
// pas encore a afficher). Le fil d'affichage compare l'image qu'il rend a la reference courante (decodeur +80), puis la range en 2 ou en 0 ;
// le fil de decodage change la reference, puis vide la liste 2. Aucun verrou ne couvre les deux etapes : si le changement tombe entre la
// comparaison et le rangement, l'image reste en liste 2 pour toujours. Trois tampons par flux : le decodeur n'en a plus de libre et la video
// se fige (Kinect Adventures! : introduction « Adventures101 » arretee sur le flux de transparence, jeu bloque, 2 demarrages sur 39 ;
// systematique avec 20 ms d'attente entre les deux etapes).
// Correction : avant chaque decodage, sur le fil du decodeur (seul a changer la reference), les images de la liste 2 qui ne sont plus la
// reference retournent aux libres, par les methodes de la file elle-meme.

#include <atomic>
#include <cstdint>
#include <mutex>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>

#include "xd_project.h"

namespace {
constexpr uint32_t kDecoderFrames = 60, kDecoderReference = 80;   // file des images, tampon de l'image de reference
constexpr uint32_t kQueueLists = 16;                              // tetes des listes ; maillon : suivant, -, morceau {adresse, taille}
constexpr uint32_t kQueueGet = 8, kQueuePut = 16;                 // methodes (liste, taille max, sortie) et (liste, morceau), ajout en queue
constexpr uint32_t kFree = 0, kShownReference = 2;
}  // namespace

// Avant le decodage d'une image (role CriMvDecodeFrame) : `decoder` est le decodeur d'un flux (image ou transparence).
void XdFrontBeforeVideoDecode(uint8_t* base, uint32_t decoder) {
  if (!decoder) return;
  const uint32_t queue = RT_LOAD_U32(decoder + kDecoderFrames), reference = RT_LOAD_U32(decoder + kDecoderReference);
  if (!queue || !reference) return;
  uint32_t count = 0, lost = 0;
  for (uint32_t node = RT_LOAD_U32(queue + kQueueLists + 4 * kShownReference); node && count < 32; node = RT_LOAD_U32(node)) {
    const uint32_t frame = RT_LOAD_U32(node + 8);
    ++count;
    lost += frame && RT_LOAD_U32(frame) != reference;
  }
  if (!lost) return;

  auto* thread = runtime::system::XThread::GetCurrentThread();
  auto* kernel = runtime::system::kernel_state();
  if (!thread || !kernel) return;
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  static const uint32_t chunk = kernel->memory()->SystemHeapAlloc(8);
  const uint32_t methods = RT_LOAD_U32(queue), get = RT_LOAD_U32(methods + kQueueGet), put = RT_LOAD_U32(methods + kQueuePut);
  auto* context = thread->thread_state()->context();
  const auto saved = *context;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t take[] = {queue, kShownReference, 0xFFFFFFFFu, chunk};
    kernel->function_dispatcher()->Execute(thread->thread_state(), get, take, 4);
    const uint32_t frame = RT_LOAD_U32(chunk);
    if (!frame) break;
    uint64_t give[] = {queue, RT_LOAD_U32(frame) == reference ? kShownReference : kFree, chunk};
    kernel->function_dispatcher()->Execute(thread->thread_state(), put, give, 3);
  }
  *context = saved;
  static std::atomic<uint32_t> total{0};
  if (const uint32_t n = total += lost; n <= 5 || n % 100 == 0)
    RTLOG_INFO("[video] image de reference perdue par la bibliotheque CRI : rendue au decodeur {:08X} ({} au total)", decoder, n);
}
