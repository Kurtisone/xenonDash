// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - tampons de commandes enregistres de la bibliotheque NUI (suivi du squelette Kinect), executes par le noyau de rendu.
//
// La NUI du Dashboard (dashnui.xex) et celle liee dans chaque jeu Kinect enregistrent a l'init leur passe de classification GPU
// (pyramide 640x240 -> 32x8, jusqu'a 4 cibles par dessin) dans quelques tampons de commandes D3D, puis les rejouent a chaque image du
// capteur par un appel asynchrone (D3D 11561 : 921A7F08 du Dashboard, 82C27890 de Kinect Adventures!) : SET_BIN_SELECT_HI =
// selecteur, puis un INDIRECT_BUFFER par segment. Sans GPU qui lise l'anneau rien n'est execute, les propositions de parties du corps
// restent nulles : 0 squelette (docs/kinect_skeleton.md, CAUSE 0). Ici les segments sont decodes (PM4 types 0/1/3) et chaque paquet
// devient un appel du noyau Vulkan ; copies EDRAM et exports memoire sont ecrits dans la memoire invitee, que la NUI relit sur le
// processeur. Aucun emulateur. Independant du runtime et de la facade : un Host fournit memoire, shaders et moteur.

#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "renderer.h"

namespace native_gpu::nui {

// Copie EDRAM -> memoire : destination et conversion (RB_COPY_DEST_*).
struct CopyInfo {
  uint32_t flags = 0, dest = 0, pitch = 0, height = 0, x = 0, y = 0, rw = 0, rh = 0, endian = 2, format = 0xFF;
  // Tampons de commandes : RB_COPY_DEST_INFO bits 13-15 (0 UNORM, 1 SNORM, 2 USCALED, 3 SSCALED, 4 UINT, 5 SINT) et echelle
  // 2^biais de la copie (bits 16-21 ; 1 si l'image resolue le porte deja, ResolveCall::bias_applied) ; la cible hote porte deja le
  // biais de la cible (RB_COLOR_INFO bits 20-25, g_ColorScale).
  uint32_t number_type = 0;
  float scale = 1.0f;
  bool swap_red_blue = false;  // RB_COPY_DEST_INFO bit 24 (dashnui : 01034302, profondeur/joueur relue en .x par swizzle 0x60A)
};

// Microcode charge par IM_LOAD, retrouve par la facade.
struct ShaderRef {
  uint64_t key = 0;
  uint32_t object = 0;                    // poignee de la facade (objet D3D invite), facultative
  const uint8_t* physical = nullptr;      // partie physique du vertex shader, valide jusqu'au FindShader suivant
  uint32_t physical_size = 0;
};

struct DrawParams {
  uint32_t primitive = 0, count = 0, start = 0, base_vertex = 0;
  uint32_t indices_address = 0, indices_size = 0;
  bool indices32 = false;
  // Index demandes dans un autre ordre d'octets : convertis (big-endian), a la place de indices_address ; valides pendant Draw.
  const uint8_t* inline_indices = nullptr;
  uint32_t color_targets = 1;
  // Blocs de xenos::kStateBlockSize octets de l'etat ecrits depuis le dessin precedent, ou depuis le debut du tampon.
  uint64_t changed_blocks = ~uint64_t(0);
};

class Host {
 public:
  virtual ~Host() = default;
  virtual Renderer& renderer() = 0;
  virtual uint8_t* Translate(uint32_t physical) = 0;                 // adresse physique invitee -> hote
  virtual void Written(uint32_t address, uint32_t size) = 0;         // memoire invitee ecrite par l'hote : surveillants a prevenir
  // address : adresse physique du microcode, dwords : taille annoncee par IM_LOAD. Faux : shader inconnu, dessin ignore (compte).
  virtual bool FindShader(bool vertex, uint32_t address, uint32_t dwords, ShaderRef& out) = 0;
  virtual void Draw(const ShaderRef& vs, const ShaderRef* ps, const uint8_t* state, const DrawParams& params) = 0;
  // Vrai : les dessins sont seulement enregistres (tampons precompiles d'un jeu, rejoues dans son image, front.cpp) : ni copie EDRAM, ni
  // export memoire, ni renderer(), que le fil de rendu utilise au meme moment.
  virtual bool records_only() const { return false; }
  // Couples de la liste des segments (tampon + 0x74) : {taille, adresse} dans la NUI, {adresse, taille} dans la XDK 4802 (826C3AB8).
  virtual bool segment_address_first() const { return false; }
};

// Relit la destination d'un Resolve (texture hote du noyau, echelle 1) et l'ecrit dans la memoire invitee, en pavage materiel, au
// format et avec l'endianness de la destination. n / trace : journal [nui-resolve]. Faux : relecture ou format refuse.
bool WriteBack(Host& host, const CopyInfo& info, int n, bool trace);

// Segments d'un tampon de commandes : un INDIRECT_BUFFER par segment dans l'anneau (adresse telle qu'ecrite dans le tampon, longueur en mots).
struct Segment {
  uint32_t address, words;
};
std::vector<Segment> Segments(const Host& host, const uint8_t* base, uint32_t cmdbuf);

struct RunStats {
  uint32_t segments = 0, draws = 0, copies = 0, readback = 0, predicated = 0, unknown_shader = 0, immediate = 0, other_mode = 0;
  uint32_t exports = 0, export_bytes = 0;
  std::map<uint32_t, uint32_t> unknown_ops, unknown_microcode;       // opcode / adresse -> nombre
};
// Execute le tampon de commandes D3D `cmdbuf` (objet invite : liste des segments a +0x74). `state` : ombre canonique de depart
// (kCanonicalStateSize octets), modifiee. A appeler entre BeginFrame et EndFrame du moteur, un fil a la fois par moteur.
RunStats ExecuteCommandBuffer(Host& host, const uint8_t* base, uint32_t cmdbuf, uint32_t select_hi, uint8_t* state, bool trace = false);

// Mesures cumulees (DASH_NGPU_DIAG), remises a zero par l'appelant.
struct Costs {
  double draw_ms = 0, write_back_ms = 0, flush_total_ms = 0, resolve_ms = 0, finish_ms = 0, copy_ms = 0;
  uint64_t copy_bytes = 0, flushes = 0, copies = 0;
};
Costs& costs();

// Chronomètre d'une exécution d'un tampon NUI (dashnui ou jeu), à créer juste avant. Une ligne toutes les 30 s, toujours active :
// sans elle un journal du Deck ne dit pas si la cadence des squelettes est limitée par le calcul, ni par quoi (attente du GPU,
// processeur du fil, fréquences).
class RunClock {
 public:
  // `renderer` nul : moteur pas encore créé (le Dashboard le crée au premier tampon).
  explicit RunClock(const Renderer* renderer);
  // Fin de l'exécution : la compte dans la ligne et rend sa durée en ms.
  double Stop(const Renderer* renderer);

 private:
  std::chrono::steady_clock::time_point start_;
  double cpu_ms_, wait_ms_;
  uint64_t waits_;
};
// Debut de la derniere salve de tampons (ceux d'une trame de squelettes, sans 3 ms de pause entre eux) et fin du dernier (epoque : aucun).
std::chrono::steady_clock::time_point LastBurstStart();
std::chrono::steady_clock::time_point LastRunEnd();

}  // namespace native_gpu::nui
