// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - tampons de commandes enregistres de la bibliotheque NUI : voir nui_commands.h. Code de la facade du Dashboard
// (native_gpu/src/front_profile.cpp, decembre 2026), mis en commun avec la facade generique des jeux Kinect.
// DASH_NGPU_NUICMDLOG, DASH_NGPU_NUIDUMP, DASH_NGPU_NUIDRAWREAD, DASH_NGPU_WBCHECK, DASH_NGPU_FLUSHWHY... : docs/kinect.md « Variables ».

#include "nui_commands.h"
#include "index_rewrite.h"

#include <emmintrin.h>
#include <sched.h>
#include <time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>

#include "device_layout.h"
#include "parallel.h"
#include "register_store.h"
#include "stat_clock.h"

namespace native_gpu::nui {
namespace {

inline uint32_t Be32(const void* p) { uint32_t v; std::memcpy(&v, p, 4); return __builtin_bswap32(v); }
inline void PutBe32(void* p, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(p, &v, 4); }

thread_local Host* t_host = nullptr;   // hote de l'appel public en cours (HostScope)
struct HostScope {
  Host* previous = t_host;
  explicit HostScope(Host& host) { t_host = &host; }
  ~HostScope() { t_host = previous; }
};
Costs g_costs;

// ---- conversion d'un pixel de surface hote vers le format de destination d'une copie EDRAM (RB_COPY_DEST_INFO bits 7-12) ----
// Le materiel de resolve convertit le format de la surface vers celui de la destination : ecrire le pixel hote tel quel deborde
// quand la surface est plus large (16_16_16_16 -> 8_8_8_8 de dashnui : 8 octets ecrits pour 4, tampon de commande voisin ecrase).
static float HalfToFloat(uint16_t h) {
  const uint32_t s = uint32_t(h & 0x8000) << 16, e = (h >> 10) & 0x1F, m = h & 0x3FF;
  uint32_t bits;
  if (e == 0) {
    if (!m) bits = s;
    else {  // denormal
      int ex = -1;
      uint32_t mm = m;
      do { ++ex; mm <<= 1; } while (!(mm & 0x400));
      bits = s | uint32_t(127 - 15 - ex) << 23 | (mm & 0x3FF) << 13;
    }
  } else if (e == 31) bits = s | 0x7F800000u | m << 13;
  else bits = s | (e + 112) << 23 | m << 13;
  float f;
  std::memcpy(&f, &bits, 4);
  return f;
}
static uint16_t FloatToHalf(float f) {
  uint32_t x;
  std::memcpy(&x, &f, 4);
  const uint32_t s = (x >> 16) & 0x8000;
  const int32_t e = int32_t((x >> 23) & 0xFF) - 127 + 15;
  uint32_t m = x & 0x7FFFFF;
  if (((x >> 23) & 0xFF) == 0xFF) return uint16_t(s | 0x7C00 | (m ? 0x200 : 0));
  if (e >= 31) return uint16_t(s | 0x7C00);
  if (e <= 0) {
    if (e < -10) return uint16_t(s);
    m |= 0x800000;
    const uint32_t shift = uint32_t(14 - e);
    return uint16_t(s | ((m + (1u << (shift - 1))) >> shift));
  }
  return uint16_t(s | uint32_t(e) << 10 | ((m + 0x1000) >> 13));
}
// Pixel hote -> 4 composantes (faux : format hote non pris en charge).
static bool HostPixel(plume::RenderFormat f, const uint8_t* p, float v[4]) {
  v[0] = v[1] = v[2] = 0.0f;
  v[3] = 1.0f;
  auto u16 = [&](int i) { uint16_t x; std::memcpy(&x, p + 2 * i, 2); return x; };
  auto f32 = [&](int i) { float x; std::memcpy(&x, p + 4 * i, 4); return x; };
  using F = plume::RenderFormat;
  switch (f) {
    case F::R8_UNORM: v[0] = p[0] / 255.0f; return true;
    case F::R8G8_UNORM: for (int i = 0; i < 2; ++i) v[i] = p[i] / 255.0f; return true;
    case F::R8G8B8A8_UNORM: for (int i = 0; i < 4; ++i) v[i] = p[i] / 255.0f; return true;
    case F::B8G8R8A8_UNORM: v[0] = p[2] / 255.0f; v[1] = p[1] / 255.0f; v[2] = p[0] / 255.0f; v[3] = p[3] / 255.0f; return true;
    case F::R16_FLOAT: v[0] = HalfToFloat(u16(0)); return true;
    case F::R16_UNORM: v[0] = u16(0) / 65535.0f; return true;
    case F::R16G16_FLOAT: for (int i = 0; i < 2; ++i) v[i] = HalfToFloat(u16(i)); return true;
    case F::R16G16_UNORM: for (int i = 0; i < 2; ++i) v[i] = u16(i) / 65535.0f; return true;
    case F::R16G16B16A16_FLOAT: for (int i = 0; i < 4; ++i) v[i] = HalfToFloat(u16(i)); return true;
    case F::R16G16B16A16_UNORM: for (int i = 0; i < 4; ++i) v[i] = u16(i) / 65535.0f; return true;
    case F::R32_FLOAT: v[0] = f32(0); return true;
    case F::R32G32_FLOAT: for (int i = 0; i < 2; ++i) v[i] = f32(i); return true;
    case F::R32G32B32A32_FLOAT: for (int i = 0; i < 4; ++i) v[i] = f32(i); return true;
    default: return false;
  }
}
// 4 composantes -> pixel au format de texture Xenos `format`, mots de 32 bits dans l'ordre de l'hote (composante 0 en bits de
// poids faible), avant l'echange d'octets de la destination. Renvoie la taille (0 : format non pris en charge).
static uint32_t DestPixel(uint32_t format, const float in[4], uint8_t out[16], uint32_t number_type = 0, float scale = 1.0f) {
  float v[4];
  for (int i = 0; i < 4; ++i) v[i] = in[i] * scale;
  if (number_type & 0x100) std::swap(v[0], v[2]);  // echange rouge/bleu (bit 8 du type passe par WriteBack)
  number_type &= 7;
  // Composante entiere sur `max` (2^n - 1) : normalisee (UNORM/SNORM) ou valeur entiere (SCALED/INT), signee en complement a deux.
  auto un = [number_type](float x, float max) -> uint32_t {
    if (std::isnan(x)) x = 0.0f;
    const bool is_signed = number_type == 1 || number_type == 3 || number_type == 5;
    const bool integer = number_type >= 2;
    const float half = std::floor(max / 2.0f);
    if (is_signed) {
      const float r = integer ? std::min(std::max(std::nearbyint(x), -half - 1.0f), half) : std::nearbyint(std::min(std::max(x, -1.0f), 1.0f) * half);
      return uint32_t(int32_t(r)) & uint32_t(max);
    }
    return integer ? uint32_t(std::min(std::max(std::nearbyint(x), 0.0f), max)) : uint32_t(std::min(std::max(x, 0.0f), 1.0f) * max + 0.5f);
  };
  auto put32 = [&](int i, uint32_t x) { std::memcpy(out + 4 * i, &x, 4); };
  auto put16 = [&](int i, uint16_t x) { std::memcpy(out + 2 * i, &x, 2); };
  switch (format) {
    case 2: out[0] = uint8_t(un(v[0], 255)); return 1;                                                        // k_8
    case 10: out[0] = uint8_t(un(v[0], 255)); out[1] = uint8_t(un(v[1], 255)); return 2;                      // k_8_8
    case 6: put32(0, un(v[0], 255) | un(v[1], 255) << 8 | un(v[2], 255) << 16 | un(v[3], 255) << 24); return 4;  // k_8_8_8_8
    case 24: put16(0, uint16_t(un(v[0], 65535))); return 2;                                                   // k_16
    case 25: put32(0, un(v[0], 65535) | un(v[1], 65535) << 16); return 4;                                    // k_16_16
    case 26: put32(0, un(v[0], 65535) | un(v[1], 65535) << 16); put32(1, un(v[2], 65535) | un(v[3], 65535) << 16); return 8;
    case 30: put16(0, FloatToHalf(v[0])); return 2;                                                           // k_16_FLOAT
    case 31: put32(0, FloatToHalf(v[0]) | uint32_t(FloatToHalf(v[1])) << 16); return 4;                       // k_16_16_FLOAT
    case 32: put32(0, FloatToHalf(v[0]) | uint32_t(FloatToHalf(v[1])) << 16);                                 // k_16_16_16_16_FLOAT
             put32(1, FloatToHalf(v[2]) | uint32_t(FloatToHalf(v[3])) << 16); return 8;
    case 36: std::memcpy(out, v, 4); return 4;                                                                // k_32_FLOAT
    case 37: std::memcpy(out, v, 8); return 8;                                                                // k_32_32_FLOAT
    case 38: std::memcpy(out, v, 16); return 16;                                                              // k_32_32_32_32_FLOAT
    default: return 0;
  }
}

// Chemins rapides des copies relues (Pm4FlushCopies) : meme resultat que HostPixel + DestPixel pixel par pixel, par tables.
// Composantes hote de 8 ou 16 bits (UNORM ou demi-flottant) ; order[i] = indice brut de la composante logique i.
// Controle (DASH_NGPU_WBCHECK=1, Pm4FlushCopies) : chemin general force pour comparer les octets ecrits.
static thread_local bool g_wb_slow = false;
struct HostLayout {
  uint32_t comps = 0, bits = 0;
  bool is_float = false;
  uint8_t order[4] = {0, 1, 2, 3};
};
static bool DescribeHost(plume::RenderFormat f, HostLayout& l) {
  using F = plume::RenderFormat;
  switch (f) {
    case F::R8_UNORM: l = {1, 8, false, {0, 1, 2, 3}}; return true;
    case F::R8G8_UNORM: l = {2, 8, false, {0, 1, 2, 3}}; return true;
    case F::R8G8B8A8_UNORM: l = {4, 8, false, {0, 1, 2, 3}}; return true;
    case F::B8G8R8A8_UNORM: l = {4, 8, false, {2, 1, 0, 3}}; return true;
    case F::R16_FLOAT: l = {1, 16, true, {0, 1, 2, 3}}; return true;
    case F::R16_UNORM: l = {1, 16, false, {0, 1, 2, 3}}; return true;
    case F::R16G16_FLOAT: l = {2, 16, true, {0, 1, 2, 3}}; return true;
    case F::R16G16_UNORM: l = {2, 16, false, {0, 1, 2, 3}}; return true;
    case F::R16G16B16A16_FLOAT: l = {4, 16, true, {0, 1, 2, 3}}; return true;
    case F::R16G16B16A16_UNORM: l = {4, 16, false, {0, 1, 2, 3}}; return true;
    default: return false;
  }
}
// Valeur d'une composante brute (expressions de HostPixel).
static float HostComp(const HostLayout& l, uint32_t raw) {
  return l.is_float ? HalfToFloat(uint16_t(raw)) : l.bits == 8 ? uint8_t(raw) / 255.0f : uint16_t(raw) / 65535.0f;
}
static uint32_t DestComponent(float x, uint32_t dest_bits, uint32_t number_type, float scale) {
  const float in[4] = {x, 0.0f, 0.0f, 1.0f};
  uint8_t out[16] = {};
  DestPixel(dest_bits == 8 ? 2u : 24u, in, out, number_type, scale);
  return dest_bits == 8 ? out[0] : uint32_t(out[0]) | uint32_t(out[1]) << 8;
}
// Table : composante brute -> composante entiere de destination (DestPixel k_8 / k_16), par format, type et echelle.
static const std::vector<uint16_t>& ComponentLut(const HostLayout& l, uint32_t dest_bits, uint32_t number_type, float scale) {
  static std::mutex mu;
  static std::map<std::tuple<uint32_t, bool, uint32_t, uint32_t, float>, std::vector<uint16_t>> cache;
  std::lock_guard<std::mutex> lock(mu);
  auto& t = cache[{l.bits, l.is_float, dest_bits, number_type, scale}];
  if (t.empty()) {
    t.resize(size_t(1) << l.bits);
    for (uint32_t r = 0; r < t.size(); ++r) t[r] = uint16_t(DestComponent(HostComp(l, r), dest_bits, number_type, scale));
  }
  return t;
}
// Format de destination entier composante par composante : nombre de composantes et bits (0 : autre format).
static uint32_t IntegerDest(uint32_t format, uint32_t& bits) {
  switch (format) {
    case 2: bits = 8; return 1;
    case 10: bits = 8; return 2;
    case 6: bits = 8; return 4;
    case 24: bits = 16; return 1;
    case 25: bits = 16; return 2;
    case 26: bits = 16; return 4;
    default: return 0;
  }
}
// Une composante d'une rangée : indice brut hôte (`Src`) -> valeur de destination (`Dst`, petit-boutiste) par la table.
template <typename Src, typename Dst>
static void ConvertIntegerComponent(const uint8_t* q, size_t stride, uint32_t count, const uint16_t* lut, uint8_t* o, size_t ostride) {
  for (uint32_t i = 0; i < count; ++i, q += stride, o += ostride) {
    Src raw;
    std::memcpy(&raw, q, sizeof raw);
    const Dst v = Dst(lut[raw]);
    std::memcpy(o, &v, sizeof v);
  }
}
template <typename Dst>
static void FillIntegerComponent(uint32_t count, uint32_t value, uint8_t* o, size_t ostride) {
  const Dst v = Dst(value);
  for (uint32_t i = 0; i < count; ++i, o += ostride) std::memcpy(o, &v, sizeof v);
}
// Copie vers un format entier par tables. Faux : format hote ou de destination non couvert (chemin general).
static bool WriteBackInteger(const CopyInfo& info, const uint8_t* data, uint32_t w, uint32_t h, plume::RenderFormat fmt, uint32_t bpp,
                             bool swap, uint8_t* mem) {
  HostLayout l;
  uint32_t dest_bits = 0;
  const uint32_t dest_comps = IntegerDest(info.format, dest_bits);
  if (!dest_comps || !DescribeHost(fmt, l) || bpp != l.comps * l.bits / 8) return false;
  const uint32_t nt = info.number_type & 7;
  const std::vector<uint16_t>& lut = ComponentLut(l, dest_bits, nt, info.scale);
  // Composante de destination j <- composante logique (rouge/bleu echanges si `swap`) <- indice brut ou constante (0, alpha 1).
  int src[4];
  uint32_t constant[4];
  for (uint32_t j = 0; j < dest_comps; ++j) {
    const uint32_t logical = swap && j == 0 ? 2 : swap && j == 2 ? 0 : j;
    src[j] = logical < l.comps ? int(l.order[logical]) : -1;
    constant[j] = DestComponent(logical == 3 ? 1.0f : 0.0f, dest_bits, nt, info.scale);
  }
  const uint32_t dbpp = dest_comps * dest_bits / 8;
  const uint32_t log2bpp = dbpp == 1 ? 0 : dbpp == 2 ? 1 : dbpp == 4 ? 2 : 3;
  // Par rangee : pixels de destination contigus, ordre d'octets de la destination en un bloc (meme regle que StoreSwapped), puis
  // dispersion par plages contigues de la memoire pavee (xenos::TiledRun).
  const uint32_t x_end = std::min(info.x + info.rw, w);
  if (x_end <= info.x) return true;
  const uint32_t count = x_end - info.x;
  const uint32_t run = xenos::TiledRun(log2bpp);
  const uint32_t rows = info.y < h ? std::min(info.rh, h - info.y) : 0;
  ngpu_core::ParallelRows(rows, 16384u / std::max(count * dbpp, 1u) + 1, [&](uint32_t row0, uint32_t row1) {
  thread_local std::vector<uint8_t> line_out;
  line_out.resize(size_t(count) * dbpp + 16);
  for (uint32_t row = row0; row < row1; ++row) {
    const uint32_t py = info.y + row;
    const uint8_t* line = data + size_t(py) * w * bpp;
    // Composante par composante : aucune branche par pixel (format hôte et destination fixés pour toute la rangée).
    for (uint32_t j = 0; j < dest_comps; ++j) {
      uint8_t* o = line_out.data() + j * (dest_bits / 8);
      if (src[j] < 0) {
        if (dest_bits == 8) FillIntegerComponent<uint8_t>(count, constant[j], o, dbpp);
        else FillIntegerComponent<uint16_t>(count, constant[j], o, dbpp);
        continue;
      }
      const uint8_t* q = line + size_t(info.x) * bpp + size_t(src[j]) * (l.bits / 8);
      if (l.bits == 8 && dest_bits == 8) ConvertIntegerComponent<uint8_t, uint8_t>(q, bpp, count, lut.data(), o, dbpp);
      else if (l.bits == 8) ConvertIntegerComponent<uint8_t, uint16_t>(q, bpp, count, lut.data(), o, dbpp);
      else if (dest_bits == 8) ConvertIntegerComponent<uint16_t, uint8_t>(q, bpp, count, lut.data(), o, dbpp);
      else ConvertIntegerComponent<uint16_t, uint16_t>(q, bpp, count, lut.data(), o, dbpp);
    }
    if (dbpp >= 4) xenos::SwapEndian(line_out.data(), size_t(count) * dbpp, info.endian);
    else if (dbpp == 2 && info.endian == 1) xenos::SwapEndian(line_out.data(), size_t(count) * 2, 1);
    uint32_t px = info.x;
    const uint8_t* b = line_out.data();
    for (; px < x_end && px % run; ++px, b += dbpp)
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, log2bpp), b, dbpp);
    for (; px + run <= x_end; px += run, b += size_t(run) * dbpp)
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, log2bpp), b, size_t(run) * dbpp);
    for (; px < x_end; ++px, b += dbpp)
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, log2bpp), b, dbpp);
  }
  });
  return true;
}

