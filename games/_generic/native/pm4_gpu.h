// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - GPU de la console en HLE pour les jeux rendus depuis le flux de commandes (voir pm4_gpu.cpp).
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <runtime/system/interfaces/graphics.h>

namespace ngpu {
// GPU invite (anneau, registres, fences, interruptions, vblank : runtime/src/graphics) dont le dessin va a ngpu_core ;
// a placer dans RuntimeConfig::graphics avant le demarrage.
std::unique_ptr<runtime::system::IGraphicsSystem> CreateNativeGuestGpu();
// Conteneur de shader synthetique d'un microcode seul (grand boutisme), pour XenosRecomp.
std::vector<uint8_t> BuildContainer(bool vertex, const uint8_t* ucode_be, uint32_t dwords);
}  // namespace ngpu
