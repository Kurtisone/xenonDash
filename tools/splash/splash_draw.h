// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash launch screen: CPU drawing (SDL is built without its renderer) into a BGRA buffer. Original artwork.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <imstb_truetype.h>

#include "splash_model.h"

namespace splash {

constexpr float kPi = 3.14159265f;

struct Rgb {
  float r, g, b;
};
constexpr Rgb Hex(uint32_t v) { return {float((v >> 16) & 255), float((v >> 8) & 255), float(v & 255)}; }
inline Rgb Mix(Rgb a, Rgb b, float t) { return {a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }
inline float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

class Canvas {
 public:
  int w = 0, h = 0;
  std::vector<uint32_t> px;  // 0xAARRGGBB : octets B,G,R,A (VK_FORMAT_B8G8R8A8_UNORM)

  void Resize(int nw, int nh) {
    w = nw;
    h = nh;
    px.assign(size_t(w) * h, 0xFF000000u);
  }
  void Blend(int x, int y, Rgb c, float a) {
    if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
    uint32_t& d = px[size_t(y) * w + x];
    a = std::min(a, 1.0f);
    const float r = ((d >> 16) & 255) + (c.r - ((d >> 16) & 255)) * a;
    const float g = ((d >> 8) & 255) + (c.g - ((d >> 8) & 255)) * a;
    const float b = (d & 255) + (c.b - (d & 255)) * a;
    d = 0xFF000000u | (uint32_t(r + 0.5f) << 16) | (uint32_t(g + 0.5f) << 8) | uint32_t(b + 0.5f);
  }
  // Appelle f(x, y) au centre des pixels de la boîte.
  template <class F>
  void Box(float x0, float y0, float x1, float y1, F f) {
    const int ix0 = std::max(0, int(x0)), iy0 = std::max(0, int(y0));
    const int ix1 = std::min(w, int(x1) + 2), iy1 = std::min(h, int(y1) + 2);
    for (int y = iy0; y < iy1; y++)
      for (int x = ix0; x < ix1; x++) f(x, y, x + 0.5f, y + 0.5f);
  }
  // Rectangle arrondi à dégradé vertical.
  void RoundRect(float x, float y, float rw, float rh, float r, Rgb top, Rgb bottom, float alpha = 1) {
    if (rw <= 0 || rh <= 0) return;
    r = std::min({r, rw / 2, rh / 2});
    Box(x, y, x + rw, y + rh, [&](int ix, int iy, float fx, float fy) {
      const float dx = std::max({x + r - fx, fx - (x + rw - r), 0.0f});
      const float dy = std::max({y + r - fy, fy - (y + rh - r), 0.0f});
      const float inside = std::min({fx - x, x + rw - fx, fy - y, y + rh - fy}) + 0.5f;
      const float cov = Clamp01(std::min(r - std::sqrt(dx * dx + dy * dy) + 0.5f, inside));
      Blend(ix, iy, Mix(top, bottom, Clamp01((fy - y) / rh)), cov * alpha);
    });
  }
  void Disc(float cx, float cy, float r, Rgb c, float alpha = 1) {
    Box(cx - r, cy - r, cx + r, cy + r, [&](int ix, int iy, float fx, float fy) {
      Blend(ix, iy, c, Clamp01(r - std::hypot(fx - cx, fy - cy) + 0.5f) * alpha);
    });
  }
  // Halo : opacité décroissante de r0 à r1.
  void Glow(float cx, float cy, float r0, float r1, Rgb c, float alpha) {
    Box(cx - r1, cy - r1, cx + r1, cy + r1, [&](int ix, int iy, float fx, float fy) {
      const float t = Clamp01((r1 - std::hypot(fx - cx, fy - cy)) / (r1 - r0));
      Blend(ix, iy, c, t * t * alpha);
    });
  }
  // Arc d'anneau, angles en radians, 0 en haut, sens horaire.
  void Arc(float cx, float cy, float r0, float r1, float a0, float a1, Rgb c, float alpha = 1) {
    if (a1 <= a0) return;
    Box(cx - r1, cy - r1, cx + r1, cy + r1, [&](int ix, int iy, float fx, float fy) {
      const float d = std::hypot(fx - cx, fy - cy);
      const float radial = Clamp01(std::min(d - r0, r1 - d) + 0.5f);
      if (radial <= 0) return;
      float a = std::atan2(fx - cx, cy - fy);
      if (a < 0) a += 2 * kPi;
      Blend(ix, iy, c, radial * Clamp01(std::min(a - a0, a1 - a) * d + 0.5f) * alpha);
    });
  }
  // Sphère brillante éclairée d'en haut à gauche.
  void Orb(float cx, float cy, float r, Rgb light, Rgb dark) {
    Box(cx - r, cy - r, cx + r, cy + r, [&](int ix, int iy, float fx, float fy) {
      const float cov = Clamp01(r - std::hypot(fx - cx, fy - cy) + 0.5f);
      if (cov <= 0) return;
      const float t = Clamp01(std::hypot(fx - (cx - 0.3f * r), fy - (cy - 0.45f * r)) / (1.45f * r));
      Rgb c = Mix(light, dark, t);
      // reflet en haut
      const float ex = (fx - cx) / (0.72f * r), ey = (fy - (cy - 0.48f * r)) / (0.42f * r);
      const float e = 1 - (ex * ex + ey * ey);
      if (e > 0) c = Mix(c, Hex(0xFFFFFF), 0.55f * Clamp01(e * 1.4f) * Clamp01((cy - fy) / (0.5f * r)));
      Blend(ix, iy, c, cov);
    });
  }
  void Line(float x0, float y0, float x1, float y1, float thick, Rgb c) {
    const float vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy;
    Box(std::min(x0, x1) - thick, std::min(y0, y1) - thick, std::max(x0, x1) + thick, std::max(y0, y1) + thick,
        [&](int ix, int iy, float fx, float fy) {
          const float t = len2 > 0 ? Clamp01(((fx - x0) * vx + (fy - y0) * vy) / len2) : 0;
          Blend(ix, iy, c, Clamp01(thick / 2 - std::hypot(fx - x0 - t * vx, fy - y0 - t * vy) + 0.5f));
        });
  }
};

class Font {
 public:
  bool Load(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    data_.assign(std::istreambuf_iterator<char>(f), {});
    if (data_.size() < 1024) return false;
    const int off = stbtt_GetFontOffsetForIndex(data_.data(), 0);
    ok_ = off >= 0 && stbtt_InitFont(&info_, data_.data(), off);
    return ok_;
  }
  float Width(const std::string& s, float size) {
    float x = 0;
    for (size_t i = 0; i < s.size();) x += Get(Next(s, i), size).advance;
    return x;
  }
  // `y` = ligne de base ; align : 0 gauche, 0.5 centré, 1 droite.
  void Draw(Canvas& cv, const std::string& s, float x, float y, float size, Rgb c, float align = 0, float alpha = 1) {
    if (!ok_) return;
    x -= align * Width(s, size);
    for (size_t i = 0; i < s.size();) {
      const Glyph& g = Get(Next(s, i), size);
      const int gx = int(x + 0.5f) + g.x, gy = int(y + 0.5f) + g.y;
      for (int j = 0; j < g.h; j++)
        for (int k = 0; k < g.w; k++) cv.Blend(gx + k, gy + j, c, g.cov[size_t(j) * g.w + k] / 255.0f * alpha);
      x += g.advance;
    }
  }

 private:
  struct Glyph {
    int w = 0, h = 0, x = 0, y = 0;
    float advance = 0;
    std::vector<uint8_t> cov;
  };
  std::vector<unsigned char> data_;
  stbtt_fontinfo info_{};
  bool ok_ = false;
  std::map<std::pair<int, int>, Glyph> cache_;

  static int Next(const std::string& s, size_t& i) {
    const unsigned char c = s[i++];
    int cp = c, more = 0;
    if (c >= 0xF0) cp = c & 7, more = 3;
    else if (c >= 0xE0) cp = c & 15, more = 2;
    else if (c >= 0xC0) cp = c & 31, more = 1;
    while (more-- > 0 && i < s.size()) cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 63);
    return cp;
  }
  const Glyph& Get(int cp, float size) {
    static const Glyph empty;
    if (!ok_) return empty;
    const auto key = std::make_pair(cp, int(size * 4));
    if (auto it = cache_.find(key); it != cache_.end()) return it->second;
    Glyph g;
    const float scale = stbtt_ScaleForMappingEmToPixels(&info_, size);
    int adv = 0, lsb = 0;
    stbtt_GetCodepointHMetrics(&info_, cp, &adv, &lsb);
    g.advance = adv * scale;
    unsigned char* bmp = stbtt_GetCodepointBitmap(&info_, scale, scale, cp, &g.w, &g.h, &g.x, &g.y);
    if (bmp) {
      g.cov.assign(bmp, bmp + size_t(g.w) * g.h);
      stbtt_FreeBitmap(bmp, nullptr);
    } else {
      g.w = g.h = 0;
    }
    return cache_.emplace(key, std::move(g)).first->second;
  }
};

// La scène, dessinée en unités 1280x720 centrées et mises à l'échelle de la fenêtre.
class Scene {
 public:
  Font font;
  std::string log_path;

