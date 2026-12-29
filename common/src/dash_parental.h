// dash - contrôle parental de la console (My Xbox > Family Settings) au lancement d'un jeu de la bibliothèque
// (docs/xam_services.md « Family Settings »). XAM recompilé décide et demande le code ; l'hôte ne fait que le consulter, comme le
// lanceur de titres de XAM (sub_818786C8), qui ne voit pas ces lancements.
#pragma once

#include <cstdint>
#include <string>

namespace dash::parental {

// Les deux fonctions s'appellent d'un fil invité. Sans XAM recompilé : aucune restriction.

// Vrai si les réglages de la console interdisent ce jeu sans le code. `ratings` : classification de l'en-tête du XEX (champ
// 0x40310, 64 octets) en hexa, vide si le jeu n'en a pas.
bool Restricted(uint32_t title_id, const std::string& ratings);

// Demande de code de XAM (XamVerifyPasscode), jusqu'à sa fermeture. Vrai si le code est bon ; le joueur peut y autoriser le jeu
// pour toujours (liste tenue par XAM, XConfig 7/8).
bool AskPassCode(uint32_t title_id);

}  // namespace dash::parental
