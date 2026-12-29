// xenondash common - copie d'une sauvegarde vers une clé USB ou un dossier du PC (dash_export.cpp).
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>

namespace dash::exportsave {

// L'explorateur de stockage copie un élément : un sélecteur de périphérique ouvert par ce thread pendant la vie de
// l'objet propose les destinations d'exportation (dashboards/*/src, adresses propres à la version).
struct CopyScope {
  CopyScope();
  ~CopyScope();
};

// Import de XAM `name` appelé par un module ou par le Dashboard : vrai s'il a été servi ici. `fn` = export de XAM
// (nul : seuls les appels servis sans lui sont traités).
bool Import(std::string_view name, PPCContext& ctx, uint8_t* base, PPCFunc* fn);

bool IsDestination(uint32_t device_id);
// XCONTENT_DEVICE_DATA de la destination écrit en `base + at` ; faux si elle n'est plus là.
bool Describe(uint32_t device_id, uint8_t* base, uint32_t at);

struct Save {
  std::filesystem::path package;  // fichier d'en-tête sous Content/
  std::filesystem::path volume;   // dossier sous .stfs/, vide si le paquet n'en a pas
  std::string game;               // nom du jeu (UTF-8)
  std::string name;               // nom du paquet
  uint32_t title_id = 0;
};

// <destination>/XenonDash[-export]/<jeu> [<TitleID>]/<paquet>/{header, data/...} (-export : dossier du PC) ; rend un code X_ERROR.
uint32_t Write(uint32_t device_id, const Save& save);

}  // namespace dash::exportsave
