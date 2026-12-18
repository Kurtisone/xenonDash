// xenondash common - raccordement de la lame Guide au Dashboard.
//
// La lame affiche une liste ; ici on lui donne (1) la carte du joueur et (2) les actions.
//
// Choix assume : les actions ne passent pas par XAM. En rendu natif, XAM n'est pas charge (le
// Dashboard repond par le HLE), donc XamShowAchievementsUI & co ne sont pas disponibles. Ce qui
// marche aujourd'hui, c'est le Dashboard lui-meme : on s'appuie dessus.
#include "dash_guide_actions.h"

#include <string>

#include <runtime/logging.h>
#include <runtime/runtime.h>

namespace dash::achievements {
int32_t GpdGamerscore();
}

namespace dash::profile {
std::string Gamertag();
bool ProfileExistsOnDisk();
}

namespace dash::guide {
namespace {

// Remplit la carte du joueur. Appelee a chaque image par la lame : on reste tres bon marche
// (pas de lecture disque, seulement les valeurs deja en memoire).
bool FillCard(PlayerCard* card) {
  if (!card) return false;
  const bool have = dash::profile::ProfileExistsOnDisk();
  card->has_profile = have;
  card->gamertag = have ? dash::profile::Gamertag() : std::string();
  card->gamerscore = have ? int(dash::achievements::GpdGamerscore()) : 0;
  return true;
}

}  // namespace

void PerformAction(int action) {
  switch (action) {
    case kActionAchievements: {
      // Rendu natif : l'écran des succès est celui du XAM recompilé (XamShowAchievementsUI, firmware), pas
      // une fenêtre ImGui. Non encore relié depuis le Guide : tant que l'action ne l'appelle pas, rien ne s'affiche.
      RTLOG_INFO("[guide] succes du jeu en cours : écran firmware non relié");
      break;
    }
    case kActionProfile:
      RTLOG_INFO("[guide] creation de profil demandee");
      break;
    case kActionHome:
      RTLOG_INFO("[guide] retour au tableau de bord");
      break;
    case kActionQuitGame:
      RTLOG_INFO("[guide] quitter le jeu");
      break;
    default:
      break;
  }
}

void Attach() {
  g_card_source = &FillCard;
  RTLOG_INFO("[guide] lame branchee (carte du joueur, actions)");
}

}  // namespace dash::guide
