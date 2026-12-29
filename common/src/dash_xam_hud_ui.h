// dash - fenêtres du HUD de XAM appelées depuis l'hôte (palier N5, docs/xam_recompile.md).
//
// Le rendu est natif : le présentateur runtime est détaché, aucune superposition ImGui (les fenêtres ImGui de
// dash_xam_ui.cpp ont été retirées). Ce fichier fournit les vraies fenêtres Xbox du HUD de XAM (boîte de message, palier N2 : rendue nativement par-dessus le
// hub, entrées du Dashboard suspendues pendant l'affichage) :
// - progression de construction d'un jeu (dash_launch.cpp) : boîte au démarrage, boîte à l'échec, notification
//   « prêt » au succès (le jeu n'est pas lancé).
// Sans XAM recompilé (DASH_XAM_MODULE absent), Init ne fait rien.

#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace runtime::system {
class KernelState;
}

namespace dash::hudui {

// À appeler depuis OnPostSetup. Sans effet si DASH_XAM_MODULE n'est pas défini.
void Init(runtime::system::KernelState* ks);

// Bouton Guide, comme le gestionnaire de XAM (sub_818C3628) : une scène de XAM déjà affichée (Guide, boîte, connexion) est fermée, sinon
// le Guide s'ouvre. Ouverture : appelle XamShowGuideUI de XAM recompilé depuis un thread invité, comme les
// boîtes de message. C'est ce que fait le bouton Guide (0x0400) depuis que la lame maison a été retirée.
// Peut être appelé depuis n'importe quel fil (le rendu) : la demande est déposée et servie par le thread
// invité du HUD. Sans effet (et journalisé) si XAM n'est pas chargé. `user` : utilisateur (emplacement de manette 0 à 3) dont le
// bouton Guide a été pressé, comme XamShowGuideUI(dwUserIndex) sur la console.
void RequestGuide(uint32_t user = 0);

// Boîtes de message possibles (Init a réussi : XAM recompilé).
bool Available();
// Boîte de message Xbox depuis n'importe quel fil (textes UTF-8, 3 boutons au plus). `then` reçoit le bouton choisi
// (0xFFFFFFFF : B ou délai) sur le fil invité des boîtes. `x_label` non vide : légende X en plus de A et B, et `then` reçoit
// xamredir::kChoiceX.
void Ask(const std::string& title, const std::string& text, const std::vector<std::string>& buttons,
         std::function<void(uint32_t)> then, const std::string& x_label = {});

// Exécute `task` sur le fil invité des boîtes, à son tour, une fois XAM prêt (appels de XAM qui posent eux-mêmes leur boîte).
void RunGuest(std::function<void()> task);

}  // namespace dash::hudui
