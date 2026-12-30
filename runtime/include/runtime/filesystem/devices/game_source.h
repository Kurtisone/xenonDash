// Données d'un jeu lues à leur source : dossier extrait, image de disque (ISO/XDVDFS) ou paquet (CON/LIVE/PIRS : STFS, GOD/SVOD).
#pragma once

#include <filesystem>
#include <memory>
#include <string_view>

#include <runtime/filesystem/device.h>
#include <runtime/filesystem/entry.h>

namespace runtime::filesystem {

// Périphérique initialisé sur `source`, ou nullptr si ce n'est ni un dossier ni une image reconnue. `read_only` ne vaut que
// pour un dossier : une image ne s'écrit pas.
std::unique_ptr<Device> CreateGameDevice(std::string_view mount_path, const std::filesystem::path& source, bool read_only);

// Chemin du PC ayant le contenu du fichier `entry`, pour le code qui ouvre un paquet par son chemin : le fichier lui-même
// s'il vient d'un dossier, sinon une copie en mémoire (memfd), gardée jusqu'à la fin du processus. Vide si illisible.
std::filesystem::path HostFileFor(Entry* entry);

}  // namespace runtime::filesystem