// Relit la destination d'un Resolve (texture hote du noyau, echelle 1) et l'ecrit dans la memoire invitee, en pavage materiel, avec
// l'endianness de la destination. Appelee avec g.mutex tenu. Renvoie false si la relecture est refusee.
// Diagnostic (DASH_NGPU_NUICMDLOG=2) : octets non nuls et plus grande composante de la derniere surface relue.
static uint64_t g_nui_host_nonzero = 0;
static float g_nui_host_max = 0.0f;
static char g_nui_host_box[96] = "";  // diagnostic : rectangle des pixels hote non nuls et taille de la relecture
static std::atomic<uint64_t> g_wb_total_us{0}, g_wb_worst_us{0}, g_wb_refused{0}, g_wb_done{0};
static bool WriteBackFrom(const CopyInfo& info, std::span<const uint8_t> data, uint32_t w, uint32_t h, plume::RenderFormat fmt,
                             uint32_t bpp, int n, bool trace, std::chrono::steady_clock::time_point t0);
static bool WriteBackNow(const CopyInfo& info, int n, bool trace) {
  if (!info.dest || !info.pitch || !info.height) return false;
  const auto t0 = std::chrono::steady_clock::now();
  std::vector<uint8_t> data;
  uint32_t w = 0, h = 0;
  plume::RenderFormat fmt = plume::RenderFormat::UNKNOWN;
  uint32_t bpp = 0;
  float sx = 1, sy = 1;
  if (!t_host->renderer().ReadResolvedNow(info.dest, data, w, h, fmt, bpp, sx, sy) || sx != 1.0f || sy != 1.0f) {
    ++g_wb_refused;
    if (trace && g_wb_refused <= 8) std::fprintf(stderr, "[nui-resolve] #%d relecture refusee (format hote %d, echelle %g)\n", n, int(fmt), sx);
    return false;
  }
  return WriteBackFrom(info, data, w, h, fmt, bpp, n, trace, t0);
}
// Conversion au format de la destination et ecriture en memoire invitee de pixels hote deja relus (immediat ou differe).
static bool WriteBackFrom(const CopyInfo& info, std::span<const uint8_t> data, uint32_t w, uint32_t h, plume::RenderFormat fmt,
                             uint32_t bpp, int n, bool trace, std::chrono::steady_clock::time_point t0) {
  auto& total_us = g_wb_total_us;
  auto& worst_us = g_wb_worst_us;
  auto& refused = g_wb_refused;
  auto& done = g_wb_done;
  if (trace && n < 24) std::fprintf(stderr, "[nui-resolve] #%d hote : format %d, %u octets/pixel, %ux%u\n", n, int(fmt), bpp, w, h);
  static const bool host_stats = [] { const char* e = std::getenv("DASH_NGPU_NUICMDLOG"); return e && e[0] == '2'; }();
  g_nui_host_nonzero = 0;
  g_nui_host_max = 0.0f;
  if (host_stats) for (uint8_t b : data) g_nui_host_nonzero += b != 0;
  if (host_stats && bpp) {
    uint32_t x0 = w, y0 = h, x1 = 0, y1 = 0;
    for (uint32_t y = 0; y < h; ++y)
      for (uint32_t x = 0; x < w; ++x) {
        const uint8_t* q = data.data() + (size_t(y) * w + x) * bpp;
        bool nz = false;
        for (uint32_t k = 0; k < bpp; ++k) nz |= q[k] != 0;
        if (nz) { x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y); }
      }
    std::snprintf(g_nui_host_box, sizeof g_nui_host_box, "hote %ux%u, non nuls x %u-%u y %u-%u", w, h, x0, x1, y0, y1);
  }
  for (size_t k = 0; host_stats && k + bpp <= data.size(); k += bpp) {
    float v[4];
    if (!HostPixel(fmt, data.data() + k, v)) break;
    for (float c : v) if (c == c) g_nui_host_max = std::max(g_nui_host_max, std::fabs(c));
  }
  uint8_t* mem = t_host->Translate(info.dest);
  // k_DXT3A_AS_1_1_1_1 (61) : masque d'un bit par composante en blocs 4x4 de 8 octets (decodage : xenos::ExpandDXT3AAs1111) ;
  // pas et hauteur de la copie en blocs. Composante source >= 0,5 -> 1 (copies RB_COPY_CONTROL 0x00200000 de dashnui : masque
  // de la surface 160x120 qu'echantillonnent les passes suivantes).
  if (info.format == 61) {
    float v[4];
    if (!HostPixel(fmt, data.data(), v)) return false;
    static const bool fast61 = [] { const char* e = std::getenv("DASH_NGPU_WBFAST"); return !(e && e[0] == '0'); }();
    HostLayout l;
    if (fast61 && !g_wb_slow && DescribeHost(fmt, l) && bpp == l.comps * l.bits / 8 && l.bits == 8) {
      // Composante logique i >= 0,5 (HostComp, meme test que ci-dessous) par table ; absente : 0 -> 0, alpha 1 -> 1.
      static const std::array<uint8_t, 256> half = [] {
        std::array<uint8_t, 256> t{};
        for (uint32_t r = 0; r < 256; ++r) t[r] = uint8_t(r / 255.0f >= 0.5f);
        return t;
      }();
      // Ordre des bits : rouge 1, vert 2, bleu 4, alpha 8, apres l'echange rouge/bleu des cibles 8888 (comme ci-dessous).
      int src[4];
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t logical = fmt == plume::RenderFormat::R8G8B8A8_UNORM && (c == 0 || c == 2) ? 2 - c : c;
        src[c] = logical < l.comps ? int(l.order[logical]) : logical == 3 ? -2 : -1;
      }
      // Quartet des composantes hôtes (bit = composante >= 128, soit son bit de poids fort) -> quartet de destination.
      uint8_t remap[16];
      for (uint32_t n4 = 0; n4 < 16; ++n4) {
        uint32_t o = 0;
        for (uint32_t c = 0; c < 4; ++c) o |= (src[c] >= 0 ? (n4 >> src[c]) & 1u : src[c] == -2 ? 1u : 0u) << c;
        remap[n4] = uint8_t(o);
      }
      for (uint32_t by = 0; by < info.rh; ++by) {
        for (uint32_t bx = 0; bx < info.rw; ++bx) {
          uint64_t bits = 0;
          const uint32_t x0 = (info.x + bx) * 4, y0 = (info.y + by) * 4;
          if (bpp == 4 && x0 + 4 <= w && y0 + 4 <= h) {
            // Bloc entier : 4 pixels par instruction (movemask = les 16 bits de poids fort).
            for (uint32_t j = 0; j < 4; ++j) {
              const uint32_t m = uint32_t(_mm_movemask_epi8(_mm_loadu_si128(
                  reinterpret_cast<const __m128i*>(data.data() + (size_t(y0 + j) * w + x0) * 4))));
              for (uint32_t i = 0; i < 4; ++i) bits |= uint64_t(remap[(m >> (4 * i)) & 15u]) << (4 * (4 * j + i));
            }
          } else {
            for (uint32_t i = 0; i < 16; ++i) {
              const uint32_t px = x0 + i % 4, py = y0 + i / 4;
              if (px >= w || py >= h) continue;
              const uint8_t* q = data.data() + (size_t(py) * w + px) * bpp;
              uint64_t nibble = 0;
              for (uint32_t c = 0; c < 4; ++c)
                nibble |= uint64_t(src[c] >= 0 ? half[q[src[c]]] : src[c] == -2 ? 1u : 0u) << c;
              bits |= nibble << (4 * i);
            }
          }
          uint8_t block[8];
          for (int k = 0; k < 8; ++k) block[k] = uint8_t(bits >> (8 * k));
          xenos::SwapEndian(block, 8, info.endian);
          std::memcpy(mem + xenos::TiledOffset2D(int32_t(info.x + bx), int32_t(info.y + by), info.pitch, 3), block, 8);
        }
      }
      t_host->renderer().MarkLowRedMask(info.dest);
      return true;
    }
    for (uint32_t by = 0; by < info.rh; ++by) {
      for (uint32_t bx = 0; bx < info.rw; ++bx) {
        uint64_t bits = 0;
        for (uint32_t i = 0; i < 16; ++i) {
          const uint32_t px = (info.x + bx) * 4 + i % 4, py = (info.y + by) * 4 + i / 4;
          if (px >= w || py >= h) continue;
          HostPixel(fmt, data.data() + (size_t(py) * w + px) * bpp, v);
          // Cible 8888 copiee dans l'ordre memoire (Renderer::Resolve mode 3 : x = bleu) : composantes logiques retablies
          // (masque de dashnui : joueur 1 rouge, 2 vert, 3 les deux ; la foret relit x + 2y + 4z + 8w).
          if (fmt == plume::RenderFormat::R8G8B8A8_UNORM) std::swap(v[0], v[2]);
          const uint64_t nibble = (v[0] >= 0.5f ? 1u : 0u) | (v[1] >= 0.5f ? 2u : 0u) | (v[2] >= 0.5f ? 4u : 0u) | (v[3] >= 0.5f ? 8u : 0u);
          bits |= nibble << (4 * i);
        }
        uint8_t block[8];
        for (int k = 0; k < 8; ++k) block[k] = uint8_t(bits >> (8 * k));
        xenos::SwapEndian(block, 8, info.endian);
        std::memcpy(mem + xenos::TiledOffset2D(int32_t(info.x + bx), int32_t(info.y + by), info.pitch, 3), block, 8);
      }
    }
    t_host->renderer().MarkLowRedMask(info.dest);
    return true;
  }
  // Taille du pixel de destination : celle du format de la copie (le pixel hote est converti) ; format inconnu : rien d'ecrit.
  float probe[4] = {0, 0, 0, 1};
  uint8_t scratch[16];
  // Cible 8888 relue dans l'ordre memoire (Renderer::Resolve mode 3, value.bgra : rouge et bleu deja echanges) : l'ordre logique est
  // retabli puis le bit d'echange de la copie (RB_COPY_DEST_INFO bit 24) applique -> echange si les deux different.
  const bool swap = info.swap_red_blue != (fmt == plume::RenderFormat::R8G8B8A8_UNORM);
  const uint32_t dbpp = DestPixel(info.format, probe, scratch, info.number_type | (swap ? 0x100u : 0u), info.scale);
  if (!dbpp || !HostPixel(fmt, data.data(), probe)) {
    ++refused;
    static std::atomic<int> unknown{0};
    if (trace && unknown++ < 8)
      std::fprintf(stderr, "[nui-resolve] #%d destination %08X : format %u (hote %d) non converti, rien d'ecrit\n", n, info.dest, info.format, int(fmt));
    return false;
  }
  // Region ecrite : le rectangle resolu, a partir du point de destination, dans la surface (pavage 32x32 au pas de la destination).
  const uint32_t log2bpp = dbpp == 1 ? 0 : dbpp == 2 ? 1 : dbpp == 4 ? 2 : dbpp == 8 ? 3 : 4;
  // Chemin direct : hote RGBA16F -> k_16_16_16_16_FLOAT (32) sans echelle ni echange = les 4 demi-flottants tels quels (le detour
  // demi -> flottant -> demi est l'identite). L'essentiel des copies de dashnui (640x240, 4 x 320x120... : ~7 ms par tampon au banc).
  static const bool wb_fast = [] { const char* e = std::getenv("DASH_NGPU_WBFAST"); return !(e && e[0] == '0'); }();
  if (fmt == plume::RenderFormat::R16G16B16A16_FLOAT && info.format == 32 && info.scale == 1.0f && !swap && bpp == 8) {
    const uint32_t rows16 = info.y < h ? std::min(info.rh, h - info.y) : 0;
    ngpu_core::ParallelRows(rows16, 16384u / std::max(info.rw * 8, 1u) + 1, [&](uint32_t row0, uint32_t row1) {
    for (uint32_t row = row0; row < row1; ++row) {
      const uint32_t py = info.y + row;
      const uint8_t* src = data.data() + size_t(py) * w * 8;
      const uint32_t end = std::min(info.x + info.rw, w);
      uint32_t px = info.x;
      // Paires de pixels alignees : 16 octets contigus en memoire pavee (xenos::TiledRun(3)).
      if (wb_fast && !g_wb_slow) {
        if (px & 1) {
          uint8_t pixel[8];
          std::memcpy(pixel, src + size_t(px) * 8, 8);
          xenos::SwapEndian(pixel, 8, info.endian);
          std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, 3), pixel, 8);
          ++px;
        }
        for (; px + 2 <= end; px += 2) {
          uint8_t pair[16];
          std::memcpy(pair, src + size_t(px) * 8, 16);
          xenos::SwapEndian(pair, 16, info.endian);
          std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, 3), pair, 16);
        }
      }
      for (; px < end; ++px) {
        uint8_t pixel[8];
        std::memcpy(pixel, src + size_t(px) * 8, 8);
        xenos::SwapEndian(pixel, 8, info.endian);
        std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, 3), pixel, 8);
      }
    }
    });
  } else if (wb_fast && !g_wb_slow && WriteBackInteger(info, data.data(), w, h, fmt, bpp, swap, mem)) {
  } else
  for (uint32_t row = 0; row < info.rh && info.y + row < h; ++row) {
    for (uint32_t col = 0; col < info.rw && info.x + col < w; ++col) {
      const uint32_t px = info.x + col, py = info.y + row;
      float v[4];
      HostPixel(fmt, data.data() + (size_t(py) * w + px) * bpp, v);
      uint8_t pixel[16];
      DestPixel(info.format, v, pixel, info.number_type | (swap ? 0x100u : 0u), info.scale);
      // Endianness : par mot de 32 bits des 4, 8 et 16 octets ; un pixel de 16 bits n'a que le cas 8in16 ; 8 bits : rien.
      if (dbpp >= 4) xenos::SwapEndian(pixel, dbpp, info.endian);
      else if (dbpp == 2 && info.endian == 1) std::swap(pixel[0], pixel[1]);
      std::memcpy(mem + xenos::TiledOffset2D(int32_t(px), int32_t(py), info.pitch, log2bpp), pixel, dbpp);
    }
  }
  const uint64_t us = uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count());
  total_us += us;
  uint64_t prev = worst_us.load();
  while (us > prev && !worst_us.compare_exchange_weak(prev, us)) {}
  const uint64_t k = ++done;
  if (trace && k % 500 == 0)
    std::fprintf(stderr, "[nui-cost] %llu resolves relus : moyenne %.2f ms, pire %.2f ms, refus %llu\n", (unsigned long long)k, total_us.load() / 1000.0 / k,
                 worst_us.load() / 1000.0, (unsigned long long)refused.load());
  return true;
}

