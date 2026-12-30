// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - facade du rendu natif generique (generique) : voir native/front.cpp.
#pragma once

#include <chrono>
#include <cstdint>
#include <vector>

#include <runtime/ppc/context.h>

namespace runtime {
class Runtime;
}

// Cree le noyau ngpu_core, le fil de rendu et le GPU nul ; appele une fois apres le demarrage du runtime.
void XdFrontStart(runtime::Runtime* runtime);
// Vrai quand le dessin vient du flux de commandes (processeur de commandes du plugin xenos + NativeCommandSink) et non des crochets
// D3D : jeux dont le peripherique ne porte pas les shaders (Trials Fusion : docs/jeux.md). Decide avant le demarrage du runtime.
bool XdFrontWantsCommandSink();
// Un appel D3D crochete s'est execute : `before` = ses arguments, `result` = r3 (d3d_hooks.generated.inc).
void XdFrontOnCall(uint32_t function, const PPCContext& before, uint32_t result, uint8_t* base);
// SetGammaRamp / SetPWLGamma du jeu : `address` = rampe composee dans le D3DDevice (d3d_hooks.generated.inc).
void XdFrontOnGammaRamp(uint8_t* base, uint32_t address, bool pwl);
// Appele depuis le crochet de Swap (`device` = r3), avant le Swap d'origine.
void XdFrontOnSwap(uint8_t* base, uint32_t device);
// Rappel InsertCallback du peripherique `device` : rend et relit son travail (peripherique sans Swap, NUI) avant le rappel.
void XdFrontOnInsertCallback(uint8_t* base, uint32_t device);
// BeginCommandBuffer (recording) / EndCommandBuffer du peripherique : entre les deux, ses dessins sont enregistres par D3D, pas executes.
void XdFrontCommandBufferRecording(uint32_t device, bool recording);
// Tampon de commandes enregistre rejoue par la bibliotheque NUI d'un jeu Kinect (RunCommandBufferAsync) : nui_front.cpp.
void XdFrontRunCommandBuffer(uint8_t* base, uint32_t device, uint32_t cmdbuf, uint32_t select_hi);
// Segment d'un tampon ainsi rejoue (chemin PM4 : le lecteur ne le dessine pas une seconde fois).
bool XdFrontNuiSegment(uint32_t address);
// Tampon precompile du jeu rejoue par RunCommandBuffer (forme synchrone) : ses dessins rejoignent l'image en cours (front.cpp).
void XdFrontReplayCommandBuffer(uint8_t* base, uint32_t device, uint32_t cmdbuf, uint32_t select_hi);
// Attente de la limite d'images sur le fil du Swap (jusqu'a `deadline`) : relance la trame de squelettes suivante (nui_front.cpp).
void XdFrontNuiWhilePacing(uint8_t* base, uint32_t device, std::chrono::steady_clock::time_point deadline);
// NuiSkeletonGetNextFrame du jeu : journal du suivi.
void XdFrontNuiSkeletonFrame(uint8_t* base, uint32_t frame, uint32_t result);
bool XdNuiShaderKnown(uint64_t key);   // cle presente dans le cache de shaders NUI
bool XdNuiPresent();                   // jeu Kinect : shaders NUI traduits avec le jeu
// Services de front.cpp pour nui_front.cpp.
const uint8_t* XdFrontShaderContainer(uint64_t key);                              // conteneur du jeu (grand boutisme) ou nul
uint64_t XdFrontMaskedShaderKey(const uint8_t* ucode_be, uint32_t dwords);        // vertex shader reecrit par D3D -> cle d'origine, 0 sinon
void XdFrontDumpNuiShader(uint64_t key, bool vertex, const std::vector<uint8_t>& container);   // missing_shaders/nui/, prochaine reconstruction
void XdFrontCanonicalState(uint8_t* base, uint32_t device, uint8_t* state);       // ombre canonique du peripherique d'enregistrement NUI
void XdFrontGuestWritten(uint32_t address, uint32_t size);                        // memoire invitee ecrite par l'hote : textures a relire
void XdFrontResolveNest(int delta);   // appel de la fonction Resolve publique en cours (l'appel interne imbrique n'est pas compte)
bool XdFrontResolveNested();
// Un shader vient d'etre construit par la XDK : `object` (resultat) et `container` (conteneur 0x102A11xx) pour le registre de shaders.
void XdFrontOnShaderCreate(uint8_t* base, uint32_t object, uint32_t container);
void XdFrontOnShaderCreateInPlace(uint8_t* base, uint32_t object, uint32_t physical);
// GpuBeginShaderConstantF4 vient de reserver, sur `device`, `count` vecteurs a partir du registre `start` (sommets ou pixels) :
// `address` est l'adresse invitee ou le jeu va les ecrire.
void XdFrontOnGpuConstants(uint8_t* base, uint32_t device, uint32_t pixel, uint32_t start, uint32_t count, uint32_t address);
// GpuLoadVertexShaderConstantF4 : le GPU charge `count` vecteurs a partir du registre `start` depuis l'objet tampon D3D `buffer` (paquet
// LOAD_ALU_CONSTANT), sans passer par l'ombre du peripherique.
void XdFrontOnLoadVertexConstants(uint8_t* base, uint32_t device, uint32_t start, uint32_t count, uint32_t buffer);

