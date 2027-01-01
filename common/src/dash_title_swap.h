// dash - remplacement du titre avec XAM résident (docs/xam_swap_reseau.md « Title swap »). Actif par défaut ; DASH_TITLE_SWAP=0 le coupe.
// Un seul processus : noyau et XAM restent, le titre en cours est déchargé et l'autre chargé à sa place (comme la console : Dashboard
// terminé pour lancer l'éditeur, puis rechargé à sa sortie). Titres : dash.xex (code dans l'exécutable) et AvatarEditor.xex
// (libdash_avatar.so, dashboards/2.0.13604.0/src_avatar/), tous deux à la base 0x92000000.
#pragma once

#include <cstdint>
#include <functional>

namespace dash::titleswap {

// Vrai si l'adresse invitée tombe dans l'image d'un module que la bascule décharge (titre et ses modules SystemExtPartition) :
// un rappel à cette adresse, gardé côté hôte, doit être oublié avant le déchargement (docs/xam_swap_reseau.md « Title swap »).
using Owned = std::function<bool(uint32_t)>;

enum class Title { Dashboard, AvatarEditor };

bool Enabled();

// Titre en cours dans le processus.
Title Current();

// L'éditeur peut être chargé en processus : libdash_avatar.so à côté de l'exécutable et AvatarEditor.xex dans les données.
bool EditorAvailable();

// Arrête le titre, charge l'autre à sa place et le relance. Depuis un fil du titre : ne revient pas. Depuis un fil SYSTÈME
// (interface de XAM : « Avatar » du Guide) : note la demande et revient, l'appelant doit finir son travail ; le fil principal
// du titre l'exécute (RunPending).
void SwitchTo(Title next);

// Fil principal du titre, à chaque image (XamIsUIActive) : exécute la bascule notée, une fois l'interface de XAM fermée.
void RunPending();

}  // namespace dash::titleswap

// Enregistrements d'un titre tenus côté hôte, libérés à la bascule (fils du titre déjà arrêtés, images encore chargées).
namespace dash::kinect_hle {
void ReleaseTitleRegistrations(uint8_t* base, const dash::titleswap::Owned& owned);  // kernel_kinect.cpp
}
namespace dash::timers {
void ReleaseTitleTimers(uint8_t* base, const dash::titleswap::Owned& owned);  // kernel_timers.cpp
}