struct Pm4Exec {
  uint32_t cmdbuf = 0;        // adresse du tampon (traces)
  uint8_t* state = nullptr;   // ombre canonique (kCanonicalStateSize octets)
  uint64_t changed = 0;       // blocs de l'ombre ecrits depuis le dessin precedent (DrawParams::changed_blocks)
  uint64_t mask = ~0ull;      // SET_BIN_MASK_HI:LO
  uint64_t select = ~0ull;    // SET_BIN_SELECT_HI:LO
  uint32_t vs = 0, ps = 0;    // adresses physiques du microcode charge par IM_LOAD
  uint32_t vs_dwords = 0, ps_dwords = 0;
  bool vs_known = false, ps_known = false;  // faux apres IM_LOAD_IMMEDIATE (shader interne du D3D, sans objet)
  uint32_t draws = 0, copies = 0, predicated = 0, unknown_shader = 0, immediate = 0, readback = 0, other_mode = 0;
  std::vector<uint8_t> reordered_indices;  // Pm4Draw : index convertis du dessin en cours
  bool trace_copies = false;
  uint32_t coher_size = 0, exports = 0, export_bytes = 0;
  bool exported = false;  // exports du dernier dessin (hors shaders internes) termines : ses plages de coherence suivantes sont a recopier
  std::map<uint32_t, uint32_t> stream_end;  // flux d'export des dessins en attente de leurs plages : base -> fin (octets, base + compte x taille d'element)
  bool stream_flushed = false;              // une plage de coherence a ete recopiee : le prochain dessin repart d'une liste vide
  std::map<uint32_t, uint32_t> unknown_ops;
  std::map<uint32_t, uint32_t> unknown_microcode;
  // Copies (Resolve) dont la relecture est differee : ecrites en memoire invitee, dans l'ordre, au premier besoin (Pm4FlushCopies).
  struct PendingCopy {
    CopyInfo info;
    Renderer::QueuedRead read;
  };
  std::vector<PendingCopy> pending;
  uint32_t flushes = 0;
};

