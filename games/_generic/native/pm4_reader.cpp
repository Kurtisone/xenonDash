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
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <runtime/kernel/xboxkrnl/video.h>
#include <runtime/logging.h>
#include <runtime/system/kernel_state.h>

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
  std::map<uint32_t, uint32_t> shd_targets;
  uint64_t counter = 0;   // compteur ecrit par EVENT_WRITE_SHD a bit 31
  // Microcode courant par type (0 sommets, 1 pixels) : octets invites copies, cle, connu du cache, charge en ligne (IM_LOAD_IMMEDIATE)
  struct Shader { std::vector<uint8_t> ucode; uint64_t key = 0; bool known = false, immediate = false, exports = false; uint32_t dwords = 0; } shader[2];
  uint64_t draws_ok = 0, draws_unknown_vs = 0, draws_unknown_ps = 0, draws_imm_vs = 0, draws_imm_ps = 0;
  std::map<uint64_t, std::string> unknown_keys;   // cle -> description (dessins ne trouvant pas leur shader)
};
Reader g_r;
std::atomic<uint32_t> g_read_index{0};
std::atomic<uint32_t> g_size_words{0};

uint32_t GpuSwap(uint32_t value, uint32_t endian) {   // ecriture de fence : boutisme demande (adresse & 3), sinon grand boutisme
  switch (endian & 3) {
    case 1: return ((value & 0x00FF00FFu) << 8) | ((value >> 8) & 0x00FF00FFu);   // 8in16
    case 2: return __builtin_bswap32(value);                                      // 8in32
    case 3: return (value << 16) | (value >> 16);                                 // 16in32
    default: return value;
  }
}

const uint8_t* Phys(uint32_t address) { return runtime::system::kernel_memory()->TranslatePhysical(address & 0x1FFFFFFF); }

void Op(Reader& r, uint32_t op, const uint8_t* a, uint32_t n, int depth);

// Mesure (XD_PM4_TRACE=dossier) : chaque forme distincte de IM_LOAD / IM_LOAD_IMMEDIATE (type, debut, taille, mots du paquet) journalisee,
// charge utile complete du paquet ecrite en dossier/<op>_<type>_<debut>_<taille>_<n>_<hash>.bin (grand boutisme).
void TracePacket(Reader& r, uint32_t op, const uint8_t* a, uint32_t n) {
  static const char* dir = std::getenv("XD_PM4_TRACE");
  if (!dir || !*dir || n < 2) return;
  const uint32_t start = Be32(a + 4) >> 16, size = Be32(a + 4) & 0xFFFF;
  uint64_t h = 1469598103934665603ull;
  for (uint32_t k = 0; k < n * 4; ++k) h = (h ^ a[k]) * 1099511628211ull;
  static std::set<uint64_t> seen;
  if (!seen.insert(h).second || seen.size() > 4000) return;
  char name[320];
  std::snprintf(name, sizeof name, "%s/%02X_t%u_s%u_z%u_n%u_%016llX.bin", dir, op, Be32(a) & 3, start, size, n - 2, (unsigned long long)h);
  if (FILE* f = std::fopen(name, "wb")) { std::fwrite(a, 1, size_t(n) * 4, f); std::fclose(f); }
  static int shown = 0;
  if (shown++ < 300) RTLOG_INFO("pm4: trace {:02X} type {} debut {} taille {} mots du paquet {} (payload apres 2 mots : {})", op, Be32(a) & 3, start, size, n, n - 2);
}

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

