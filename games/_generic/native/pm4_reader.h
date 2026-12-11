// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - lecteur natif du flux de commandes PM4 (voir pm4_reader.cpp).
#pragma once

namespace ngpu {
// Demarre le fil qui lit l'anneau de commandes du jeu (ni plugin GPU ni processeur de commandes).
void Pm4ReaderStart();
}  // namespace ngpu
