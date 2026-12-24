// xenondash common - session transmise d'un processus à l'autre (Dashboard <-> titre natif lancé par le superviseur).
//
// Sur console, XAM vit dans le processus système : les utilisateurs connectés et les données de lancement (XamLoaderSetLaunchData)
// survivent au changement de titre. Ici chaque titre natif (l'éditeur d'avatar, 2e exécutable) est un processus séparé dont
// XAM recompilé démarre sans utilisateur. Le processus qui cède la place écrit donc un fichier de session dans le dossier d'état de
// XAM (DASH_XAM_STATE, sinon ~/.local/share/xenondash/xam/session.txt) ; le suivant le lit, le supprime, rejoue la connexion des
// comptes dans son XAM (XamUserLogon, mêmes arguments que signin.xex) et pose les données de lancement avant le démarrage du titre.
//
// Format (texte) : une ligne `xuid<i>=<XUID hexa>` par emplacement 0..3 occupé, `launch=<octets hexa>` pour les données de lancement.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

#include <runtime/ppc/context.h>

namespace runtime::system {
class KernelState;
}

namespace dash::session {

struct Session {
  std::array<uint64_t, 4> xuid{};  // XUID connecté à chaque emplacement (0 : vide)
  std::vector<uint8_t> launch;     // données de lancement (XamLoaderSetLaunchData) ; vide : aucune
  bool Any() const { return xuid[0] || xuid[1] || xuid[2] || xuid[3]; }
};

std::filesystem::path Path();
bool Write(const Session& s);

// XUID des quatre emplacements du XAM recompilé de ce processus (appel invité : ctx = contexte de l'appelant).
std::array<uint64_t, 4> SignedInXuids(const PPCContext& ctx, uint8_t* base);

// Au démarrage : lit et supprime le fichier de session, pose les données de lancement, connecte les comptes dans XAM recompilé et
// attend la fin de la connexion (30 s au plus) : le titre démarre ensuite avec l'utilisateur déjà connecté. Sans fichier (démarrage
// à froid) : connecte le profil par défaut s'il y en a un (« Sign-in preferences »), sinon personne.
void Restore(runtime::system::KernelState* ks);

// Retour de l'éditeur d'avatar : les données de lancement rendues portent la commande 0x35, qu'aucun gestionnaire du Dashboard ne
// traite (le Dashboard démarre alors sur son canal par défaut, Welcome). Sur console l'utilisateur revient là d'où il est parti,
// My Xbox : le Dashboard natif demande ce canal (dashboards/<version>/src/dash_return_channel.cpp). Vrai tant que la demande n'a
// pas été honorée ; ReturnToMyXboxDone() la retire.
bool ReturnToMyXbox();
void ReturnToMyXboxDone();

}  // namespace dash::session