// Conteneur de shader (format D3D, grand boutisme) d'un microcode charge en ligne : partie virtuelle = en-tete (0x24), structure Shader,
// champs du type, 16 interpolateurs TexCoord k <-> registre k (meme nommage cote sommets et pixels : le lien se fait par nom) ;
// partie physique = le microcode. Sans table de constantes ni element de sommet : XenosRecomp lit les vfetch dans le microcode
// (XENOS_RECOMP_NGPU, xeRawVertexFetch). Sorties pixel : COLOR0 seule.
std::vector<uint8_t> BuildContainer(bool vertex, const uint8_t* ucode_be, uint32_t dwords) {
  std::vector<uint32_t> w;   // mots du conteneur, ecrits ensuite en grand boutisme
  const uint32_t fields = vertex ? 3 : 2;   // VS : field18, nombre d'elements, field20 ; PS : field18, sorties
  const uint32_t shader_bytes = 6 * 4 + fields * 4 + 16 * 4;
  const uint32_t virtual_size = 0x24 + shader_bytes, physical_size = dwords * 4;
  w = {0x102A1100u | (vertex ? 1u : 0u), virtual_size, physical_size, 0x24, 0, 0, 0x24, 0, 0};
  w.insert(w.end(), {0u, physical_size, 0u, 0xFF00u, 0u, 16u << 5});   // Shader : decalage physique, taille, ..., registre de position (aucun), ..., interpolateurs
  if (vertex) w.insert(w.end(), {0u, 0u, 0u});
  else w.insert(w.end(), {0u, 0x1u});   // field18, sorties : COLOR0
  for (uint32_t k = 0; k < 16; ++k) w.push_back(k | (5u << 4) | (k << 8));   // usageIndex k, usage TexCoord (5), registre k
  std::vector<uint8_t> out;
  for (uint32_t v : w) for (int b = 24; b >= 0; b -= 8) out.push_back(uint8_t(v >> b));
  out.insert(out.end(), ucode_be, ucode_be + size_t(dwords) * 4);
  return out;
}