  void Draw(Canvas& cv, const Model& m, double now) {
    if (back_.w != cv.w || back_.h != cv.h) Background(cv.w, cv.h);
    std::memcpy(cv.px.data(), back_.px.data(), cv.px.size() * 4);
    s_ = std::min(cv.w / 1280.0f, cv.h / 720.0f);
    ox_ = (cv.w - 1280 * s_) / 2;
    oy_ = (cv.h - 720 * s_) / 2;

    const float t = float(now);
    const float frac = float(m.Fraction(now));
    const bool failed = m.failed();
    const Rgb green = Hex(0x6CB520), bright = Hex(0xA6DC3A), ink = Hex(0x33383B), grey = Hex(0x6E777C);
    const Rgb accent = failed ? Hex(0xC9402F) : green;

    // orbe et anneau à quatre quartiers, remplis avec l'avancement global
    const float cx = X(640), cy = Y(205), pulse = 0.5f + 0.5f * std::sin(t * 2.6f);
    cv.Glow(cx, cy, L(60), L(165 + 14 * pulse), failed ? accent : bright, 0.30f + 0.18f * pulse);
    const float gap = 0.055f;
    for (int q = 0; q < 4; q++) {
      const float a0 = q * kPi / 2 + gap, a1 = (q + 1) * kPi / 2 - gap;
      cv.Arc(cx, cy, L(103), L(119), a0, a1, Hex(0xFFFFFF), 0.95f);
      cv.Arc(cx, cy, L(106), L(116), a0, a1, Hex(0xC3CACD));
      const float fill = failed ? 1.0f : Clamp01(frac * 4 - q);
      cv.Arc(cx, cy, L(106), L(116), a0, a0 + (a1 - a0) * fill, accent);
    }
    // reflet qui tourne
    const float sweep = std::fmod(t * 1.9f, 2 * kPi);
    cv.Arc(cx, cy, L(94), L(97), sweep, std::min(sweep + 1.1f, 2 * kPi), accent, 0.55f);
    cv.Orb(cx, cy, L(82), failed ? Hex(0xF2897A) : Hex(0xC4EE57), failed ? Hex(0x8E1F12) : Hex(0x2F7A10));
    char pct[16];
    std::snprintf(pct, sizeof pct, "%d %%", int(frac * 100));
    Text(cv, failed ? "!" : pct, 640, 222, failed ? 64 : 42, Hex(0x1E4A08), 0.5f, 0.35f);
    Text(cv, failed ? "!" : pct, 640, 220, failed ? 64 : 42, Hex(0xFFFFFF), 0.5f);

    Text(cv, "XenonDash", 640, 392, 46, ink, 0.5f);

    if (failed) {
      Text(cv, "Le lancement a échoué", 640, 450, 30, accent, 0.5f);
      Text(cv, Fit(m.error(), 20, 1100), 640, 492, 20, ink, 0.5f);
      Text(cv, "Détail dans le journal :", 640, 548, 18, grey, 0.5f);
      Text(cv, Fit(log_path, 18, 1180), 640, 574, 18, grey, 0.5f);
      Text(cv, "Appuyez sur A ou Entrée pour fermer", 640, 650, 22, ink, 0.5f, 0.6f + 0.4f * pulse);
      return;
    }

    const Step* cur = m.Current();
    const std::string title = m.done() ? "C'est prêt" : cur ? Title(cur->id) : "Préparation";
    Text(cv, title, 640, 444, 28, ink, 0.5f);
    std::string detail = m.detail();
    if (cur && cur->Shaders() && cur->total > 0)
      detail = std::to_string(cur->done) + " / " + std::to_string(cur->total) + " shaders";
    Text(cv, detail, 640, 476, 19, grey, 0.5f);

    // barre globale
    const float bx = X(340), by = Y(500), bw = L(600), bh = L(16);
    cv.RoundRect(bx - L(2), by - L(2), bw + L(4), bh + L(4), L(10), Hex(0xFFFFFF), Hex(0xFFFFFF));
    cv.RoundRect(bx, by, bw, bh, L(8), Hex(0xB9C0C4), Hex(0xD3D8DA));
    const float fw = std::max(bh, bw * frac);
    cv.RoundRect(bx, by, fw, bh, L(8), bright, Hex(0x4E9612));
    const float shine = std::fmod(t * 0.55f, 1.4f) - 0.2f;
    const float sx = std::max(bx, bx + fw * shine), ex = std::min(bx + fw, bx + fw * shine + L(70));
    if (ex - sx > L(30))  // plus étroit, le reflet passerait pour un curseur
      cv.RoundRect(sx, by + L(2), ex - sx, bh - L(4), L(6), Hex(0xFFFFFF), Hex(0xFFFFFF), 0.35f);

    if (!m.done()) Text(cv, "Temps restant : " + RemainingText(m.Remaining(now)), 640, 552, 21, ink, 0.5f);

    StepList(cv, m, pulse);
    if (m.first_launch())
      Text(cv, "Premier lancement : ces étapes ne seront pas refaites la prochaine fois.", 640, 690, 17, grey, 0.5f);
  }

