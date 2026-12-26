// dash - reglages des jeux recompiles (limite d'images, recompilation apres mise a jour) et leurs boites Xbox.
#pragma once

#include <cstdint>
#include <string>

#include "dash_launch.h"

namespace dash::options {

// Reglages dans ${XDG_CONFIG_HOME:-~/.config}/xenondash/jeux.conf. -1 = non regle (jeu : reglage general ; general : automatique,
// soit 60 images/s et aucune limite pour un titre Kinect), 0 = sans limite.
int EffectiveLimit(uint32_t title_id);

// Mise a jour refusee pour ce jeu (« Jouer sans recompiler ») : revision des outils concernee, vide sinon.
std::string DeclinedUpdate(uint32_t title_id);

// Boites Xbox affichables (XAM recompile charge).
bool BoxesAvailable();

// « Recompilation recommandee » avec les changements, puis lancement selon le choix (B : rien ; X : options, B y revient).
// `then_options` : la boite des options suit « Jouer sans recompiler ».
void AskUpdate(const launch::Game& g, const launch::UpdateInfo& update, bool then_options = false);

// Options du jeu (X maintenu au lancement) : limite d'images de ce jeu et de tous les jeux, puis lancement.
void ShowMenu(const launch::Game& g);

}  // namespace dash::options