void LoadShader(Reader& r, uint32_t type, const uint8_t* ucode, uint32_t dwords, bool immediate, uint32_t start = 0, uint32_t address = 0) {
  Reader::Shader& sh = r.shader[type];
  sh.immediate = immediate;
  sh.dwords = dwords;
  if (!ucode || !dwords || dwords > 8192) { sh.ucode.clear(); sh.key = 0; sh.known = false; sh.exports = false; return; }
  sh.ucode.assign(ucode, ucode + size_t(dwords) * 4);
  sh.key = XdFrontShaderKey(sh.ucode.data(), dwords, type == 0, &sh.known);
  sh.exports = XdMicrocodeExportsMemory(sh.ucode.data(), dwords);
  if (static const bool fetchOps = std::getenv("XD_FETCHOPS") != nullptr; fetchOps) {   // diagnostic : opcodes de fetch (VS et PS) au dela de TextureFetch/VertexFetch
    static std::set<uint64_t> seen;
    static std::mutex mu;
    std::lock_guard<std::mutex> lk(mu);
    if (seen.insert(sh.key ^ type).second) {
      uint32_t ops[32] = {};
      for (uint32_t slot = 0; slot < 2 * (dwords / 3); ++slot) {
        const uint8_t* d = sh.ucode.data() + 12 * size_t(slot / 2);
        const uint64_t lo = Be32(d), mid = Be32(d + 4), hi = Be32(d + 8);
        const uint64_t cf = (slot & 1) ? ((mid >> 16) | (hi << 16)) : (lo | ((mid & 0xFFFF) << 32));
        const uint32_t op = (cf >> 44) & 0xF, address = cf & 0xFFF, count = (cf >> 12) & 7, seq = (cf >> 16) & 0xFFF;
        if (op < 1 || op > 6) continue;
        for (uint32_t i = 0; i < (count ? count : 8) && (address + i + 1) * 3 <= dwords; ++i)
          if ((seq >> (2 * i)) & 1) ++ops[Be32(sh.ucode.data() + 12 * size_t(address + i)) & 0x1F];
      }
      std::string line;
      for (uint32_t o = 0; o < 32; ++o)
        if (ops[o]) line += fmt::format(" op{}x{}", o, ops[o]);
      RTLOG_INFO("[fetchops] {} {:016X} connu {} :{}", type ? "ps" : "vs", sh.key, sh.known, line);
    }
  }
  if (const uint32_t cf_end = XdMicrocodeCfEnd(sh.ucode.data(), dwords); cf_end * 3 > dwords) {   // le flux de controle sort du microcode charge
    static std::set<uint64_t> shown;
    if (shown.insert(sh.key ^ (uint64_t(immediate) << 63)).second && shown.size() <= 60) {
      RTLOG_INFO("pm4: microcode tronque {} {} debut {} adresse {:08X} : {} mots ({} instr) pour un flux de controle jusqu'a l'instruction {} ; cle {:016X} connue {}",
                  type ? "ps" : "vs", immediate ? "en ligne" : "par adresse", start, address, dwords, dwords / 3, cf_end, sh.key, sh.known);
      if (const char* dir = std::getenv("XD_PM4_TRACE"); dir && *dir && !immediate && address) {   // memoire invitee au-dela de la taille chargee
        char name[320];
        std::snprintf(name, sizeof name, "%s/overflow_t%u_%016llX_%08X.bin", dir, type, (unsigned long long)sh.key, address);
        if (FILE* f = std::fopen(name, "wb")) { std::fwrite(ucode, 1, size_t(cf_end) * 12 + 1200, f); std::fclose(f); }
      }
    }
  }
  // Les shaders en ligne n'ont pas de conteneur du jeu : celui du microcode, a son nom. (Un shader du jeu rechargé en ligne garde le sien.)
  // Idem par adresse quand OnShaderCreate ne l'a jamais vu (PS BCFF66D9, VS 6E11F29E de Fusion) : microcode coherent seulement
  // (flux de controle dans la taille chargee), un microcode pas encore ecrit ne produit ni cle ni dump.
  const bool coherent = XdMicrocodeCfEnd(sh.ucode.data(), dwords) * 3 <= dwords;
  if ((immediate || coherent) && !sh.known) XdFrontRegisterSyntheticShader(sh.key, type == 0, BuildContainer(type == 0, sh.ucode.data(), dwords));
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
    case 0x55:   // SET_CONSTANT2 : meme forme que SET_SHADER_CONSTANTS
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
      TracePacket(r, 0x27, a, n);
      if (type == 0) r.vs = address, ++r.vs_loaded[address];
      else if (type == 1) r.ps = address, ++r.ps_loaded[address];
      if (type < 2) LoadShader(r, type, Phys(address), dwords, false, A(1) >> 16, address);
      break;
    }
    case 0x2B:   // IM_LOAD_IMMEDIATE : microcode dans le paquet (type, debut << 16 | taille, mots)
      ++r.im_immediate;
      TracePacket(r, 0x2B, a, n);
      if ((A(0) & 3) < 2) LoadShader(r, A(0) & 3, a + 8, A(1) & 0xFFFF, true, A(1) >> 16, 0);
      break;
    case 0x22: case 0x36: {   // DRAW_INDX (viz, initiateur, [base, taille]) / DRAW_INDX_2 (initiateur)
      const uint32_t mode = r.regs[0x2208] & 7;   // RB_MODECONTROL
      const uint32_t initiator = op == 0x22 ? A(1) : A(0);
      if (mode == 6) {
        ++r.copies;
        XdFrontPm4Copy(r.regs);
        break;
      }
      {
        Pm4Draw d;
        d.regs = r.regs;
        d.initiator = initiator;
        d.dma = ((initiator >> 6) & 3) == 0 && op == 0x22 && n >= 4;
        if (d.dma) d.dma_base = A(2), d.dma_size = A(3);
        d.vs_key = r.shader[0].key;
        d.ps_key = r.shader[1].key;
        d.vs_ucode = r.shader[0].ucode.data();
        d.vs_dwords = uint32_t(r.shader[0].ucode.size() / 4);
        d.exports_memory = r.shader[0].exports || r.shader[1].exports;
        XdFrontPm4Draw(d);
      }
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
    case 0x58: {   // EVENT_WRITE_SHD (initiateur, adresse | boutisme, valeur) : ecrit la valeur ; sert de fence a D3D
      const uint32_t init = A(0), address = A(1) & ~3u;
      const uint32_t value = ((init >> 31) & 1) ? uint32_t(r.counter) : A(2);
      if (r.shd_targets.size() < 12 && r.shd_targets.emplace(address, value).second)
        RTLOG_INFO("pm4: EVENT_WRITE_SHD initiateur {:08X} adresse {:08X} (boutisme {}) valeur {:08X}", init, address, A(1) & 3, value);
      if (uint8_t* dst = const_cast<uint8_t*>(Phys(address))) { const uint32_t v = GpuSwap(value, A(1) & 3); std::memcpy(dst, &v, 4); }   // comme le processeur de commandes : mot echange, stocke en ordre hote
      break;
    }
    case 0x3D: {   // MEM_WRITE (adresse | boutisme, valeurs...)
      const uint32_t address = A(0) & ~3u;
      if (uint8_t* dst = const_cast<uint8_t*>(Phys(address)))
        for (uint32_t k = 1; k < n; ++k) { const uint32_t v = GpuSwap(A(k), A(0) & 3); std::memcpy(dst + 4 * (k - 1), &v, 4); }
      break;
    }
    case 0x64:   // XE_SWAP (signature 'SWAP', tampon d'affichage, largeur, hauteur)
      ++r.swaps;
      ++r.counter;   // compteur du GPU : un par image presentee
      XdFrontPm4Swap(r.regs, A(1), A(2), A(3));
      break;
    case 0x3F: case 0x37:   // INDIRECT_BUFFER(_PFD)
      if (depth < 4)
        if (const uint8_t* ib = Phys(A(0))) Run(r, ib, A(1) & 0xFFFFF, depth + 1);
      break;
    case 0x21: {   // REG_RMW (registre | masques par registre, masque ET, masque OU)
      const uint32_t info = A(0), reg = info & 0x1FFF;
      uint32_t and_mask = A(1), or_mask = A(2);
      if ((info >> 31) & 1) and_mask &= r.regs[and_mask & 0xFFFF];
      if ((info >> 30) & 1) or_mask |= r.regs[or_mask & 0xFFFF];
      r.regs[reg] = (r.regs[reg] & and_mask) | or_mask;
      break;
    }
    case 0x10: case 0x26: case 0x3C: case 0x3B: case 0x3E: case 0x46: case 0x54: case 0x59: case 0x5B:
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
    const auto ring = runtime::kernel::xboxkrnl::GetNativeRingInfo();
    if (!ring.base) continue;
    const uint8_t* base = Phys(ring.base);
    const uint32_t size_words = (1u << (ring.size_log2 + 3)) / 4;
    g_size_words = size_words;
    const uint32_t wptr = runtime::kernel::xboxkrnl::GetNativeGpuRegister(0x1C5) % size_words;
    while (g_r.read_index != wptr) {
      const uint32_t end = wptr > g_r.read_index ? wptr : size_words;   // jusqu'a la fin de l'anneau s'il se replie
      Run(g_r, base + 4 * size_t(g_r.read_index), end - g_r.read_index, 0);
      g_r.read_index = end % size_words;
      g_read_index = g_r.read_index;
      if (end == size_words) ++g_r.wraps;
    }
    // Pointeur de lecture rendu a D3D (indice en mots) : l'anneau est libere derriere lui.
    if (ring.rptr_writeback) PutBe32(runtime::system::kernel_memory()->TranslateVirtual<uint8_t*>(ring.rptr_writeback), g_r.read_index);
    const auto now = std::chrono::steady_clock::now();
    if (now - last_log > std::chrono::seconds(5)) {
      last_log = now;
      std::string ops, vs, ps, unk;
      for (const auto& [op, n] : g_r.ops) ops += " " + std::to_string(op) + ":" + std::to_string(n);
      for (const auto& [op, n] : g_r.unknown_ops) unk += " " + std::to_string(op) + ":" + std::to_string(n);
      RTLOG_INFO("pm4: anneau {:08X} {} mots, lu jusqu'a {} ; {} paquets, {} dessins, {} copies, {} swaps, {} IM_LOAD ({} vs, {} ps distincts), {} IM_LOAD_IMMEDIATE, {} reprises",
                  ring.base, size_words, g_r.read_index, g_r.packets, g_r.draws, g_r.copies, g_r.swaps, g_r.im_loads, g_r.vs_loaded.size(),
                  g_r.ps_loaded.size(), g_r.im_immediate, g_r.wraps);
      RTLOG_INFO("pm4: opcodes{} ; inconnus{}", ops, unk);
      RTLOG_INFO("pm4: dessins {} dont complets au cache {} ; vs inconnus {} ps inconnus {} ; vs en ligne {} ps en ligne {} ; {} cles inconnues", g_r.draws, g_r.draws_ok,
                  g_r.draws_unknown_vs, g_r.draws_unknown_ps, g_r.draws_imm_vs, g_r.draws_imm_ps, g_r.unknown_keys.size());
      static size_t shown = 0;
      for (auto it = g_r.unknown_keys.begin(); it != g_r.unknown_keys.end() && shown < g_r.unknown_keys.size(); ++it, ++shown)
        RTLOG_INFO("pm4: cle inconnue {:016X} : {}", it->first, it->second);
    }
  }
}
}  // namespace

bool Pm4ReaderIdle() {
  const uint32_t size = g_size_words;
  return !size || g_read_index == runtime::kernel::xboxkrnl::GetNativeGpuRegister(0x1C5) % size;
}

void Pm4ReaderStart() {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  std::thread(Loop).detach();
  RTLOG_INFO("pm4: lecteur de flux de commandes demarre");
}
}  // namespace ngpu
