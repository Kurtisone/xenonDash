// native_gpu : XDK D3D 2.0.20158 liee dans BiometricSetup.xex 2.0.13604 (titre 584D07D7, « Kinect ID » du Kinect Hub). MEME bibliotheque que
// dash.xex (tools/d3d_match.py : score 1.000 sur les fonctions crochetees ; Kick par motif exact) : memes decalages du peripherique, seules
// les adresses changent. Le titre lie AUSSI le runtime NUI (squelette, identite) que le Dashboard prend dans dashnui.xex : kNuiRanges.
// Aucun contenu Microsoft : des adresses et des nombres.
#pragma once

#include <cstdint>

// Symboles des fonctions invitees (`sub_<adresse>`) : le jeton d'adresse sert aux crochets (NGPU_HOOK, ngpu.h).
#define NGP_BeginVertices 920F8930          // (dev, prim, count, stride) -> pointeur d'ecriture des sommets
#define NGP_EndVertices 920F8920            // (dev)
#define NGP_DrawVerticesUP 920F8DF0         // (dev, prim, count, donnees, stride)
#define NGP_DrawIndexedVerticesUP 920F9378  // (dev, prim, minVertex, nbSommets, nbIndices, indices, format, sommets, stride [pile +84])
#define NGP_DrawVertices 920F9418           // (dev, prim, premier sommet, nombre)
#define NGP_DrawIndexedVertices 920F9830    // (dev, prim, sommet de base, premier indice, nombre)
#define NGP_ClearF 920FBDB0                 // (dev, drapeaux, rect*, couleur* (4 float BE), f1 = z, r8 = stencil)
#define NGP_BeginTiling 921056C0            // (dev, drapeaux, nombre, rects, couleur*, ...)
#define NGP_Resolve 9210FBE0                // (dev, drapeaux, rect source, texture, point destination, ...)
#define NGP_InsertCallback 920FDD68         // (dev, type 0 immediat / 1 differe, fonction, contexte)
#define NGP_RunCommandBufferAsync 920FF580  // 11561 (dev, jeton, tampon, selecteur) : tampon de commande du NUI execute nativement
#define NGP_Kick 920FDAB8                   // 10780 (dev) : soumission du segment courant ; libere les rappels du NUI
#define NGP_Swap 920FA4D0                   // appelle VdSwap
#define NGP_CreateVertexShader 920F87E0     // (conteneur) -> objet
#define NGP_CreatePixelShader 920F85F8
#define NGP_SetVertexShader 920F8000
#define NGP_SetPixelShader 920F7DF8
#define NGP_LinkShaders 921048E8            // (dev, etats a envoyer) : relie le vertex shader au PS et a la declaration avant un dessin
#define NGP_LoadShaderInline 92104510       // (dev, relier, VS, ...) : microcode relie dans le tampon de commandes (IM_LOAD_IMMEDIATE)
#define NGP_VblankHandler 920F9D18
#define NGP_WaitFence 920FC800              // (dev, fence, ...)
#define NGP_WaitDrain 920FC150              // (dev, position, taille)
#define NGP_WaitSecond 920FC0B8             // (dev, a, b)
#define NGP_WaitBatches 920FDCF0            // (dev) : boucle tant que dev+11012 != 0

namespace ngpu_profile {
constexpr uint32_t kFencePtr = 10896;        // dev + : pointeur vers le bloc de retour du GPU
constexpr uint32_t kBatchCounter = 11012;    // dev + : compteur de lots, incremente a chaque fin de tuilage (sub_921AE7B8 de dash.xex, r7=1), attendu a 0 par WaitBatches ; jamais decremente sans file reelle
constexpr uint32_t kFenceValue = 10908;      // dev + : derniere position emise
constexpr uint32_t kDrainWord = 60;          // mot +60 du bloc de retour : pointeur de lecture du GPU
constexpr uint32_t kSecondWord = 4;          // mot +4 du bloc de retour : fence secondaire
constexpr uint32_t kVblankHandler = 0x920F9D18;
constexpr uint32_t kSwapEntry = 0x920FA4D0;
constexpr uint32_t kSeqIgnore = 0;
// Disposition du peripherique 2.0.20158 : blocs lus par le noyau identiques a la XDK 5632 (fetch constants +0x480, constantes
// +0x780/+0x1780, groupes de registres 10368..10832) ; seuls les objets courants sont decales de 184 octets.
constexpr uint32_t kIndexBuffer = 12612, kPixelShader = 12868, kVertexShader = 12872;
constexpr uint32_t kShaderPhysicalPtr = 32;  // objet shader + : pointeur vers la partie physique (microcode patche par D3D)
constexpr uint32_t kCommandPtr = 48;         // dev + : dernier mot ecrit du tampon de commandes
constexpr uint32_t kEdramMode = 0x2954;      // dev + : RB_MODECONTROL
constexpr uint64_t kLinkDirty = 0x180000;    // etats a envoyer : vertex shader ou declaration, pixel shader
// Code du runtime NUI lie dans le titre (fonctions absentes de dash.xex et appelants des imports PsCam/Mca) : suivi du squelette, camera,
// identite, puis passes GPU. Les appels D3D qui en viennent sont traites comme ceux de dashnui.xex (relecture, tampons, rappels).
struct AddressRange {
  uint32_t lo, hi;
};
constexpr AddressRange kNuiRanges[] = {{0x921896D8, 0x921C3828}, {0x92292B70, 0x922C2E98}};
// Fond des pages dessine en coordonnees de fenetre (PA_CL_VTE_CNTL 0x400, VS 18D3D6C39B47C97A) : sans cela il ne couvre que 960x540.
constexpr bool kWindowCoordsVte = true;
}  // namespace ngpu_profile
