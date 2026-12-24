// xenondash common - hôte de XAM recompilé, partagé par le Dashboard et par les jeux (mode titre).
//
// Sur la console XAM vit dans le processus système et sert tous les titres. Ici XAM 13604 recompilé (libdash_xam.so et ses modules
// XUI libdash_*.so, construits par dashboards/2.0.13604.0) est chargé dans le processus de l'exécutable natif :
//   - Dashboard (dash, avatar) : game_data_root est le dossier de données du Dashboard (flash, disque dur, partition système étendue) ;
//   - jeu (mode titre, games/_generic avec XD_XAM) : le jeu est dans le lecteur (\Device\CdRom0, game:, d:), le disque dur, la flash et
//     la partition système étendue sont ceux du Dashboard (data_root), et TOUS les imports xam.xex du jeu vont à XAM recompilé.
// Chargement asynchrone (DASH_XAM_SYNC=1 : synchrone, diagnostic) : le fil de chargement est un fil du processus SYSTÈME ; à la fin,
// dash::xamredir::Configure lie les imports redirigés. En mode titre, un appel du jeu à XAM attend cette liaison (borné).
#pragma once

#include <cstdint>
#include <filesystem>

namespace runtime {
class Runtime;
}

namespace dash::xamhost {

struct Options {
  std::filesystem::path data_root;  // racine des données de XAM (Dashboard : son game_data_root)
  std::filesystem::path game_root;  // mode titre : dossier du jeu (monté comme lecteur de disque)
  bool title = false;               // mode titre : un jeu héberge XAM
};

// Monte les périphériques de XAM, corrige les variables du noyau et lance le chargement de XAM recompilé (point d'entrée compris si
// DASH_XAM_MODULE=2). Faux si DASH_XAM_MODULE n'est pas défini ou si aucun module xam.xex n'est enregistré (rien n'est chargé).
// Dashboard : la flash est montée avant par l'appelant (dash::xamrt::MountFlash), comme avant l'extraction de cet hôte.
bool Start(runtime::Runtime* runtime, const Options& options);

// Version (champ version de l'en-tête d'exécution, majeur:4 mineur:4 build:16 qfe:8) d'un XEX hôte, 0 si illisible. Sert à annoncer au
// XAM d'un jeu la version système du Dashboard (XboxKrnlVersion) : XAM ignore un system.manifest d'une autre version que le noyau.
uint32_t XexVersion(const std::filesystem::path& xex);

// Initialisation du titre par XAM (XexStartExecutable : tas XAM du titre, entre autres). Sur la console elle s'exécute sur le fil
// principal du titre AVANT son point d'entrée ; ici XAM la lance sur un fil système, donc l'hôte attend sa fin avant de démarrer le
// titre. Sans effet si XAM n'est pas chargé avec son point d'entrée.
void TitleInitDone();
void WaitTitleInit();

}  // namespace dash::xamhost
