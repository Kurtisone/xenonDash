// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - lecteur natif du flux de commandes PM4 (voir pm4_reader.cpp).
#pragma once

namespace ngpu {
// Demarre le fil qui lit l'anneau de commandes du jeu (ni plugin GPU ni processeur de commandes).
void Pm4ReaderStart();
// Vrai quand le lecteur a consomme tout ce que le jeu a publie (CP_RB_WPTR) : les tampons de commandes peuvent etre reutilises.
bool Pm4ReaderIdle();
}  // namespace ngpu