// Ecrit en memoire invitee, dans l'ordre, les copies differees : une seule soumission + attente du GPU pour toutes.
// Copie dont la memoire ecrite equivaut a la cible hote (chemin direct RGBA16F -> 32 de WriteBackFrom), destination entiere
// depuis (0,0) : la texture resolue peut rester liee aux fetchs 2D de ce format (Renderer::KeepResolved). Essai, DASH_NGPU_PM4KEEP=1 (defaut : memoire).
static bool Keepable(const CopyInfo& info, plume::RenderFormat fmt) {
  static const bool keep = [] { const char* e = std::getenv("DASH_NGPU_PM4KEEP"); return e && e[0] == '1'; }();
  return keep && fmt == plume::RenderFormat::R16G16B16A16_FLOAT && info.format == 32 && info.scale == 1.0f && !info.swap_red_blue &&
         info.x == 0 && info.y == 0 && info.rw >= info.pitch && info.rh >= info.height;
}
// Mesure DASH_NGPU_DIAG : temps total des vidages de copies (attente GPU comprise) et des resolutions (Pm4Copy).
struct DiagTimer {
  double& acc;
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  ~DiagTimer() { acc += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
};
void Pm4FlushCopies(Pm4Exec& x) {
  if (x.pending.empty()) return;
  DiagTimer flush_timer{g_costs.flush_total_ms};
  Renderer& renderer = t_host->renderer();
  renderer.WaitQueuedReads();
  ++x.flushes;
  for (Pm4Exec::PendingCopy& p : x.pending) {
    const Renderer::QueuedRead& r = p.read;
    bool ok = false;
    if (r.scale_x == 1.0f && r.scale_y == 1.0f) {
      // Lu en place (mémoire de relecture en cache) : une recopie préalable coûtait autant que la conversion.
      const std::span<const uint8_t> data(static_cast<const uint8_t*>(r.buffer->map()), size_t(r.width) * r.height * r.bytes_per_pixel);
      const auto w0 = std::chrono::steady_clock::now();
      static const bool wb_check = std::getenv("DASH_NGPU_WBCHECK") != nullptr;
      if (wb_check) {  // ancien chemin puis chemins rapides sur la meme destination : octets identiques attendus
        const xenos::TextureBlock blk = xenos::GetTextureBlock(p.info.format);
        const size_t n = size_t((p.info.pitch + 31) & ~31u) * ((p.info.height + 31) & ~31u) * (blk.bytes ? blk.bytes : 16u);
        uint8_t* mem = t_host->Translate(p.info.dest);
        std::vector<uint8_t> before(mem, mem + n), slow;
        g_wb_slow = true;
        WriteBackFrom(p.info, data, r.width, r.height, r.format, r.bytes_per_pixel, -1, false, w0);
        g_wb_slow = false;
        slow.assign(mem, mem + n);
        std::memcpy(mem, before.data(), n);
        static std::atomic<uint64_t> checked{0}, differ{0};
        ok = WriteBackFrom(p.info, data, r.width, r.height, r.format, r.bytes_per_pixel, -1, false, w0);
        const bool same = std::memcmp(mem, slow.data(), n) == 0;
        if (!same && differ++ < 20) {
          size_t first = 0;
          while (first < n && mem[first] == slow[first]) ++first;
          std::fprintf(stderr, "[wbcheck] DIFFERENCE hote %d -> format %u endian %u nombre %u echange %u echelle %g rect %ux%u pas %u : octet %zu/%zu "
                       "rapide %02X%02X%02X%02X ancien %02X%02X%02X%02X\n", int(r.format), p.info.format, p.info.endian, p.info.number_type,
                       p.info.swap_red_blue, p.info.scale, p.info.rw, p.info.rh, p.info.pitch, first, n, mem[first & ~3], mem[(first & ~3) + 1],
                       mem[(first & ~3) + 2], mem[(first & ~3) + 3], slow[first & ~3], slow[(first & ~3) + 1], slow[(first & ~3) + 2], slow[(first & ~3) + 3]);
        }
        if (++checked % 2000 == 0) std::fprintf(stderr, "[wbcheck] %llu copies comparees, %llu differences\n",
                                                (unsigned long long)checked.load(), (unsigned long long)differ.load());
      } else
        ok = WriteBackFrom(p.info, data, r.width, r.height, r.format, r.bytes_per_pixel, -1, false, w0);
      static const bool fmt_log = std::getenv("DASH_NGPU_NUIFMT") != nullptr;  // diagnostic : paires de formats des copies
      if (fmt_log) {
        static std::map<std::string, std::pair<uint64_t, double>> seen;
        char k[160];
        std::snprintf(k, sizeof k, "hote %d %ubpp %ux%u -> format %u endian %u nombre %u echange %u rect %ux%u pas %u dest %08X", int(r.format),
                      r.bytes_per_pixel, r.width, r.height, p.info.format, p.info.endian, p.info.number_type, p.info.swap_red_blue, p.info.rw,
                      p.info.rh, p.info.pitch, p.info.dest);
        auto& [count, ms] = seen[k];
        ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
        if (++count == 300) std::fprintf(stderr, "[nui-fmt] %s %.3f ms\n", k, ms / count);
      }
      g_costs.write_back_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - w0).count();
      r.buffer->unmap();
    }
    renderer.RecycleRead(p.read);
    if (!ok) continue;
    ++x.readback;
    t_host->Written(p.info.dest, p.info.pitch * p.info.height * 16);
    if (Keepable(p.info, p.read.format)) renderer.KeepResolved(p.info.dest, 32u | (p.info.endian & 3u) << 8);
    else renderer.ForgetResolved(p.info.dest);
    renderer.GuestMemoryWritten();
  }
  x.pending.clear();
}
// Vrai si une constante de fetch (texture : base et mips ; sommets) recouvre la destination d'une copie differee (borne haute :
// 16 octets par texel / pixel de copie). Une constante perimee ne fait que forcer une ecriture plus tot.
bool DrawReadsPending(const Pm4Exec& x) {
  if (x.pending.empty()) return false;
  static const bool why = std::getenv("DASH_NGPU_FLUSHWHY") != nullptr;  // diagnostic : copie et lecteur de chaque attente forcee
  const uint8_t* f = x.state + xenos::device::kFetchConstants;
  const Pm4Exec::PendingCopy* hit = nullptr;
  // Tailles exactes (DASH_NGPU_FLUSHEXACT=0 : bornes hautes de 16 octets par pixel) : copie = surface pavee de son format de
  // destination (pas et hauteur alignes sur 32, dimensions comptees en blocs : majorant pour les formats compresses) ; lecteur =
  // TextureByteSize de sa constante (couches empilees comprises). Les bornes hautes faisaient deborder une copie sur la texture
  // voisine (160x60 16F a 1E347000 sur le lecteur 1E35F000) : attente GPU sans lecture reelle.
  static const bool exact = [] { const char* e = std::getenv("DASH_NGPU_FLUSHEXACT"); return !(e && e[0] == '0'); }();
  auto copy_bytes = [](const CopyInfo& i) {
    if (!exact) return i.pitch * i.height * 16;
    const xenos::TextureBlock b = xenos::GetTextureBlock(i.format);
    return ((i.pitch + 31) & ~31u) * ((i.height + 31) & ~31u) * (b.bytes ? b.bytes : 16u);
  };
  auto hits = [&x, &hit, &copy_bytes](uint32_t a, uint32_t n) {
    for (const Pm4Exec::PendingCopy& p : x.pending) {
      const uint32_t d = p.info.dest & 0x1FFFFFFF, e = d + copy_bytes(p.info);
      if (a < e && d < a + n) {
        hit = &p;
        return true;
      }
    }
    return false;
  };
  auto report = [&](const char* kind, uint32_t slot, const uint32_t* w) {
    if (!why) return;
    static std::mutex mu;
    static std::map<std::string, uint64_t> seen;
    char k[200];
    std::snprintf(k, sizeof k, "%s slot %u copie %ux%u fmt %u dest %08X lecteur %08X %ux%u fmt %u dim %u empile %u", kind, slot, hit->info.pitch,
                  hit->info.height, hit->info.format, hit->info.dest, w[1] & 0x1FFFF000, (w[2] & 0x1FFF) + 1, ((w[2] >> 13) & 0x1FFF) + 1,
                  w[1] & 0x3F, (w[5] >> 9) & 3, (w[1] >> 10) & 1);
    std::lock_guard<std::mutex> l(mu);
    if (++seen[k] == 30) std::fprintf(stderr, "[flushwhy] %s\n", k);
    static std::map<std::string, uint64_t> by_class;  // totaux par classe (format, empile, nombre de copies en attente)
    static uint64_t total = 0;
    char c[100];
    std::snprintf(c, sizeof c, "%s fmt %u empile %u dim %u", kind, w[1] & 0x3F, (w[1] >> 10) & 1, (w[5] >> 9) & 3);
    ++by_class[c];
    if (++total % 3000 == 0) {
      for (const auto& [name, n] : by_class) std::fprintf(stderr, "[flushwhy-classe] %s : %llu\n", name.c_str(), (unsigned long long)n);
      std::fprintf(stderr, "[flushwhy-classe] total %llu\n", (unsigned long long)total);
    }
  };
  for (uint32_t slot = 0; slot < 32; ++slot) {
    uint32_t w[6];
    for (int k = 0; k < 6; ++k) w[k] = Be32(f + 24 * slot + 4 * k);
    if ((w[0] & 3) == 2) {  // texture
      const uint32_t width = (w[2] & 0x1FFF) + 1, height = ((w[2] >> 13) & 0x1FFF) + 1;
      uint32_t n = std::max(4096u, std::min(width * height * 16, 64u << 20));
      if (exact) {
        const xenos::TextureFetch t = xenos::DecodeTextureFetch(xenos::DeviceState{x.state}, slot);
        if (xenos::GetTextureBlock(t.format).bytes) n = std::max(4096u, std::min(xenos::TextureByteSize(t), 64u << 20));
      }
      if (hits(w[1] & 0x1FFFF000, n) || ((w[5] & 0x1FFFF000) && hits(w[5] & 0x1FFFF000, n))) {
        // Lecteur que le renderer construit sur le GPU a partir des images resolues : aucune ecriture en memoire a attendre.
        if (t_host->renderer().ServesFromResolved(xenos::DecodeTextureFetch(xenos::DeviceState{x.state}, slot))) continue;
        report("texture", slot, w);
        return true;
      }
    } else {
      for (int k = 0; k < 6; k += 2)  // trois constantes de sommets de 2 mots
        if ((w[k] & 3) == 3 && hits(w[k] & 0x1FFFFFFC, std::max(4u, ((w[k + 1] >> 2) & 0xFFFFFF) * 4))) {
          const uint32_t v[6] = {0, w[k], 0, 0, 0, 0};
          report("sommets", slot, v);
          return true;
        }
    }
  }
  return false;
}

