/**
 * @file        codegen/resume_points.cpp
 * @brief       Adresses de reprise après une exception invitée
 */

#include "resume_points.h"

#include <algorithm>
#include <array>
#include <optional>

#include <runtime/memory/utils.h>

namespace runtime::codegen {

std::vector<uint32_t> CodeConstants(std::span<const uint32_t> code, uint32_t reg, uint32_t begin, uint32_t end, bool before_call) {
  std::vector<uint32_t> found;
  std::array<std::optional<uint32_t>, 32> value{};
  auto keep = [&](uint32_t address) {
    if (address >= begin && address < end && !(address & 3) && std::find(found.begin(), found.end(), address) == found.end())
      found.push_back(address);
  };
  for (const uint32_t raw : code) {
    const uint32_t insn = byte_swap(raw), op = insn >> 26, d = insn >> 21 & 31, a = insn >> 16 & 31;
    const auto simm = static_cast<int16_t>(insn);
    std::optional<uint32_t> result;
    uint32_t target = d;
    if (op == 15) {  // lis
      if (a == 0) result = uint32_t(insn & 0xFFFF) << 16;
    } else if (op == 14) {  // addi
      if (a == 0) result = static_cast<uint32_t>(simm);
      else if (value[a]) result = *value[a] + static_cast<uint32_t>(simm);
    } else if (op == 24) {  // ori
      target = a;
      if (value[d]) result = *value[d] | (insn & 0xFFFF);
    } else if (op == 31 && (insn >> 1 & 0x3FF) == 444 && d == (insn >> 11 & 31)) {  // mr
      target = a;
      result = value[d];
    } else if (op == 18 && (insn & 1)) {  // bl : r0 et r3-r12 sont perdus
      if (before_call && value[reg]) keep(*value[reg]);
      for (uint32_t i = 0; i <= 12; ++i)
        if (i != 1 && i != 2) value[i].reset();
      continue;
    } else {
      // Autre écriture possible d'un registre général : chargements et opérations entières rangent leur résultat dans rD ou rA.
      if ((op >= 32 && op <= 35) || (op >= 40 && op <= 43)) value[d].reset();
      if (op == 31 || (op >= 20 && op <= 31)) value[a].reset(), value[d].reset();
      if (op == 7 || op == 8 || op == 12 || op == 13 || op == 58) value[d].reset();
      continue;
    }
    value[target] = result;
    if (!before_call && target == reg && result) keep(*result);
  }
  return found;
}

bool JumpsToContinuation(std::span<const uint32_t> code) {
  auto has = [&](uint32_t insn) { return std::find(code.begin(), code.end(), byte_swap(insn)) != code.end(); };
  return code.size() <= 128 && has(0x7C6803A6) && has(0xE8240020);
}

}  // namespace runtime::codegen
