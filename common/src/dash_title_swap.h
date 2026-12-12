// dash - remplacement du titre avec XAM résident (docs/xam_recompile.md « Title swap »). En chantier : n'agit que si
// DASH_TITLE_SWAP=1, et recharge alors dash.xex à sa place au moment où l'éditeur d'avatar serait lancé.
#pragma once

namespace dash::titleswap {

bool Enabled();

// Depuis un fil invité du titre : arrête le titre, recharge son image et le relance. Ne revient pas.
[[noreturn]] void Reload();

}  // namespace dash::titleswap
