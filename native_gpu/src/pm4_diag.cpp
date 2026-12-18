// native_gpu : diagnostic du flux PM4 soumis à l'anneau principal par la bibliothèque D3D de dash.xex (13604).
// DASH_NGPU_PM4LOG=<fichier> : chaque segment passé à sub_92197FA8 (r3 = périphérique, r5 = adresse physique du segment,
// r6 = taille en mots, cf. sub_92198630 / sub_92197CA8) est décodé (en-têtes PM4 types 0/1/2/3) ; les 64 premiers sont écrits
// en entier, puis un histogramme cumulé (opcodes type 3, registres type 0) par périphérique est écrit toutes les 5 s.
// Lecture seule : la fonction d'origine est toujours exécutée ensuite. Rien n'est exécuté ici.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <mutex>

#include <runtime/system/kernel_state.h>
#include "ngpu.h"

namespace {
std::mutex g_mu;
FILE* g_f = nullptr;
int g_full = 0;
struct DevStats { uint64_t segs = 0, words = 0; std::map<uint32_t, uint64_t> ops, regs; };
std::map<uint32_t, DevStats> g_dev;

uint32_t Rd(const uint8_t* p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

void Decode(uint32_t dev, uint32_t phys, uint32_t n, bool full, DevStats& st) {
  const uint8_t* m = runtime::system::kernel_memory()->TranslatePhysical(phys & 0x1FFFFFFF);
  uint32_t i = 0;
  while (i < n) {
    const uint32_t h = Rd(m + 4 * i);
    const uint32_t t = h >> 30;
    uint32_t len = 1;
    if (t == 0) {
      const uint32_t cnt = ((h >> 16) & 0x3FFF) + 1, reg = h & 0x7FFF;
      for (uint32_t k = 0; k < cnt; ++k) st.regs[reg + ((h & 0x8000) ? 0 : k)]++;
      if (full) {
        std::fprintf(g_f, "  T0 reg %04X x%u :", reg, cnt);
        for (uint32_t k = 0; k < cnt && k < 8 && i + 1 + k < n; ++k) std::fprintf(g_f, " %08X", Rd(m + 4 * (i + 1 + k)));
        std::fprintf(g_f, "\n");
      }
      len = 1 + cnt;
    } else if (t == 1) {
      if (full) std::fprintf(g_f, "  T1 %08X\n", h);
      len = 3;
    } else if (t == 2) {
      len = 1;
    } else {
      const uint32_t cnt = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0x7F;
      st.ops[op]++;
      if (full) {
        std::fprintf(g_f, "  T3 op %02X x%u :", op, cnt);
        for (uint32_t k = 0; k < cnt && k < 8 && i + 1 + k < n; ++k) std::fprintf(g_f, " %08X", Rd(m + 4 * (i + 1 + k)));
        std::fprintf(g_f, "\n");
      }
      len = 1 + cnt;
    }
    i += len;
  }
}

void Summary() {
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(5)) return;
  last = now;
  for (auto& [dev, st] : g_dev) {
    std::fprintf(g_f, "[pm4] dev %08X : %llu segments, %llu mots ; ops", dev, (unsigned long long)st.segs, (unsigned long long)st.words);
    for (auto& [op, c] : st.ops) std::fprintf(g_f, " %02X:%llu", op, (unsigned long long)c);
    std::fprintf(g_f, " ; %zu registres distincts\n", st.regs.size());
  }
  std::fflush(g_f);
}
}  // namespace

NGPU_HOOK(92197FA8) {
  static const char* path = std::getenv("DASH_NGPU_PM4LOG");
  if (!path || !*path) return false;
  std::lock_guard<std::mutex> l(g_mu);
  if (!g_f && !(g_f = std::fopen(path, "w"))) return false;
  const uint32_t dev = ctx.r3.u32, phys = ctx.r5.u32, n = ctx.r6.u32;
  DevStats& st = g_dev[dev];
  st.segs++;
  st.words += n;
  const bool full = g_full < 64 && n < 0x10000;
  if (full) {
    ++g_full;
    std::fprintf(g_f, "== segment dev %08X phys %08X mots %u r7=%08X r9=%08X lr=%08X\n", dev, phys, n, ctx.r7.u32, ctx.r9.u32, (uint32_t)ctx.lr);
  }
  if (n < 0x100000) Decode(dev, phys, n, full, st);
  Summary();
  return false;
}
