/**
 * @file        tests/unit/codegen/resume_points_test.cpp
 * @brief       Reprises après une exception invitée : adresses trouvées, forme émise
 */

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "recompile_function.h"
#include "codegen/resume_points.h"

using namespace runtime::codegen;
using runtime::codegen::test::Recompile;

namespace {
std::vector<uint32_t> Guest(std::vector<uint32_t> words) {
  for (auto& w : words) w = __builtin_bswap32(w);
  return words;
}
bool Has(const std::string& text, std::string_view what) { return text.find(what) != std::string::npos; }
}  // namespace

TEST_CASE("Resume points: constants of a catch continuation and of _local_unwind", "[codegen][exception]") {
  // lis r11,-32000 ; addi r3,r11,0x100 ; blr
  CHECK(CodeConstants(Guest({0x3D608300, 0x386B0100, 0x4E800020}), 3, 0x83000000, 0x83000200, false) == std::vector<uint32_t>{0x83000100});
  // Partie basse négative, passage par mr.
  CHECK(CodeConstants(Guest({0x3D608301, 0x396BFF00, 0x7D635B78}), 3, 0x83000000, 0x83010000, false) == std::vector<uint32_t>{0x8300FF00});
  // Hors de la fonction, ou registre réécrit par un chargement entre-temps.
  CHECK(CodeConstants(Guest({0x3D608300, 0x386B0100}), 3, 0x84000000, 0x84000200, false).empty());
  CHECK(CodeConstants(Guest({0x3D608300, 0x816B0000, 0x386B0100}), 3, 0x83000000, 0x83000200, false).empty());
  // r4 n'est retenu que s'il est passé à un appel.
  CHECK(CodeConstants(Guest({0x3C808300, 0x38840100, 0x4E800020}), 4, 0x83000000, 0x83000200, true).empty());
  CHECK(CodeConstants(Guest({0x3C808300, 0x38840100, 0x48000101}), 4, 0x83000000, 0x83000200, true) == std::vector<uint32_t>{0x83000100});
}

TEST_CASE("A function with resume points restarts its body where the exception resumes", "[codegen][exception]") {
  const std::vector<uint32_t> words = {0x48000009, 0x4E800020, 0x38600001, 0x4E800020};  // bl +8 ; blr ; li r3,1 ; blr
  const std::string plain = Recompile("plain", words);
  CHECK_FALSE(Has(plain, "GuestUnwind"));
  const std::string text = Recompile("resume", words, {0x82000008});
  CHECK(Has(text, "kResume[] = {0x82000008}"));
  CHECK(Has(text, "case 0x82000008: goto loc_82000008;"));
  CHECK(Has(text, "loc_82000008:"));
  CHECK(Has(text, "if (!unwind.Targets(entry_sp, kResume, 1)) throw;"));
}

TEST_CASE("_JumpToContinuation resumes another frame", "[codegen][exception]") {
  const std::vector<uint32_t> words = {0x7C6803A6, 0xE8240020, 0x4E800020};  // mtlr r3 ; ld r1,32(r4) ; blr
  CHECK(Has(Recompile("jump", words), "rt_guest_resume(ctx, base);"));
  CHECK_FALSE(Has(Recompile("other", {0x7C6803A6, 0x4E800020}), "rt_guest_resume"));
}
