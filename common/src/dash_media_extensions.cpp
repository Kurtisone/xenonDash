// Navigateur de medias de XAM 13604 : le type d'un fichier vient de son extension (81A2D740, comparaisons en dur : longueurs 3 et 4).
// Les conteneurs que seul le lecteur hote sait lire (dash::media::HostOnlyVideo) sont ajoutes a la liste des videos. Compile dans
// le module XAM (dash_xam) ; musique et photos inchangees. Voir docs/xam_services.md « Media ».
#include <cstdint>
#include <string>

#include <runtime/ppc/context.h>
#include <runtime/ppc/func.h>

#include "dash_media_player.h"

// Le lecteur hote (dash_media_player.cpp) n'est compile que dans le Dashboard. En jeu (mode titre), XAM est charge dans un executable qui
// ne l'a pas : references FAIBLES, sinon dlopen de libdash_xam.so echoue et tous les imports XAM du jeu sont refuses (24/12, Trials HD).
namespace dash::media {
bool Enabled() __attribute__((weak));
bool HostOnlyVideo(std::string_view path) __attribute__((weak));
}  // namespace dash::media

namespace {

constexpr uint32_t kVideoScan = 2;        // r4 : 1 musique, 2 video, 4 photo
constexpr uint32_t kTypeVideo = 0x10000;  // type rendu pour .mp4 / .m4v pendant une recherche de videos

// Nom invite (UTF-16BE) ; les caracteres hors ASCII, sans effet sur l'extension, deviennent « ? ».
std::string GuestName(const uint8_t* base, uint32_t name) {
  std::string out;
  for (;; name += 2) {
    const uint32_t c = uint32_t(base[name]) << 8 | base[name + 1];
    if (!c) return out;
    out += c < 128 ? char(c) : '?';
  }
}

}  // namespace

extern "C" void __imp__sub_81A2D740(PPCContext& __restrict, uint8_t*);
extern "C" void sub_81A2D740(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t name = ctx.r3.u32, scan = ctx.r4.u32;
  __imp__sub_81A2D740(ctx, base);
  if (!ctx.r3.u32 && scan == kVideoScan && &dash::media::Enabled && dash::media::Enabled() && dash::media::HostOnlyVideo(GuestName(base, name)))
    ctx.r3.u64 = kTypeVideo;
}
