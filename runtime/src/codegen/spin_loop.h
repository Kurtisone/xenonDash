/**
 * @file        codegen/spin_loop.h
 * @brief       Une boucle d'attente active (`db16cyc`) attend-elle un changement, ou compte-t-elle un délai ?
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstddef>
#include <cstdint>

namespace runtime::codegen {

/// Vrai si la plus petite boucle qui contient l'instruction `at` relit un état (mémoire, réservation, base de temps, appel) sans
/// rien compter : elle ne finira que par l'action d'un autre fil ou du GPU, le fil hôte peut donc céder son cœur.
/// Un délai compté (`bdnz`, `addic.`, compteur `addi rN,rN,x` ou rangé en mémoire) rend faux : y dormir l'allongerait à chaque tour.
/// `word(i)` = instruction i de la fonction, de 0 à `count` - 1, dans l'ordre d'octets de l'hôte.
template <typename Word>
bool IsPollingLoop(Word&& word, size_t count, size_t at) {
  constexpr size_t kReach = 64;  // boucles mesurées dans quatre titres : 25 instructions au plus
  size_t begin = 0, end = 0;
  bool found = false;
  for (size_t i = at + 1; i < count && i - at < kReach && !found; ++i) {
    const uint32_t w = word(i), op = w >> 26;
    if (w == 0x4E800020)  // blr : la suite n'est plus la boucle
      return false;
    if ((op != 16 && op != 18) || (w & 3))  // bc et b relatifs, sans lien
      continue;
    const int32_t offset = op == 16 ? int32_t(int16_t(w & 0xFFFC)) : int32_t((w & 0x03FFFFFC) << 6) >> 6;
    const int64_t target = int64_t(i) + offset / 4;
    if (target >= 0 && target <= int64_t(at) && at - size_t(target) < kReach) {
      begin = size_t(target);
      end = i;
      found = true;
    }
  }
  if (!found)
    return false;
  bool polls = false;
  for (size_t i = begin; i <= end; ++i) {
    const uint32_t w = word(i), op = w >> 26, rt = (w >> 21) & 31, ra = (w >> 16) & 31;
    const uint32_t xo = (w >> 1) & 0x3FF;
    if (op == 16 && !((w >> 21) & 4))  // bdnz, bdz
      return false;
    if (op == 13 || (op == 14 && ra && rt == ra))  // addic., addi rN,rN,x
      return false;
    if ((op >= 36 && op <= 39) || op == 44 || op == 45 || op == 47 || op == 62)  // stw stb sth stmw std
      return false;
    if (op == 31 && (xo == 151 || xo == 215 || xo == 407 || xo == 149))  // stwx stbx sthx stdx
      return false;
    if ((op >= 32 && op <= 35) || (op >= 40 && op <= 43) || op == 58)  // lwz lbz lhz lha ld
      polls = true;
    if (op == 31 && (xo == 20 || xo == 84 || xo == 23 || xo == 87 || xo == 279 || xo == 21 || xo == 371))
      polls = true;  // lwarx ldarx lwzx lbzx lhzx ldx mftb
  }
  return polls;
}

}  // namespace runtime::codegen