static_assert(xenos::kCanonicalStateSize <= 64 * xenos::kStateBlockSize);  // Pm4Exec::changed
// Registres reg, reg + 1... <- mots gros-boutistes du paquet, sans autre effet.
void Pm4WriteRegs(Pm4Exec& x, uint32_t reg, const uint8_t* words, uint32_t n) { x.changed |= xenos::StoreRegisters(x.state, reg, words, n); }
// Registre de base d'un type de constante (SET_CONSTANT, LOAD_ALU_CONSTANT) : 0 ALU, 1 fetch, 2 booleens, 3 boucles, 4 registres.
uint32_t Pm4ConstBase(uint32_t type) {
  static constexpr uint32_t kBase[5] = {0x4000, 0x4800, 0x4900, 0x4908, 0x2000};
  return type < 5 ? kBase[type] : 0;
}

// Export memoire : CP_COHER_SIZE (0x0A2F) puis CP_COHER_BASE (0x0A30) suivent chaque passe qui exporte (COHER_DEST_BASE_n,
// 0x2006-0x200D) : le GPU est alors attendu et la plage [base, base + taille) recopiee des fenetres d'export dans la memoire invitee
// (seulement elle : le reste des fenetres peut avoir ete modifie par le CPU depuis leur ouverture).
// Un dessin a plusieurs flux d'export est suivi d'une plage par flux, separees par des dessins de synchronisation internes
// (PS 5DA98975 de dashnui : 1E7B0000 + 28000 puis 1D780000 + 30000, la trame profondeur + joueur) : toutes sont recopiees.
// Mesure DASH_NGPU_DIAG (ligne [ngpu-diag] nui) : temps cumule de FinishExports (soumission + attente GPU) et des recopies.
void Pm4Reg(Pm4Exec& x, uint32_t reg, const uint8_t* word) {
  Pm4WriteRegs(x, reg, word, 1);
  const uint32_t v = Be32(word);
  if (reg == 0x0A2F) x.coher_size = v;
  if (reg != 0x0A30 || t_host->records_only()) return;
  Pm4FlushCopies(x);
  Renderer& renderer = t_host->renderer();
  using dms = std::chrono::duration<double, std::milli>;
  if (renderer.ExportsPending()) {
    const auto f0 = std::chrono::steady_clock::now();
    renderer.FinishExports();
    g_costs.finish_ms += dms(std::chrono::steady_clock::now() - f0).count();
    x.exported = true;
  } else if (!x.exported) {
    return;
  }
  x.stream_flushed = true;
  const auto c0 = std::chrono::steady_clock::now();
  ++x.exports;
  if (x.trace_copies) std::fprintf(stderr, "[nui-export] apres dessin #%u : %08X + %X\n", x.draws, v & 0x1FFFFFFF, x.coher_size);
  // La plage de coherence statique peut ne couvrir que le premier emplacement d'un flux tournant (trame profondeur + joueur
  // de dashnui : 0x30000 sur 4 x 0x30000, l'emplacement venant de l'index du vertex shader) : etendue au compte du flux.
  const uint32_t base = v & 0x1FFFFFFF;
  uint32_t size = x.coher_size;
  if (auto it = x.stream_end.find(base); it != x.stream_end.end()) size = std::max(size, it->second - base);
  size = std::min(size, 16u << 20);
  // Quelques Mio par tampon : les pages sont relevées ici puis recopiées sur les fils (0,5 ms par tampon sur un seul).
  struct Page {
    const uint8_t* src;
    uint8_t* dst;
    uint32_t address, size;
  };
  static thread_local std::vector<Page> pages;
  pages.clear();
  for (uint32_t off = 0; off < size; off += 4096) {
    const uint32_t n = std::min(4096u, size - off);
    const uint8_t* src = renderer.ExportedBytes(base + off, n);
    uint8_t* dst = t_host->Translate(base + off);
    if (src && dst) pages.push_back({src, dst, base + off, n});
  }
  const Page* list = pages.data();  // thread_local : les fils lisent celle de l'appelant par ce pointeur
  ngpu_core::ParallelRows(uint32_t(pages.size()), 16, [list](uint32_t first, uint32_t last) {
    for (uint32_t i = first; i < last; ++i) std::memcpy(list[i].dst, list[i].src, list[i].size);
  });
  for (const Page& page : pages) {
    x.export_bytes += page.size;
    g_costs.copy_bytes += page.size;
    t_host->Written(page.address, page.size);
    renderer.GuestMemoryWritten();
  }
  g_costs.copy_ms += dms(std::chrono::steady_clock::now() - c0).count();
  if (x.trace_copies) {
    // Mots de 16 bits gros-boutistes de la plage : non nuls et repartition modulo 4 (indice de joueur de la profondeur).
    const uint8_t* m = t_host->Translate(base);
    uint32_t nonzero = 0, mod[4] = {}, half[2] = {};
    for (uint32_t k = 0; k + 2 <= size; k += 2) {
      const uint32_t w = uint32_t(m[k]) << 8 | m[k + 1];
      if (w) { ++nonzero; ++mod[w & 3]; }
      if ((w & 3) == 1) ++half[(k >> 1) & 1];
    }
    if (size >= 0x28000) {
      // Simulation du masque (PS 166C73E7, 160x120) : texel (2x, 2y) de la texture 320x240 k_16_16 en tuiles, mot haut, valeur mod 4.
      uint32_t sim[4] = {};
      for (uint32_t y = 0; y < 240; y += 2)
        for (uint32_t xx = 0; xx < 320; xx += 2) {
          const uint32_t o = uint32_t(xenos::TiledOffset2D(int32_t(xx), int32_t(y), 320, 2));
          if (o + 2 > 0x4B000) continue;
          ++sim[(uint32_t(m[o]) << 8 | m[o + 1]) & 3];
        }
      std::fprintf(stderr, "[nui-export] simulation du masque (tuiles, mot haut) mod 4 : %u %u %u %u\n", sim[0], sim[1], sim[2], sim[3]);
    }
    std::fprintf(stderr, "[nui-export] %08X : %u mots 16 bits non nuls, mod 4 : %u %u %u %u ; mod 1 en mot haut/bas %u/%u\n", base, nonzero, mod[0], mod[1], mod[2], mod[3], half[0], half[1]);
  }
}

