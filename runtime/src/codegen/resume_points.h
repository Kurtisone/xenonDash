/**
 * @file        codegen/resume_points.h
 * @brief       Adresses où une fonction invitée reprend après une exception (voir runtime/ppc/guest_unwind.h)
 *
 * Aucune branche ne mène à ces adresses : corps de `__except` (table des portées), cible d'un `_local_unwind` (constante passée dans r4),
 * suite d'un `catch` (constante rendue dans r3 par le funclet). Sans elles, ce code ne serait ni découvert ni atteignable.
 */

#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace runtime::codegen {

/// Constantes `lis`/`addi` (ou `ori`) chargées dans r`reg` par `code` (mots gros-boutistes) et alignées dans [begin, end).
/// `before_call` : seulement celles encore en place au `bl` suivant.
std::vector<uint32_t> CodeConstants(std::span<const uint32_t> code, uint32_t reg, uint32_t begin, uint32_t end, bool before_call);

/// Vrai pour `_JumpToContinuation` du CRT : `mtlr r3` et `ld r1,32(r4)`, dont le `blr` reprend un autre cadre.
bool JumpsToContinuation(std::span<const uint32_t> code);

}  // namespace runtime::codegen
