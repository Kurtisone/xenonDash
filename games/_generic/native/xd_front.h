// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - facade du rendu natif generique (generique) : voir native/front.cpp.
#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace rex {
class Runtime;
}

// Cree le noyau ngpu_core, le fil de rendu et le GPU nul ; appele une fois apres le demarrage du runtime.
void XdFrontStart(rex::Runtime* runtime);
// Vrai quand le dessin vient du flux de commandes (processeur de commandes du plugin xenos + NativeCommandSink) et non des crochets
// D3D : jeux dont le peripherique ne porte pas les shaders (Trials Fusion : docs/jeux.md). Decide avant le demarrage du runtime.
bool XdFrontWantsCommandSink();
// Un appel D3D crochete s'est execute : `before` = ses arguments, `result` = r3 (d3d_hooks.generated.inc).
void XdFrontOnCall(uint32_t function, const PPCContext& before, uint32_t result, uint8_t* base);
// Appele depuis le crochet de Swap (`device` = r3), avant le Swap d'origine.
void XdFrontOnSwap(uint8_t* base, uint32_t device);
// Rappel InsertCallback du peripherique `device` : rend et relit son travail (peripherique sans Swap, NUI) avant le rappel.
void XdFrontOnInsertCallback(uint8_t* base, uint32_t device);
void XdFrontResolveNest(int delta);   // appel de la fonction Resolve publique en cours (l'appel interne imbrique n'est pas compte)
bool XdFrontResolveNested();
// Un shader vient d'etre construit par la XDK : `object` (resultat) et `container` (conteneur 0x102A11xx) pour le registre de shaders.
void XdFrontOnShaderCreate(uint8_t* base, uint32_t object, uint32_t container);
void XdFrontOnShaderCreateInPlace(uint8_t* base, uint32_t object, uint32_t physical);
// GpuBeginShaderConstantF4 vient de reserver, sur `device`, `count` vecteurs a partir du registre `start` (sommets ou pixels) :
// `address` est l'adresse invitee ou le jeu va les ecrire.
void XdFrontOnGpuConstants(uint8_t* base, uint32_t device, uint32_t pixel, uint32_t start, uint32_t count, uint32_t address);

// Cle de cache d'un microcode (octets invites, grand boutisme) charge par le flux de commandes : la sienne, ou pour un vertex shader
// reecrit par D3D celle du conteneur du jeu qui ne differe que par ses lectures de sommets. `known` : la cle a un shader dans le cache.
uint64_t XdFrontShaderKey(const uint8_t* ucode_be, uint32_t dwords, bool vertex, bool* known);