// Fenetres d'export des COHER_DEST_BASE_n du dessin : ouvertes une fois, remplies depuis la memoire invitee.
void Pm4ExportWindows(Pm4Exec& x) {
  const xenos::DeviceState st{x.state};
  // Constantes de flux (eA) : x = 0x40000000 | adresse >> 2, y/z/w = 2^23 + index / format / compte (memExport de shader_common.h).
  // Plusieurs dessins exportent avant que les plages de coherence arrivent (dashnui : couleur puis profondeur, puis les trois plages) :
  // leurs flux s'ajoutent. Oublier ceux de la couleur ne recopiait que l'emplacement 0 sur 4 (image de la camera blanche, Kinect Tuner).
  if (x.stream_flushed) x.stream_end.clear(), x.stream_flushed = false;
  for (uint32_t bank : {xenos::device::kVertexConstants, xenos::device::kPixelConstants})
    for (uint32_t c = 0; c < 256; ++c) {
      const uint8_t* k = x.state + bank + 16 * c;
      const uint32_t sx = Be32(k), sy = Be32(k + 4), sz = Be32(k + 8), sw = Be32(k + 12);
      if ((sx >> 30) != 1 || (sy >> 23) != 0x96 || (sz >> 23) != 0x96 || (sw >> 23) != 0x96) continue;
      uint32_t log2 = 2;
      switch ((sz >> 8) & 63) {
        case 2: case 8: case 9: log2 = 0; break;
        case 3: case 4: case 5: case 10: case 15: case 24: case 30: log2 = 1; break;
        case 26: case 32: case 37: log2 = 3; break;
        case 38: log2 = 4; break;
        default: break;
      }
      const uint32_t b = (sx << 2) & 0x1FFFFFFF;
      const uint64_t end = std::min<uint64_t>(uint64_t(b) + (uint64_t(sw & 0x7FFFFF) << log2), 0x20000000u);
      uint32_t& e = x.stream_end[b];
      e = std::max(e, uint32_t(end));
    }
  for (uint32_t r = 0x2006; r <= 0x200D; ++r) {
    const uint32_t b = st.Reg(r) & 0x1FFFFFFF;
    if (!b) continue;
    // Un flux plus long qu'une fenetre (couleur de dashnui : 4 x 640x480x4 = 4,7 Mio) prend aussi les suivantes, comme le Draw les nomme.
    const auto stream = x.stream_end.find(b);
    const uint32_t end = std::min<uint32_t>(stream != x.stream_end.end() ? std::max(stream->second, b + 1) : b + 1, b + 4 * Renderer::kExportWindowSize);
    for (uint32_t w = b; w < end; w += Renderer::kExportWindowSize) {
      bool fresh = false;
      uint8_t* window = t_host->renderer().ExportWindow(w, fresh);
      if (window && fresh) {
        const uint32_t n = std::min<uint32_t>(Renderer::kExportWindowSize, 0x20000000u - w);
        std::memcpy(window, t_host->Translate(w), n);
      }
    }
  }
}

// Copie EDRAM -> memoire (RB_MODECONTROL = 6) : Resolve natif de la cible choisie, puis relecture dans la memoire invitee.
void Pm4Copy(Pm4Exec& x) {
  DiagTimer resolve_timer{g_costs.resolve_ms};
  const xenos::DeviceState st{x.state};
  const uint32_t control = st.Reg(0x2318), dest_info = st.Reg(0x231B);  // RB_COPY_CONTROL, RB_COPY_DEST_INFO
  const uint32_t source = control & 7;                                    // 0..3 cible couleur, 4 profondeur
  ResolveCall resolve;
  resolve.state.data = x.state;
  resolve.flags = (source == 4 ? 4u : 0u) | (control & 0x300);  // 0x100 / 0x200 : effacement couleur / profondeur apres la copie
  resolve.color_target = source < 4 ? source : 0;
  resolve.unscaled = true;
  ++x.copies;
  bool bias_applied = false;
  resolve.bias_applied = &bias_applied;
  t_host->renderer().Resolve(resolve);
  static const bool defer = [] { const char* e = std::getenv("DASH_NGPU_NUIDEFER"); return !e || std::strcmp(e, "0") != 0; }();
  CopyInfo info;
  info.flags = resolve.flags;
  info.dest = st.Reg(0x2319) & 0xFFFFF000;
  info.pitch = st.Reg(0x231A) & 0x3FFF;
  info.height = (st.Reg(0x231A) >> 16) & 0x3FFF;
  info.rw = info.pitch;
  info.rh = info.height;
  info.endian = dest_info & 7;
  info.format = (dest_info >> 7) & 0x3F;
  info.number_type = (dest_info >> 13) & 7;
  info.swap_red_blue = (dest_info >> 24) & 1;
  info.scale = bias_applied ? 1.0f : std::ldexp(1.0f, int32_t(dest_info << 10) >> 26);  // RB_COPY_DEST_INFO bits 16-21, signe
  if (defer && !x.trace_copies && info.dest && info.pitch && info.height) {
    Pm4Exec::PendingCopy p;
    p.info = info;
    if (t_host->renderer().QueueResolvedRead(info.dest, p.read)) {
      x.pending.push_back(std::move(p));
      return;
    }
  }
  const bool ok = WriteBackNow(info, -1, false);
  if (ok) ++x.readback;
  if (ok) t_host->Written(info.dest, info.pitch * info.height * 16);  // borne haute (16 octets par pixel)
  if (ok) t_host->renderer().ForgetResolved(info.dest);
  if (ok) t_host->renderer().GuestMemoryWritten();
  if (x.trace_copies) {
    uint32_t nz = 0;
    const uint8_t* m = t_host->Translate(info.dest);
    for (uint32_t k = 0; m && k < info.pitch * info.height; ++k) nz += Be32(m + 4 * size_t(k)) != 0;
    std::fprintf(stderr, "[nui-copy] #%u dest %08X %ux%u source %u controle %08X info %08X surface %08X couleur %08X %08X %08X %08X masque %08X : %s, %u mots non nuls (hote : %llu octets non nuls, max %g)\n", x.copies,
                 info.dest, info.pitch, info.height, source, control, dest_info, st.Reg(0x2000), st.Reg(0x2001), st.Reg(0x2003), st.Reg(0x2004),
                 st.Reg(0x2005), st.Reg(xenos::reg::RB_COLOR_MASK), ok ? "relue" : "REFUSEE", nz, (unsigned long long)g_nui_host_nonzero, g_nui_host_max);
    std::fprintf(stderr, "[nui-copy] #%u %s\n", x.copies, g_nui_host_box);
  }
}

