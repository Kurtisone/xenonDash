/**
 * @file        codegen/spin_loop_test.cpp
 * @brief       `db16cyc` : attente d'un état (le fil cède son cœur) ou délai compté (aucun effet)
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <vector>

#include <codegen/spin_loop.h>

using runtime::codegen::EndsPriorityWait;
using runtime::codegen::IsPollingLoop;

namespace {

constexpr uint32_t kDb16cyc = 0x7FFFFB78;  // or r31,r31,r31
constexpr uint32_t kBlr = 0x4E800020;

uint32_t D(uint32_t op, uint32_t rt, uint32_t ra, int16_t imm) {
  return op << 26 | rt << 21 | ra << 16 | uint16_t(imm);
}
uint32_t X(uint32_t rt, uint32_t ra, uint32_t rb, uint32_t xo) {
  return 31u << 26 | rt << 21 | ra << 16 | rb << 11 | xo << 1;
}
uint32_t Bc(int32_t insns) {  // bne cr6
  return 16u << 26 | 4u << 21 | 26u << 16 | (uint32_t(insns * 4) & 0xFFFC);
}
uint32_t Bdnz(int32_t insns) {
  return 16u << 26 | 16u << 21 | (uint32_t(insns * 4) & 0xFFFC);
}
uint32_t B(int32_t insns) {
  return 18u << 26 | (uint32_t(insns * 4) & 0x03FFFFFC);
}

bool Polls(const std::vector<uint32_t>& code) {
  size_t at = 0;
  while (code[at] != kDb16cyc)
    ++at;
  return IsPollingLoop([&](size_t i) { return code[i]; }, code.size(), at);
}

const uint32_t kLwz = D(32, 11, 3, 0), kCmpwi = D(11, 24, 11, 0), kStw = D(36, 11, 1, 80);

}  // namespace

TEST_CASE("A loop that rereads a state is a wait", "[spin_loop]") {
  CHECK(Polls({kDb16cyc, kLwz, kCmpwi, Bc(-3), kBlr}));
  // Barrière entre processeurs : la boucle reprend avant l'indication, avec une sortie vers l'avant.
  CHECK(Polls({X(24, 10, 11, 0), Bc(6), kDb16cyc, D(58, 11, 4, 0), kCmpwi, Bc(-5), kBlr}));
  // Verrou : la petite boucle lwarx/stwcx. ne contient pas l'indication, la grande si.
  CHECK(Polls({kLwz, X(11, 0, 9, 20), kCmpwi, Bc(3), X(10, 0, 9, 150) | 1, Bc(-4), kCmpwi, Bc(3), kDb16cyc, B(-9), kBlr}));
  // Attente sur la base de temps.
  CHECK(Polls({X(11, 12, 8, 371), kCmpwi, Bc(4), kDb16cyc, kCmpwi, Bc(-5), kBlr}));
}

TEST_CASE("A counted delay is not a wait", "[spin_loop]") {
  CHECK_FALSE(Polls({kDb16cyc, kDb16cyc, Bdnz(-2), kBlr}));
  CHECK_FALSE(Polls({kDb16cyc, D(13, 11, 11, -1), Bc(-2), kBlr}));                       // addic.
  CHECK_FALSE(Polls({kDb16cyc, kLwz, D(14, 11, 11, -1), kStw, kLwz, kCmpwi, Bc(-6), kBlr}));  // compteur en mémoire
  CHECK_FALSE(Polls({kDb16cyc, kLwz, D(14, 9, 9, 1), kCmpwi, Bc(-4), kBlr}));             // essais comptés
}

TEST_CASE("A delay between cctpl and cctpm is the wait of the caller's loop", "[spin_loop]") {
  const uint32_t kCctpl = 0x7C210B78, kCctpm = 0x7C421378, kLi = D(14, 11, 0, 4), kMtctr = 0x7D6903A6;
  const auto ends = [&](const std::vector<uint32_t>& code) {
    size_t at = 0;
    while (code[at] != kCctpm)
      ++at;
    return EndsPriorityWait([&](size_t i) { return code[i]; }, at);
  };
  CHECK(ends({kCctpl, kLi, kMtctr, kDb16cyc, kDb16cyc, Bdnz(-2), kCctpm, kBlr}));
  CHECK_FALSE(ends({kCctpl, kLwz, kDb16cyc, kCctpm, kBlr}));  // du travail en priorité basse
  CHECK_FALSE(ends({kCctpl, kLi, kCctpm, kBlr}));             // aucune indication d'attente
  CHECK_FALSE(ends({kDb16cyc, kCctpm, kBlr}));                // sans priorité basse
}

TEST_CASE("Without a loop around it the hint does nothing", "[spin_loop]") {
  CHECK_FALSE(Polls({kLwz, kDb16cyc, kBlr}));
  CHECK_FALSE(Polls({kDb16cyc, kBlr, kLwz, kCmpwi, Bc(-4)}));  // saut arrière d'après la fin
  CHECK_FALSE(Polls({kLwz, kDb16cyc, kLwz, kCmpwi, Bc(-1)}));  // boucle qui commence après
  CHECK_FALSE(Polls({kDb16cyc, kCmpwi, Bc(-2), kBlr}));        // arrêt volontaire : rien n'est relu
}
