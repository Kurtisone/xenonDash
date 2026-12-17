// dash - remplacement du titre avec XAM résident (docs/xam_recompile.md « Title swap »). En chantier : n'agit que si DASH_TITLE_SWAP=1.
// Un seul processus : noyau et XAM restent, le titre en cours est déchargé et l'autre chargé à sa place (comme la console : Dashboard
// terminé pour lancer l'éditeur, puis rechargé à sa sortie). Titres : dash.xex (code dans l'exécutable) et AvatarEditor.xex
// (libdash_avatar.so, dashboards/2.0.13604.0/src_avatar/), tous deux à la base 0x92000000.
#pragma once

namespace dash::titleswap {

enum class Title { Dashboard, AvatarEditor };

bool Enabled();

// Titre en cours dans le processus.
Title Current();

// L'éditeur peut être chargé en processus : libdash_avatar.so à côté de l'exécutable et AvatarEditor.xex dans les données.
bool EditorAvailable();

// Depuis un fil invité du titre : arrête le titre, charge l'autre à sa place et le relance. Ne revient pas.
[[noreturn]] void SwitchTo(Title next);

}  // namespace dash::titleswap
