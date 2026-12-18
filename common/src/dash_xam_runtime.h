// xenondash common - périphériques attendus par XAM recompilé (module chargé par le Dashboard, voir docs/technique.md,
// « Recompiled XAM »).
//
// Le point d'entrée de XAM (DLL_PROCESS_ATTACH) et ses threads système ouvrent des chemins du noyau : \SystemRoot,
// \Device\Flash (traces et diagnostics), \Device\MU0, \Device\Harddisk0\Partition1. Sans eux, les objets de XAM ne sont
// jamais créés (singletons nuls, puis déréférencement nul dans RtlEnterCriticalSection).

#pragma once

#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <functional>

namespace runtime::filesystem {
class VirtualFileSystem;
}
namespace runtime::exec {
class ExportResolver;
}
namespace runtime::system {
class KernelState;
}

namespace dash::xamrt {

// Monte \SystemRoot et \Device\Flash sur le répertoire flash du projet (lecture seule). Appelée avant le chargement de
// XAM, pour tous les Dashboards.
void MountFlash(runtime::filesystem::VirtualFileSystem* vfs, const std::filesystem::path& flash_dir);

// Répertoire d'état de XAM recompilé : DASH_XAM_STATE, sinon ${XDG_DATA_HOME:-~/.local/share}/xenondash/xam.
std::filesystem::path StateDir();

// Racine des données de XAM : flash/, SystemExtPartition/, profiles/, .stfs/ et le disque dur de la console (Content\...). Pour le
// Dashboard c'est game_data_root (le Dashboard est le titre de ce dossier) ; pour un jeu qui héberge XAM (mode titre, voir
// dash_xam_host.h) c'est le dossier de données du Dashboard, distinct du dossier du jeu.
std::filesystem::path DataRoot();
void SetDataRoot(const std::filesystem::path& root);

// Mode titre : XAM recompilé est chargé dans le processus d'un JEU (et non du Dashboard). Les imports xam.xex du titre vont tous à
// XAM recompilé ; le HLE du runtime n'est plus qu'un repli qui refuse (dash_xam_redirect.cpp).
bool TitleMode();

// DASH_FIRSTUSE=0 : console déclarée déjà configurée (ni visite du Dashboard ni premier usage du Kinect). Par défaut : console neuve,
// les Dashboards enregistrent eux-mêmes chaque configuration faite (XConfig, xconfig.toml).
inline bool FirstUseSkipped() {
  static const bool skip = [] {
    const char* e = std::getenv("DASH_FIRSTUSE");
    return e && e[0] == '0';
  }();
  return skip;
}
void SetTitleMode(bool on);

// Préfixe des chemins de modules de XAM : « game: » pour le Dashboard (game: = son dossier de données), « xamdata: » en mode titre
// (lien vers le disque dur de XAM : game: y est le disque du jeu). Les chemins normalisés des modules recompilés (xam.xex,
// flash/hud.xex...) sont les mêmes dans les deux cas.
const char* ModulePrefix();

// Mode titre : remplace les montages du runtime (game_data_root = \Device\Harddisk0\Partition1, game:, d:) par ceux de la console qui exécute
// un jeu sur disque : le jeu dans le lecteur (\Device\CdRom0, liens game:, d:, GAME:, D:), le disque dur sur la racine de XAM
// (\Device\Harddisk0\Partition1 et xamdata: -> \Device\XamHdd, lecture/écriture), flash et partition système étendue de XAM.
void MountTitleDevices(runtime::filesystem::VirtualFileSystem* vfs, const std::filesystem::path& data_root,
                       const std::filesystem::path& game_root);

// Monte \Device\Harddisk0\Partition1 et \Device\MU0 sur des répertoires d'état (lecture/écriture). Répertoire racine :
// DASH_XAM_STATE, sinon ${XDG_DATA_HOME:-~/.local/share}/xenondash/xam. Appelée seulement quand XAM est un module.
void MountXamDevices(runtime::filesystem::VirtualFileSystem* vfs);

// Monte \Device\Harddisk0\SystemExtPartition (lecture seule) sur `dir` s'il contient system.manifest : partition système
// étendue du disque dur (contenu de la mise à jour système : AvatarEditor.xex, Guide.AvatarMiniCreator.xex...). Le
// gestionnaire de paquets de XAM (objet 0x81C06280, sub_818BE8B8) y lit system.manifest, manifeste signé qui devient son
// index (+164) : XamPackageManagerGetFileSize/GetFilePathW y cherchent les fichiers. Sans elle l'index reste vide.
void MountSystemExtPartition(runtime::filesystem::VirtualFileSystem* vfs, const std::filesystem::path& dir);

// Vrai si `name` (chemin invité, résolu par le VFS) désigne un fichier de la partition système étendue sans module recompilé
// enregistré (sous ce chemin ou un autre alias de la partition). Faux hors de cette partition ou si le fichier est absent.
bool IsUnrecompiledSystemExtModule(runtime::system::KernelState* ks, const char* name);

// Exécute `fn` sur un thread hôte du processus SYSTÈME (X_PROCTYPE_SYSTEM) et attend sa fin. XAM choisit son état
// d'après KeGetCurrentProcessType() (== 2) : runtime::system::XHostThread le place dans le processus titre (type 1), où
// les objets de XAM ne sont jamais créés. Les threads créés par XAM (ExCreateThread, drapeau 2) sont déjà système.
void RunInSystemProcess(runtime::system::KernelState* ks, std::function<int()> fn);
// Idem mais rend la main immediatement (chargement de XAM sans bloquer le premier dessin).
void RunInSystemProcessAsync(runtime::system::KernelState* ks, std::function<int()> fn);

// Plage de l'image de XAM recompilé (adresses invitées). Le code de XAM voit KeGetCurrentProcessType() == 2 (processus
// système) quel que soit le fil appelant : XAM n'existe qu'en une instance, initialisée dans le processus système, alors
// que sur la console elle est chargée aussi dans le processus titre (son état « titre » : tas de classe 0, etc.). Les
// fils titre du Dashboard qui appellent XAM utilisent donc l'état système.
void SetXamImageRange(uint32_t base, uint32_t size);

// Appel d'interface venu d'un titre (dash.xex) servi par XAM recompilé : pendant `on`, le fil voit KeGetCurrentProcessType() == 1 (titre)
// à l'appel de l'envoi de message système (`XNotifyQueueUIEx` -> `sub_8187BA98`, lr 0x8187BAC4). XAM poste alors le message à sa file de
// tâches (XamTaskSchedule) au lieu d'appeler le gestionnaire sur le fil de l'appelant, qui n'est pas une tâche de XAM : la création de
// la notification (`sub_8187F6D0`) exige XamTaskGetCurrentTask() != 0, sans quoi XNotifyQueueUI rend E_OUTOFMEMORY.
void SetTitleCall(bool on);

// Vrai si `addr` (adresse invitée, ex. ctx.lr) est dans l'image de XAM recompilé ou d'un module XUI du HUD (hud, vk, signin...).
bool InXamImage(uint32_t addr);

// Corrige des variables du noyau initialisées par le runtime de façon incompatible avec XAM recompilé. Appelée avant le
// chargement de XAM. Voir dash_xam_runtime.cpp.
// `kernel_version` : version système annoncée (XboxKrnlVersion, format de l'en-tête d'exécution) ; 0 = celle de l'exécutable (le Dashboard).
void FixKernelVariables(runtime::system::KernelState* ks, runtime::exec::ExportResolver* resolver, uint32_t kernel_version = 0);

}  // namespace dash::xamrt
