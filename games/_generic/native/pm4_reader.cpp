// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - lecteur natif du flux de commandes (PM4) pour les jeux dont le peripherique D3D ne porte pas les shaders
// (Trials Fusion, docs/jeux.md). Aucun processeur de commandes n'est execute : ce fichier lit l'anneau que le D3D invite remplit
// et n'en tire que l'ETAT (registres, constantes, adresses de microcode, dessins, copies, swap) ; le rendu est celui de ngpu_core.
// Meme principe que le frontal PM4 de dashnui (native_gpu/src/front_profile.cpp, Pm4Run/Pm4Op).
//
// Anneau : adresse physique et taille donnees par VdInitializeRingBuffer (taille = 1 << (log2 + 3) octets) ; le jeu ecrit l'indice
// (en mots) de fin des commandes dans CP_RB_WPTR (registre 0x1C5, adresse invitee 0x7FC80714) : le runtime, sans plugin GPU, enregistre
// lui-meme cette plage MMIO et garde la valeur (xboxkrnl_video.cpp, GetNativeGpuRegister).

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <rex/kernel/xboxkrnl/video.h>
#include <rex/logging.h>
#include <rex/system/kernel_state.h>

#include "ngpu.h"
#include "pm4_reader.h"
#include "xd_front.h"

namespace ngpu {
namespace {

struct Reader {
  uint32_t regs[0x10000] = {};
  uint32_t read_index = 0;   // mots
  uint64_t packets = 0, draws = 0, copies = 0, swaps = 0, im_loads = 0, im_immediate = 0, wraps = 0;
  std::map<uint32_t, uint64_t> ops, unknown_ops;
  std::map<uint32_t, uint64_t> vs_loaded, ps_loaded;   // adresse physique -> nombre de chargements
  uint32_t vs = 0, ps = 0;
  // Microcode courant par type (0 sommets, 1 pixels) : octets invites copies, cle, connu du cache, charge en ligne (IM_LOAD_IMMEDIATE)
  struct Shader { std::vector<uint8_t> ucode; uint64_t key = 0; bool known = false, immediate = false; uint32_t dwords = 0; } shader[2];
  uint64_t draws_ok = 0, draws_unknown_vs = 0, draws_unknown_ps = 0, draws_imm_vs = 0, draws_imm_ps = 0;
  std::map<uint64_t, std::string> unknown_keys;   // cle -> description (dessins ne trouvant pas leur shader)
};
Reader g_r;

const uint8_t* Phys(uint32_t address) { return rex::system::kernel_memory()->TranslatePhysical(address & 0x1FFFFFFF); }

void Op(Reader& r, uint32_t op, const uint8_t* a, uint32_t n, int depth);

void Run(Reader& r, const uint8_t* p, uint32_t words, int depth) {
  auto W = [&](uint32_t k) { return Be32(p + 4 * size_t(k)); };
  for (uint32_t i = 0; i < words;) {
    const uint32_t h = W(i);
    ++r.packets;
    switch (h >> 30) {
      case 0: {
        const uint32_t n = ((h >> 16) & 0x3FFF) + 1, reg = h & 0x7FFF;
        for (uint32_t k = 0; k < n && i + 1 + k < words; ++k) r.regs[(reg + ((h & 0x8000) ? 0 : k)) & 0xFFFF] = W(i + 1 + k);
        i += 1 + n;
        break;
      }
      case 1:
        if (i + 2 < words) {
          r.regs[h & 0x7FF] = W(i + 1);
          r.regs[(h >> 11) & 0x7FF] = W(i + 2);
        }
        i += 3;
        break;
      case 2:
        ++i;
        break;
      default: {
        const uint32_t n = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0x7F;
        if (i + n < words + 1) Op(r, op, p + 4 * size_t(i + 1), std::min(n, words - i - 1), depth);
        i += 1 + n;
        break;
      }
    }
  }
}

uint32_t ConstBase(uint32_t type) {
  static constexpr uint32_t kBase[5] = {0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
  return type < 5 ? kBase[type] : 0;
}

void LoadShader(Reader& r, uint32_t type, const uint8_t* ucode, uint32_t dwords, bool immediate) {
  Reader::Shader& sh = r.shader[type];
  sh.immediate = immediate;
  sh.dwords = dwords;
  if (!ucode || !dwords) { sh.ucode.clear(); sh.key = 0; sh.known = false; return; }
  sh.ucode.assign(ucode, ucode + size_t(dwords) * 4);
  sh.key = XdFrontShaderKey(sh.ucode.data(), dwords, type == 0, &sh.known);
}

void Op(Reader& r, uint32_t op, const uint8_t* a, uint32_t n, int depth) {
  auto A = [&](uint32_t k) { return k < n ? Be32(a + 4 * size_t(k)) : 0u; };
  ++r.ops[op];
  switch (op) {
    case 0x2D: {   // SET_CONSTANT (decalage | type << 16, valeurs)
      const uint32_t ot = A(0), first = ConstBase((ot >> 16) & 0xFF);
      if (first)
        for (uint32_t k = 1; k < n; ++k) r.regs[(first + (ot & 0x7FF) + k - 1) & 0xFFFF] = A(k);
      break;
    }
    case 0x56: {   // SET_SHADER_CONSTANTS (premier registre, valeurs) : ce que le moteur de Fusion emet lui-meme
      const uint32_t first = A(0) & 0xFFFF;
      for (uint32_t k = 1; k < n; ++k) r.regs[(first + k - 1) & 0xFFFF] = A(k);
      break;
    }
    case 0x2F: {   // LOAD_ALU_CONSTANT (adresse, decalage | type << 16, taille)
      const uint32_t ot = A(1), first = ConstBase((ot >> 16) & 0xFF), size = A(2) & 0xFFF;
      const uint8_t* src = Phys(A(0));
      if (first && src)
        for (uint32_t k = 0; k < size; ++k) r.regs[(first + (ot & 0x7FF) + k) & 0xFFFF] = Be32(src + 4 * size_t(k));
      break;
    }
    case 0x27: {   // IM_LOAD (adresse | type, debut << 16 | taille en mots)
      const uint32_t at = A(0), type = at & 3, address = at & 0x1FFFFFFC, dwords = A(1) & 0xFFFF;
      ++r.im_loads;
      if (type == 0) r.vs = address, ++r.vs_loaded[address];
      else if (type == 1) r.ps = address, ++r.ps_loaded[address];
      if (type < 2) LoadShader(r, type, Phys(address), dwords, false);
      break;
    }
    case 0x2B:   // IM_LOAD_IMMEDIATE : microcode dans le paquet (type, debut << 16 | taille, mots)
      ++r.im_immediate;
      if ((A(0) & 3) < 2) LoadShader(r, A(0) & 3, a + 8, A(1) & 0xFFFF, true);
      break;
    case 0x22: case 0x36: {   // DRAW_INDX / DRAW_INDX_2
      const uint32_t mode = r.regs[0x2208] & 7;   // RB_MODECONTROL
      if (mode == 6) { ++r.copies; break; }
      ++r.draws;
      const Reader::Shader& vs = r.shader[0];
      const Reader::Shader& ps = r.shader[1];
      (vs.immediate ? r.draws_imm_vs : r.draws_ok) += 0;
      if (vs.immediate) ++r.draws_imm_vs;
      if (ps.immediate) ++r.draws_imm_ps;
      if (!vs.known) ++r.draws_unknown_vs;
      if (mode == 4 && !ps.known) ++r.draws_unknown_ps;
      if (vs.known && (mode != 4 || ps.known)) ++r.draws_ok;
      for (const Reader::Shader* sh : {&vs, &ps}) {
        if (sh->known || !sh->key || r.unknown_keys.size() >= 60 || (sh == &ps && mode != 4)) continue;
        char t[96];
        std::snprintf(t, sizeof t, "%s %u mots %s", sh == &vs ? "vs" : "ps", sh->dwords, sh->immediate ? "en ligne" : "par adresse");
        r.unknown_keys.emplace(sh->key, t);
      }
      break;
    }
    case 0x64:   // XE_SWAP
      ++r.swaps;
      break;
    case 0x3F: case 0x37:   // INDIRECT_BUFFER(_PFD)
      if (depth < 4)
        if (const uint8_t* ib = Phys(A(0))) Run(r, ib, A(1) & 0xFFFFF, depth + 1);
      break;
    case 0x10: case 0x21: case 0x26: case 0x3C: case 0x3B: case 0x3D: case 0x3E: case 0x46: case 0x54: case 0x58: case 0x59: case 0x5B:
    case 0x5D: case 0x5E: case 0x60: case 0x61: case 0x62: case 0x63:
      break;
    default:
      ++r.unknown_ops[op];
      break;
  }
}

void Loop() {
  auto last_log = std::chrono::steady_clock::now();
  for (;;) {
    std::this_thread::sleep_for(std::chrono::microseconds(500));
    const auto ring = rex::kernel::xboxkrnl::GetNativeRingInfo();
    if (!ring.base) continue;
    const uint8_t* base = Phys(ring.base);
    const uint32_t size_words = (1u << (ring.size_log2 + 3)) / 4;
    const uint32_t wptr = rex::kernel::xboxkrnl::GetNativeGpuRegister(0x1C5) % size_words;
    while (g_r.read_index != wptr) {
      const uint32_t end = wptr > g_r.read_index ? wptr : size_words;   // jusqu'a la fin de l'anneau s'il se replie
      Run(g_r, base + 4 * size_t(g_r.read_index), end - g_r.read_index, 0);
      g_r.read_index = end % size_words;
      if (end == size_words) ++g_r.wraps;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now - last_log > std::chrono::seconds(5)) {
      last_log = now;
      std::string ops, vs, ps, unk;
      for (const auto& [op, n] : g_r.ops) ops += " " + std::to_string(op) + ":" + std::to_string(n);
      for (const auto& [op, n] : g_r.unknown_ops) unk += " " + std::to_string(op) + ":" + std::to_string(n);
      REXLOG_INFO("pm4: anneau {:08X} {} mots, lu jusqu'a {} ; {} paquets, {} dessins, {} copies, {} swaps, {} IM_LOAD ({} vs, {} ps distincts), {} IM_LOAD_IMMEDIATE, {} reprises",
                  ring.base, size_words, g_r.read_index, g_r.packets, g_r.draws, g_r.copies, g_r.swaps, g_r.im_loads, g_r.vs_loaded.size(),
                  g_r.ps_loaded.size(), g_r.im_immediate, g_r.wraps);
      REXLOG_INFO("pm4: opcodes{} ; inconnus{}", ops, unk);
      REXLOG_INFO("pm4: dessins {} dont complets au cache {} ; vs inconnus {} ps inconnus {} ; vs en ligne {} ps en ligne {} ; {} cles inconnues", g_r.draws, g_r.draws_ok,
                  g_r.draws_unknown_vs, g_r.draws_unknown_ps, g_r.draws_imm_vs, g_r.draws_imm_ps, g_r.unknown_keys.size());
      static size_t shown = 0;
      for (auto it = g_r.unknown_keys.begin(); it != g_r.unknown_keys.end() && shown < g_r.unknown_keys.size(); ++it, ++shown)
        REXLOG_INFO("pm4: cle inconnue {:016X} : {}", it->first, it->second);
    }
  }
}
}  // namespace

void Pm4ReaderStart() {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  std::thread(Loop).detach();
  REXLOG_INFO("pm4: lecteur de flux de commandes demarre");
}
}  // namespace ngpu