// Cle de cache d'un microcode (octets invites, grand boutisme) charge par le flux de commandes : la sienne, ou pour un vertex shader
// reecrit par D3D celle du conteneur du jeu qui ne differe que par ses lectures de sommets. `known` : la cle a un shader dans le cache.
uint64_t XdFrontShaderKey(const uint8_t* ucode_be, uint32_t dwords, bool vertex, bool* known);
// Shader charge en ligne dans le flux de commandes (IM_LOAD_IMMEDIATE), sans conteneur du jeu : `container` est le conteneur synthetique
// (pm4_gpu.cpp). Enregistre pour le rendu (declaration des sommets) et, si la cle n'est pas au cache, ecrit dans missing_shaders/
// pour la prochaine reconstruction.
void XdFrontRegisterSyntheticShader(uint64_t key, bool vertex, const std::vector<uint8_t>& container);

// ---- source « flux de commandes » (pm4_gpu.cpp) : etat registres GPU, pas de peripherique D3D ----
// Vrai quand le dessin vient du lecteur PM4 : les crochets D3D (dessin, effacement, resolution, swap) n'enregistrent plus rien.
bool XdFrontPm4Mode();

// ---- requetes d'occlusion (query_front.cpp) ----
bool XdFrontRecordQuery(uint8_t* base, uint32_t device, uint32_t query, bool begin, uint64_t id);
uint8_t* XdFrontPhysical(uint32_t address);
void XdFrontWakeRenderer();
// Fil de rendu : reponse mesuree ; requetes jamais confiees depuis trop longtemps ; delai avant le prochain releve (0 : aucune requete encore vue).
void XdFrontQueryAnswer(uint64_t id, uint32_t samples);
void XdFrontQueryTimeouts();
std::chrono::microseconds XdFrontQueryPause(bool on_gpu);
// Flux PM4 (pm4_gpu.cpp) : EVENT_WRITE_ZPD, `address` = RB_SAMPLE_COUNT_ADDR. Faux : a traiter par le runtime (nombre fixe).
bool XdFrontPm4Query(uint32_t address);
// Borne placee parmi les dessins PM4 de l'image en cours, et dessins PM4 ignores depuis le lancement (shader absent) ; fil du flux seul.
bool XdFrontPm4RecordQuery(uint32_t key, bool begin, uint64_t id);
uint64_t XdFrontPm4SkippedDraws();

struct Pm4Draw {
  const uint32_t* regs;        // fichier de registres du GPU (indice = registre), mots hote
  uint32_t initiator;          // VGT_DRAW_INITIATOR : type 0-5, source 6-7, 32 bits d'indices bit 11, nombre d'indices 16-31
  bool dma = false;            // indices en memoire (base, taille) ; sinon automatiques
  uint32_t index_address = 0, index_bytes = 0;   // memoire d'indices invitee (adresse physique, taille)
  uint32_t index_endian = 0;   // echange d'octets du GPU a la lecture : 0 aucun, 1 8in16, 2 8in32, 3 16in32
  uint64_t vs_key = 0, ps_key = 0;
  const uint8_t* vs_ucode = nullptr;      // microcode du VS tel que le GPU le charge (octets invites)
  uint32_t vs_dwords = 0;
  bool exports_memory = false;   // VS ou PS ecrit dans eA (memexport)
};
void XdFrontPm4Draw(const Pm4Draw& draw);
void XdFrontPm4Copy(const uint32_t* regs);   // resolution (RB_MODECONTROL copie)
void XdFrontPm4Swap(const uint32_t* regs, uint32_t front_buffer, uint32_t width, uint32_t height);
// Avant une ecriture du flux que le jeu attend (barriere) : rend la main quand les dessins qui precedent ont lu leur memoire.
void XdFrontPm4Signal();
// Barriere du flux (mot deja dans l'ordre invite) : ecrite dans l'ordre du flux quand les dessins qui precedent ont lu leur memoire, sans attendre ici.
void XdFrontPm4Fence(uint32_t* target, uint32_t value);