void Pm4Draw(Pm4Exec& x, uint32_t initiator, uint32_t index_base, uint32_t index_info, bool dma) {
  if (!(x.mask & x.select)) {
    ++x.predicated;
    return;
  }
  const xenos::DeviceState st{x.state};
  const uint32_t mode = st.Reg(0x2208) & 7;  // RB_MODECONTROL : 4 couleur+profondeur, 5 profondeur, 6 copie
  if (t_host->records_only()) {
    if (mode == 6) ++x.other_mode;   // copie EDRAM non suivie, comptee
  } else {
    if (mode == 6) return Pm4Copy(x);
    if (DrawReadsPending(x)) Pm4FlushCopies(x);
  }
  if (mode == 6) return;
  if (mode != 4 && mode != 5) {
    ++x.other_mode;
    return;
  }
  const uint32_t prim = initiator & 0x3F, source = (initiator >> 6) & 3, count = initiator >> 16;
  const bool idx32 = (initiator >> 11) & 1;
  if (!x.vs_known || !x.vs || (mode == 4 && x.ps && !x.ps_known)) {
    ++x.immediate;  // shader interne (IM_LOAD_IMMEDIATE)
    return;
  }
  // Pixel shader d'abord : la partie physique du vertex shader vit dans un tampon de la facade.
  ShaderRef vs, ps;
  const bool has_ps = mode == 4 && x.ps;
  if (has_ps && !t_host->FindShader(false, x.ps, x.ps_dwords, ps)) {
    ++x.unknown_shader;
    ++x.unknown_microcode[x.ps];
    return;
  }
  if (!t_host->FindShader(true, x.vs, x.vs_dwords, vs)) {
    ++x.unknown_shader;
    ++x.unknown_microcode[x.vs];
    return;
  }
  DrawParams src;
  src.primitive = prim;
  src.count = count;
  if (source == 2) {
    src.start = st.Reg(0x2102);  // indices automatiques + VGT_INDX_OFFSET
  } else if (source == 0 && dma) {
    src.base_vertex = st.Reg(0x2102);
    src.indices32 = idx32;
    src.indices_address = index_base & 0x1FFFFFFF;
    src.indices_size = count * (idx32 ? 4 : 2);
    if (const uint32_t order = index_info >> 30; !xenos::UsualIndexOrder(order, idx32)) {
      static std::atomic<uint32_t> reported{0};  // une ligne par ordre et par largeur
      if (const uint32_t bit = 1u << (order * 2 + idx32); !(reported.fetch_or(bit) & bit))
        std::fprintf(stderr, "[pm4] index %u bits demandes dans l'ordre %u : convertis\n", idx32 ? 32 : 16, order);
      x.reordered_indices.resize(src.indices_size);
      xenos::CanonicalIndices(t_host->Translate(0), src.indices_address, count, idx32, order, x.reordered_indices.data());
      src.inline_indices = x.reordered_indices.data();
    }
  } else {
    ++x.other_mode;  // indices en ligne : absents des tampons de dashnui
    return;
  }
  const uint32_t mask = st.Reg(xenos::reg::RB_COLOR_MASK);
  src.color_targets = 1;
  for (uint32_t t = 1; t < 4; ++t)
    if ((mask >> (4 * t)) & 0xF) src.color_targets = t + 1;
  ++x.draws;
  x.exported = false;
  if (!t_host->records_only()) Pm4ExportWindows(x);
  if (x.trace_copies) {
    const uint8_t* f = x.state + xenos::device::kFetchConstants;
    std::fprintf(stderr, "[nui-draw] #%u cles vs %016llX ps %016llX ; fetch0 d3 %08X d4 %08X fetch1 d3 %08X\n", x.draws, (unsigned long long)vs.key, (unsigned long long)ps.key,
                 Be32(f + 12), Be32(f + 16), Be32(f + 36));
    {
      std::string cs;
      for (uint32_t c : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u, 28u, 40u}) {
        char t[96];
        float v[4];
        for (uint32_t i = 0; i < 4; ++i) {
          const uint32_t w = Be32(x.state + xenos::device::kPixelConstants + 16 * c + 4 * i);
          std::memcpy(&v[i], &w, 4);
        }
        std::snprintf(t, sizeof t, " c%u(%g %g %g %g)", c, v[0], v[1], v[2], v[3]);
        cs += t;
      }
      std::fprintf(stderr, "[nui-draw] #%u constantes PS%s\n", x.draws, cs.c_str());
      std::fprintf(stderr, "[nui-draw] #%u boucles PS i16-i19 %08X %08X %08X %08X\n", x.draws,
                   Be32(x.state + xenos::device::kPixelLoopConstants), Be32(x.state + xenos::device::kPixelLoopConstants + 4),
                   Be32(x.state + xenos::device::kPixelLoopConstants + 8), Be32(x.state + xenos::device::kPixelLoopConstants + 12));
      std::string vcs;
      for (uint32_t c = 0; c < 6; ++c) {
        char t[96];
        float v[4];
        for (uint32_t i = 0; i < 4; ++i) {
          const uint32_t w = Be32(x.state + xenos::device::kVertexConstants + 16 * c + 4 * i);
          std::memcpy(&v[i], &w, 4);
        }
        std::snprintf(t, sizeof t, " c%u(%g %g %g %g)", c, v[0], v[1], v[2], v[3]);
        vcs += t;
      }
      std::fprintf(stderr, "[nui-draw] #%u constantes VS%s ; fetch16 d0-d5 %08X %08X %08X %08X %08X %08X\n", x.draws, vcs.c_str(),
                   Be32(f + 24 * 16), Be32(f + 24 * 16 + 4), Be32(f + 24 * 16 + 8), Be32(f + 24 * 16 + 12),
                   Be32(f + 24 * 16 + 16), Be32(f + 24 * 16 + 20));
      std::string ts;
      for (uint32_t slot = 0; slot < 32; ++slot) {
        const xenos::TextureFetch t = xenos::DecodeTextureFetch(st, slot);
        if (!t.valid) continue;
        char tb[80];
        std::snprintf(tb, sizeof tb, " t%u:%08X %ux%u f%u sw%03X", slot, t.address, t.width, t.height, t.format, t.swizzle);
        ts += tb;
        // Diagnostic (DASH_NGPU_NUIDUMP=dossier) : memoire de la texture au moment du dessin trace (reproduction CPU des shaders).
        if (static const char* dump = std::getenv("DASH_NGPU_NUIDUMP"); dump) {
          char path[256];
          std::snprintf(path, sizeof path, "%s/%08X_d%u_t%u_%08X_%ux%u_f%u.bin", dump, x.cmdbuf, x.draws, slot, t.address, t.width, t.height, t.format);
          if (FILE* out = std::fopen(path, "wb")) {
            std::fwrite(t_host->Translate(t.address & 0x1FFFFFFF), 1, xenos::TextureByteSize(t), out);
            std::fclose(out);
          }
        }
      }
      std::fprintf(stderr, "[nui-draw] #%u textures%s\n", x.draws, ts.c_str());
    }
    for (uint32_t slot : {94u, 95u}) {
      const uint32_t d0 = Be32(f + 8 * slot), d1 = Be32(f + 8 * slot + 4);
      std::fprintf(stderr, "[nui-draw] #%u vfetch %u : %08X %08X", x.draws, slot, d0, d1);
      const uint8_t* m = (d0 & 3) == 3 ? t_host->Translate(d0 & 0x1FFFFFFC) : nullptr;
      for (uint32_t k = 0; m && k < (slot == 94 ? 16u : 12u); ++k) {
        uint32_t w = Be32(m + 4 * size_t((slot == 95 ? src.start * 3 : 0) + k));
        if ((d1 & 3) == 0) w = __builtin_bswap32(w);  // boutisme 0 : octets dans l'ordre hote
        float fv;
        std::memcpy(&fv, &w, 4);
        std::fprintf(stderr, " %g", fv);
      }
      std::fprintf(stderr, "\n");
    }
    std::fprintf(stderr, "[nui-draw] #%u vs %08X ps %08X prim %u n %u source %u debut %u cibles %u surface %08X couleur %08X mode %u fetch0 %08X %08X %08X fetch1 %08X %08X vport %08X %08X depth %08X masque %08X melange %08X mode_su %08X vte %08X vport_y %08X %08X z %08X %08X stencil %08X profondeur %08X\n",
                 x.draws, x.vs, x.ps, prim, count, source, src.start, src.color_targets, st.Reg(0x2000), st.Reg(0x2001), mode, Be32(f), Be32(f + 4),
                 Be32(f + 8), Be32(f + 24), Be32(f + 28), st.Reg(0x210F), st.Reg(0x2110), st.Reg(0x2200), st.Reg(0x2104),
                 st.Reg(0x2201), st.Reg(0x2205), st.Reg(0x2206), st.Reg(0x2111), st.Reg(0x2112), st.Reg(0x2113), st.Reg(0x2114), st.Reg(0x210D), st.Reg(0x2002));
  }
  const auto d0 = StatClock::now();
  src.changed_blocks = std::exchange(x.changed, 0);
  t_host->Draw(vs, has_ps ? &ps : nullptr, x.state, src);
  g_costs.draw_ms += StatClock::MsSince(d0);
  if (x.trace_copies && mode == 4) {
    static const bool after = std::getenv("DASH_NGPU_NUIDRAWREAD") != nullptr;  // diagnostic : cible relue apres chaque dessin trace
    if (after)
      for (uint32_t t = 0; t < std::max(1u, src.color_targets); ++t)
        std::fprintf(stderr, "[nui-draw] #%u apres : %s\n", x.draws, t_host->renderer().DebugColorStats(st, t).c_str());
  }
}

void Pm4Run(Pm4Exec& x, uint32_t address, uint32_t words, int depth);

void Pm4Op(Pm4Exec& x, uint32_t op, const uint8_t* a, uint32_t n, int depth) {
  auto A = [&](uint32_t k) { return k < n ? Be32(a + 4 * size_t(k)) : 0u; };
  switch (op) {
    case 0x2D: {  // SET_CONSTANT (decalage | type << 16, valeurs)
      const uint32_t ot = A(0), first = Pm4ConstBase((ot >> 16) & 0xFF);
      if (first && n > 1)
        Pm4WriteRegs(x, first + (ot & 0x7FF), a + 4, n - 1);
      break;
    }
    case 0x2F: {  // LOAD_ALU_CONSTANT (adresse, decalage | type << 16, taille en mots)
      const uint32_t ot = A(1), first = Pm4ConstBase((ot >> 16) & 0xFF), size = A(2) & 0xFFF;
      const uint8_t* src = t_host->Translate(A(0) & 0x1FFFFFFF);
      if (first && src && size)
        Pm4WriteRegs(x, first + (ot & 0x7FF), src, size);
      break;
    }
    case 0x27: {  // IM_LOAD (adresse | type, debut << 16 | taille)
      const uint32_t at = A(0), type = at & 3, address = at & 0x1FFFFFFC;
      if (type == 0) x.vs = address, x.vs_dwords = A(1) & 0xFFFF, x.vs_known = true;
      else if (type == 1) x.ps = address, x.ps_dwords = A(1) & 0xFFFF, x.ps_known = true;
      break;
    }
    case 0x2B: {  // IM_LOAD_IMMEDIATE : shader interne du D3D (dessins de synchronisation), sans objet
      const uint32_t type = A(0) & 3;
      if (type == 0) x.vs_known = false;
      else if (type == 1) x.ps_known = false;
      break;
    }
    case 0x22: Pm4Draw(x, A(1), A(2), n >= 4 ? A(3) : 0, n >= 4); break;  // DRAW_INDX (requete de visibilite, initiateur, [base, taille d'indices])
    case 0x36: Pm4Draw(x, A(0), 0, 0, false); break;    // DRAW_INDX_2 (initiateur, [indices en ligne])
    case 0x60: x.mask = (x.mask & ~0xFFFFFFFFull) | A(0); break;                      // SET_BIN_MASK_LO
    case 0x61: x.mask = (x.mask & 0xFFFFFFFFull) | uint64_t(A(0)) << 32; break;       // SET_BIN_MASK_HI
    case 0x62: x.select = (x.select & ~0xFFFFFFFFull) | A(0); break;                  // SET_BIN_SELECT_LO
    case 0x63: x.select = (x.select & 0xFFFFFFFFull) | uint64_t(A(0)) << 32; break;   // SET_BIN_SELECT_HI
    case 0x3F: case 0x37:  // INDIRECT_BUFFER(_PFD)
      if (depth < 4) Pm4Run(x, A(0), A(1) & 0xFFFFF, depth + 1);
      break;
    case 0x3C:  // WAIT_REG_MEM (fonction/espace, adresse|registre, reference, masque, intervalle)
      if (x.trace_copies) {
        const uint32_t addr = A(1);
        const bool mem = (A(0) >> 4) & 1;
        const uint32_t cur = mem ? Be32(t_host->Translate(addr & 0x1FFFFFFC)) : 0u;
        std::fprintf(stderr, "[nui-wait] dessins %u : WAIT_REG_MEM %08X %08X ref %08X masque %08X ; valeur actuelle %08X%s\n", x.draws,
                     A(0), addr, A(2), A(3), cur, mem ? "" : " (registre)");
      }
      break;
    case 0x3B: case 0x3D: case 0x3E: case 0x46: case 0x58: case 0x59: case 0x5B:  // traces : MEM_WRITE, REG_TO_MEM, EVENT_WRITE*...
      if (x.trace_copies)
        std::fprintf(stderr, "[nui-sync] dessins %u : op %02X %08X %08X %08X %08X\n", x.draws, op, A(0), A(1), A(2), A(3));
      break;
    // Synchronisation, evenements, caches : sans objet pour un rendu synchrone.
    case 0x10: case 0x21: case 0x26: case 0x54:
    case 0x5D: case 0x5E:
      break;
    default:
      ++x.unknown_ops[op];
      break;
  }
}

