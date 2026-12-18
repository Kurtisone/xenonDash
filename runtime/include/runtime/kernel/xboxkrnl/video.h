/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <runtime/system/xtypes.h>
#include <runtime/system/xvideo.h>

namespace runtime::exec {
class ExportResolver;
}

namespace runtime::system {
class KernelState;
}

namespace runtime::kernel::xboxkrnl {

void VdQueryVideoMode(system::X_VIDEO_MODE* video_mode);

// Anneau de commandes declare par le jeu (VdInitializeRingBuffer, VdEnableRingBufferRPtrWriteBack) quand aucun plugin GPU ne l'execute :
// un lecteur natif (rendu sans emulation du processeur de commandes) le lit lui-meme. Adresses invitees, 0 = pas encore declare.
struct NativeRingInfo {
  uint32_t base = 0;            // adresse physique de l'anneau
  uint32_t size_log2 = 0;       // taille = 1 << size_log2 octets
  uint32_t rptr_writeback = 0;  // adresse invitee du pointeur de lecture ecrit en retour (0 = aucun)
  uint32_t writeback_block_log2 = 0;
};
NativeRingInfo GetNativeRingInfo();
// Derniere valeur ecrite par le jeu dans un registre GPU (indice de registre, ex. 0x1C5 = CP_RB_WPTR) sans plugin GPU.
uint32_t GetNativeGpuRegister(uint32_t index);

// Register video variable exports (VdGlobalDevice, VdHSIOCalibrationLock, etc.)
// Must be called during kernel initialization before XEX modules are loaded.
void RegisterVideoExports(runtime::exec::ExportResolver* export_resolver,
                          system::KernelState* kernel_state);

}  // namespace runtime::kernel::xboxkrnl