 private:
  Canvas back_;
  float s_ = 1, ox_ = 0, oy_ = 0;

  float X(float x) const { return ox_ + x * s_; }
  float Y(float y) const { return oy_ + y * s_; }
  float L(float v) const { return v * s_; }
  void Text(Canvas& cv, const std::string& s, float x, float y, float size, Rgb c, float align = 0, float alpha = 1) {
    font.Draw(cv, s, X(x), Y(y), L(size), c, align, alpha);
  }
  // Raccourcit par le début (chemins) ce qui dépasse `max` unités.
  std::string Fit(std::string s, float size, float max) {
    if (font.Width(s, L(size)) <= L(max)) return s;
    while (!s.empty() && font.Width("…" + s, L(size)) > L(max)) {
      s.erase(0, 1);
      while (!s.empty() && (static_cast<unsigned char>(s[0]) & 0xC0) == 0x80) s.erase(0, 1);
    }
    return "…" + s;
  }

  void StepList(Canvas& cv, const Model& m, float pulse) {
    std::vector<float> widths;
    float total = 0;
    for (const Step& st : m.steps()) {
      widths.push_back(font.Width(ShortTitle(st.id), L(17)) + L(48));
      total += widths.back() + L(10);
    }
    float x = X(640) - (total - L(10)) / 2;
    const float y = Y(612), h = L(36);
    for (size_t i = 0; i < m.steps().size(); i++) {
      const Step& st = m.steps()[i];
      const bool running = st.state == State::kRunning;
      cv.RoundRect(x, y, widths[i], h, L(6), Hex(0xFFFFFF), Hex(running ? 0xF4FAEC : 0xE9ECED), running ? 1.0f : 0.75f);
      if (running) cv.RoundRect(x, y + h - L(4), widths[i], L(4), L(2), Hex(0x6CB520), Hex(0x6CB520));
      const float dx = x + L(20), dy = y + h / 2;
      if (st.state == State::kDone) {
        cv.Disc(dx, dy, L(9), Hex(0x6CB520));
        cv.Line(dx - L(4.5f), dy, dx - L(1), dy + L(3.5f), L(2.4f), Hex(0xFFFFFF));
        cv.Line(dx - L(1), dy + L(3.5f), dx + L(5), dy - L(3.5f), L(2.4f), Hex(0xFFFFFF));
      } else if (st.state == State::kFailed) {
        cv.Disc(dx, dy, L(9), Hex(0xD9892B));
      } else if (running) {
        cv.Disc(dx, dy, L(6 + 2 * pulse), Hex(0x6CB520));
      } else {
        cv.Disc(dx, dy, L(6), Hex(0xB9C0C4));
      }
      font.Draw(cv, ShortTitle(st.id), x + L(36), y + L(24), L(17), Hex(st.state == State::kPending ? 0x848D92 : 0x33383B));
      x += widths[i] + L(10);
    }
  }