void Pm4Run(Pm4Exec& x, uint32_t address, uint32_t words, int depth) {
  const uint8_t* p = t_host->Translate(address & 0x1FFFFFFF);
  if (!p) return;
  auto W = [&](uint32_t k) { return Be32(p + 4 * size_t(k)); };
  uint32_t i = 0;
  while (i < words) {
    const uint32_t h = W(i);
    switch (h >> 30) {
      case 0: {  // ecriture de registres consecutifs (ou d'un seul, bit 15)
        const uint32_t n = ((h >> 16) & 0x3FFF) + 1, reg = h & 0x7FFF;
        const bool one = h & 0x8000;
        const uint32_t held = std::min(n, words - i - 1);
        const uint8_t* values = p + 4 * size_t(i + 1);
        if (one || (reg <= 0x0A30 && reg + held > 0x0A2F)) {  // un seul registre, ou plage de coherence (Pm4Reg) : un par un
          for (uint32_t k = 0; k < held; ++k) Pm4Reg(x, reg + (one ? 0 : k), values + 4 * size_t(k));
        } else if (held) {
          Pm4WriteRegs(x, reg, values, held);
        }
        i += 1 + n;
        break;
      }
      case 1:  // deux registres
        if (i + 2 < words) {
          Pm4Reg(x, h & 0x7FF, p + 4 * size_t(i + 1));
          Pm4Reg(x, (h >> 11) & 0x7FF, p + 4 * size_t(i + 2));
        }
        i += 3;
        break;
      case 2:
        ++i;
        break;
      default: {
        const uint32_t n = ((h >> 16) & 0x3FFF) + 1, op = (h >> 8) & 0x7F;
        if (i + n < words + 1) Pm4Op(x, op, p + 4 * size_t(i + 1), std::min(n, words - i - 1), depth);
        i += 1 + n;
        break;
      }
    }
  }
}
}  // namespace

Costs& costs() { return g_costs; }

namespace {
std::atomic<int64_t> g_last_run_end{0}, g_last_burst_start{0};  // horloge steady_clock, ns
int64_t SteadyNs(std::chrono::steady_clock::time_point t) { return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count(); }
}  // namespace

std::chrono::steady_clock::time_point LastBurstStart() {
  return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(g_last_burst_start.load(std::memory_order_relaxed)));
}

std::chrono::steady_clock::time_point LastRunEnd() {
  return std::chrono::steady_clock::time_point(std::chrono::nanoseconds(g_last_run_end.load(std::memory_order_relaxed)));
}

namespace {
// Fréquence en MHz lue dans un fichier sysfs (0 : illisible) ; `per_mhz` : unités du fichier par MHz.
double ReadMhz(const std::string& path, double per_mhz) {
  std::ifstream f(path);
  double v = 0;
  return f >> v ? v / per_mhz : 0.0;
}
// Horloge du GPU (amdgpu : hwmon freq1_input, en Hz) ; vide si le pilote ne la donne pas.
std::string FindGpuClock() {
  std::error_code ec;
  for (int card = 0; card < 8; ++card) {
    const std::string hwmon = "/sys/class/drm/card" + std::to_string(card) + "/device/hwmon";
    for (const auto& entry : std::filesystem::directory_iterator(hwmon, ec))
      if (std::filesystem::exists(entry.path() / "freq1_input", ec)) return (entry.path() / "freq1_input").string();
  }
  return {};
}
double ThreadCpuMs() {
  timespec t{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}

struct RunSample {
  double ms, cpu_ms, wait_ms;
  uint64_t waits;
};
void NoteRun(const RunSample& run) {
  const auto now = std::chrono::steady_clock::now();
  const int64_t end = SteadyNs(now), start = end - int64_t(run.ms * 1e6);
  if (start - g_last_run_end.load(std::memory_order_relaxed) > 3'000'000) g_last_burst_start.store(start, std::memory_order_relaxed);
  g_last_run_end.store(end, std::memory_order_relaxed);
  static std::mutex mu;
  static auto since = now, clocks_read = now - std::chrono::seconds(1);
  static double sum = 0, worst = 0, cpu_sum = 0, wait_sum = 0, gpu_mhz = 0, cpu_mhz = 0;
  static uint64_t waits = 0;
  static uint32_t n = 0, gpu_samples = 0, cpu_samples = 0;
  std::lock_guard<std::mutex> lock(mu);
  sum += run.ms;
  worst = std::max(worst, run.ms);
  cpu_sum += run.cpu_ms;
  wait_sum += run.wait_ms;
  waits += run.waits;
  ++n;
  // En fin de tampon, au plus 10 fois par seconde (sur certains APU la lecture interroge le microcontrôleur d'alimentation).
  if (now - clocks_read >= std::chrono::milliseconds(100)) {
    clocks_read = now;
    static const std::string gpu_clock = FindGpuClock();
    if (const double v = gpu_clock.empty() ? 0.0 : ReadMhz(gpu_clock, 1e6); v > 0) gpu_mhz += v, ++gpu_samples;
    const std::string cpu_clock = "/sys/devices/system/cpu/cpu" + std::to_string(sched_getcpu()) + "/cpufreq/scaling_cur_freq";
    if (const double v = ReadMhz(cpu_clock, 1e3); v > 0) cpu_mhz += v, ++cpu_samples;
  }
  const double secs = std::chrono::duration<double>(now - since).count();
  if (secs < 30) return;
  std::fprintf(stderr,
               "[nui] calcul des tampons : %.1f/s, %.1f ms en moyenne (max %.1f), occupation %.0f %% ; par tampon : attente GPU %.1f ms "
               "(%.1f attentes), processeur du fil %.1f ms ; fréquences moyennes : GPU %.0f MHz, CPU %.0f MHz\n",
               n / secs, sum / n, worst, sum / (secs * 10), wait_sum / n, double(waits) / n, cpu_sum / n,
               gpu_samples ? gpu_mhz / gpu_samples : 0.0, cpu_samples ? cpu_mhz / cpu_samples : 0.0);
  since = now;
  sum = worst = cpu_sum = wait_sum = gpu_mhz = cpu_mhz = 0;
  waits = 0;
  n = gpu_samples = cpu_samples = 0;
}
}  // namespace

RunClock::RunClock(const Renderer* renderer)
    : start_(std::chrono::steady_clock::now()), cpu_ms_(ThreadCpuMs()), wait_ms_(renderer ? renderer->submit_wait_ms() : 0),
      waits_(renderer ? renderer->submit_waits() : 0) {}

double RunClock::Stop(const Renderer* renderer) {
  const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
  NoteRun({ms, ThreadCpuMs() - cpu_ms_, renderer ? renderer->submit_wait_ms() - wait_ms_ : 0, renderer ? renderer->submit_waits() - waits_ : 0});
  return ms;
}

bool WriteBack(Host& host, const CopyInfo& info, int n, bool trace) {
  const HostScope scope(host);
  return WriteBackNow(info, n, trace);
}

std::vector<Segment> Segments(const Host& host, const uint8_t* base, uint32_t cmdbuf) {
  std::vector<Segment> v;
  const uint32_t address_at = host.segment_address_first() ? 8 : 12, size_at = 20 - address_at;
  for (uint32_t p = Be32(base + cmdbuf + 0x74); p && v.size() < 256; p = Be32(base + p)) {
    const uint32_t n = Be32(base + p + 4);
    for (uint32_t k = 0; k < n && v.size() < 256; ++k)
      v.push_back({Be32(base + p + address_at + 8 * k), Be32(base + p + size_at + 8 * k) & 0xFFFFFF});
  }
  return v;
}

RunStats ExecuteCommandBuffer(Host& host, const uint8_t* base, uint32_t cmdbuf, uint32_t select_hi, uint8_t* state, bool trace) {
  const HostScope scope(host);
  Pm4Exec x;
  x.cmdbuf = cmdbuf;
  x.state = state;
  x.select = 0xFFFFFFFFull | uint64_t(select_hi) << 32;  // le creneau ne fixe que SET_BIN_SELECT_HI
  x.trace_copies = trace;
  RunStats r;
  for (const Segment& s : Segments(host, base, cmdbuf)) {
    ++r.segments;
    Pm4Run(x, s.address, s.words, 0);
  }
  Pm4FlushCopies(x);  // la NUI lit ses resultats apres le tampon (rappels)
  g_costs.flushes += x.flushes;
  g_costs.copies += x.copies;
  r.draws = x.draws;
  r.copies = x.copies;
  r.readback = x.readback;
  r.predicated = x.predicated;
  r.unknown_shader = x.unknown_shader;
  r.immediate = x.immediate;
  r.other_mode = x.other_mode;
  r.exports = x.exports;
  r.export_bytes = x.export_bytes;
  r.unknown_ops = std::move(x.unknown_ops);
  r.unknown_microcode = std::move(x.unknown_microcode);
  return r;
}

}  // namespace native_gpu::nui