  // Fond clair à grands arcs, calculé une fois par taille.
  void Background(int w, int h) {
    back_.Resize(w, h);
    for (int y = 0; y < h; y++) {
      const float t = float(y) / h;
      const Rgb c = t < 0.55f ? Mix(Hex(0xFDFDFD), Hex(0xE6E9EA), t / 0.55f) : Mix(Hex(0xE6E9EA), Hex(0xC2C9CC), (t - 0.55f) / 0.45f);
      const uint32_t v = 0xFF000000u | (uint32_t(c.r) << 16) | (uint32_t(c.g) << 8) | uint32_t(c.b);
      std::fill_n(back_.px.begin() + size_t(y) * w, w, v);
    }
    const float s = std::min(w / 1280.0f, h / 720.0f);
    back_.Glow(w * 0.5f, h * 0.28f, 0, 520 * s, Hex(0xFFFFFF), 0.85f);
    for (int i = 0; i < 4; i++) {
      const float r = (330 + i * 120) * s;
      back_.Arc(w * 0.93f, h * 1.12f, r, r + (26 - i * 4) * s, 0, 2 * kPi, Hex(0xFFFFFF), 0.45f - i * 0.07f);
      back_.Arc(w * 0.03f, -h * 0.18f, r * 0.8f, r * 0.8f + 2 * s, 0, 2 * kPi, Hex(0x8DC63F), 0.22f - i * 0.04f);
    }
  }
};

}  // namespace splash
