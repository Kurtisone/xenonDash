// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_compose - offline test of the D3D resolves into cube faces, mip levels, array layers and 3D slices (Renderer::ComposeResolved): no game
// data, no translated shader. Clears a surface to a colour per part, resolves it where D3D would, composes the texture a draw would bind and
// reads every texel back.
//   cmake -S ngpu_core -B out/ngpu_compose -DNGPU_BUILD_COMPOSE=ON && cmake --build out/ngpu_compose --target ngpu_compose

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <plume_render_interface.h>

#include "renderer.h"
#include "resolve_target.h"

namespace plume {
std::unique_ptr<RenderInterface> CreateVulkanInterface();
}

namespace {

int errors = 0, checks = 0;
#define CHECK(cond, ...) \
  do { \
    ++checks; \
    if (!(cond) && ++errors <= 40) { \
      std::printf("  "); \
      std::printf(__VA_ARGS__); \
      std::printf("\n"); \
    } \
  } while (0)

constexpr uint32_t kMemory = 0x20000000;
constexpr uint32_t kSurface = 512;  // pitch and height of the EDRAM surface

struct NoShaders : native_gpu::ShaderProvider {
  bool Find(uint64_t, std::vector<uint8_t>&) override { return false; }
};

// Pages written by the "game" since a stamp.
struct Watcher : native_gpu::WriteWatcher {
  std::vector<uint32_t> written = std::vector<uint32_t>(kMemory >> 12);
  uint32_t clock = 1;
  uint32_t Watch(uint32_t, uint32_t) override { return clock; }
  bool Dirty(uint32_t address, uint32_t size, uint32_t stamp) override {
    for (uint32_t page = address >> 12; page <= (address + size - 1) >> 12; ++page)
      if (written[page] > stamp) return true;
    return false;
  }
  void Write(uint32_t address) { written[address >> 12] = ++clock; }
};

struct Device {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(13312);
  void Put(uint32_t offset, uint32_t value) {
    for (int i = 0; i < 4; ++i) bytes[offset + i] = uint8_t(value >> (24 - 8 * i));
  }
  void Reg(uint32_t reg, uint32_t value) { Put(xenos::RegisterOffset(reg), value); }
  void RegF(uint32_t reg, float value) {
    uint32_t bits;
    std::memcpy(&bits, &value, 4);
    Reg(reg, bits);
  }
  xenos::DeviceState state() const { return {bytes.data()}; }
};

enum Kind : uint32_t { k2D = 1, k3D = 2, kCube = 3, kArray = 4 };

struct Shape {
  const char* name;
  Kind kind;
  uint32_t w, h, depth, max_level;
  uint32_t format;  // k_8_8_8_8 6, k_16_16_16_16_FLOAT 32, k_24_8 22
  uint32_t address, mips;
};

xenos::TextureFetch Fetch(const Shape& s) {
  uint32_t d[6] = {};
  d[0] = 2 | (((s.w + 31) & ~31u) / 32) << 22 | 1u << 31;
  d[1] = s.address | s.format | 2 << 6 | (s.kind == kArray ? 1u << 10 : 0);
  d[2] = s.kind == k3D ? (s.w - 1) | (s.h - 1) << 11 | (s.depth - 1) << 22
                       : (s.w - 1) | (s.h - 1) << 13 | (s.kind == kArray ? (s.depth - 1) << 26 : 0);
  d[3] = 0x688 << 1;
  d[4] = s.max_level << 6;
  d[5] = s.mips | uint32_t(s.kind == kArray ? 1 : s.kind) << 9;
  return xenos::DecodeTextureWords(d);
}

struct Color {
  float v[4];
};

struct Test {
  native_gpu::Renderer renderer;
  Watcher watcher;
  std::vector<uint8_t> memory = std::vector<uint8_t>(kMemory);
  NoShaders shaders;

  Device Surface(bool wide) const {  // wide: 16_16_16_16_FLOAT render target
    Device d;
    d.Reg(xenos::reg::RB_SURFACE_INFO, kSurface);
    d.Reg(xenos::reg::RB_COLOR_INFO, (wide ? 5u : 0u) << 16);
    d.Reg(xenos::reg::RB_DEPTH_INFO, 0x400);
    d.Reg(xenos::reg::RB_COLOR_MASK, 0xF);
    d.Reg(xenos::reg::PA_CL_VTE_CNTL, 0x43F);
    const float half = kSurface / 2.0f;
    d.RegF(xenos::reg::PA_CL_VPORT_XSCALE, half);
    d.RegF(xenos::reg::PA_CL_VPORT_XOFFSET, half);
    d.RegF(xenos::reg::PA_CL_VPORT_YSCALE, -half);
    d.RegF(xenos::reg::PA_CL_VPORT_YOFFSET, half);
    d.RegF(xenos::reg::PA_CL_VPORT_ZSCALE, 1.0f);
    return d;
  }

  // What the facade does (front.cpp, k_ResolveInner), from the registers D3D would write.
  void Resolve(const Shape& s, uint32_t level, uint32_t slice, const Color& color, bool wide = false) {
    const xenos::TextureFetch t = Fetch(s);
    const std::vector<xenos::MipLevel> levels = xenos::ResolvableLevels(t);
    if (level >= levels.size()) return;
    const xenos::MipLevel& m = levels[level];
    const bool depth = s.format == 22;
    Device d = Surface(wide);
    native_gpu::ClearCall clear;
    clear.state = d.state();
    clear.flags = depth ? 0x30 : 0xF;
    std::memcpy(clear.color, color.v, sizeof(clear.color));
    clear.depth = color.v[0];
    renderer.Clear(clear);
    d.Reg(0x2318, depth ? 4 : 0);
    d.Reg(0x2319, xenos::PartAddress(t, m, slice));
    d.Reg(0x231A, std::max((m.width + 31) & ~31u, 32u) | std::max((m.height + 31) & ~31u, 32u) << 16);
    d.Reg(0x231B, s.format << 7 | (s.kind == k3D ? 8 | (slice & 7) << 4 : 0));
    native_gpu::ResolveCall call;
    call.state = d.state();
    call.flags = depth ? 4 : 0;
    call.has_rect = true;
    call.rect[2] = int32_t(m.width);
    call.rect[3] = int32_t(m.height);
    call.dest_format = s.format;
    const xenos::ResolveTarget target = xenos::FindResolveTarget(t, d.state().Reg(0x2319), 0, d.state().Reg(0x231B), level, slice);
    CHECK(target.found && target.level == level && target.slice == slice, "%s: level %u slice %u not found", s.name, level, slice);
    if (target.level || t.stacked || t.dimension == 2 || t.dimension == 3) {
      call.dest_width = target.width;
      call.dest_height = target.height;
      if (t.dimension == 2) call.dest_slice = (target.slice & 7) + 1;
      call.dest_group_bytes = target.group_bytes;
    }
    renderer.Resolve(call);
  }

  static float Half(uint16_t h) {
    const int e = (h >> 10) & 31;
    const float m = float(h & 1023);
    const float v = e ? std::ldexp(m + 1024.0f, e - 25) : std::ldexp(m, -24);
    return h & 0x8000 ? -v : v;
  }

  // Every texel of a part has this colour.
  void Expect(const Shape& s, uint32_t level, uint32_t slice, const Color& color, const char* what) {
    std::vector<uint8_t> texels;
    uint32_t w = 0, h = 0;
    plume::RenderFormat format{};
    if (!renderer.ReadComposed(Fetch(s), level, slice, texels, w, h, format)) {
      CHECK(false, "%s, %s: level %u slice %u not readable", s.name, what, level, slice);
      return;
    }
    CHECK(w == std::max(s.w >> level, 1u) && h == std::max(s.h >> level, 1u), "%s, %s: level %u is %ux%u", s.name, what, level, w, h);
    size_t wrong = 0;
    float seen[4] = {};
    for (size_t p = 0; p < size_t(w) * h; ++p) {
      float v[4] = {};
      int count = 4;
      float tolerance = 0.6f / 255.0f;
      if (format == plume::RenderFormat::R8G8B8A8_UNORM) {
        for (int c = 0; c < 4; ++c) v[c] = texels[p * 4 + c] / 255.0f;
      } else if (format == plume::RenderFormat::R16G16B16A16_FLOAT) {
        for (int c = 0; c < 4; ++c) v[c] = Half(uint16_t(texels[p * 8 + 2 * c] | texels[p * 8 + 2 * c + 1] << 8));
        tolerance = 0.002f;
      } else {  // depth, one float
        std::memcpy(v, &texels[p * 4], 4);
        count = 1;
        tolerance = 1e-4f;
      }
      bool same = true;
      for (int c = 0; c < count; ++c) same &= std::fabs(v[c] - color.v[c]) <= tolerance;
      if (!same && !wrong++) std::memcpy(seen, v, sizeof(seen));
    }
    CHECK(!wrong, "%s, %s: level %u slice %u, %zu of %u texels wrong, first %.3f %.3f %.3f %.3f instead of %.3f %.3f %.3f %.3f", s.name, what, level, slice,
          wrong, w * h, seen[0], seen[1], seen[2], seen[3], color.v[0], color.v[1], color.v[2], color.v[3]);
  }

  static Color Part(uint32_t level, uint32_t slice, uint32_t seed = 0) {
    return {{(13 * slice + 20 + seed) / 255.0f, (40 * level + 10) / 255.0f, (200 - 9 * slice - seed) / 255.0f, 1.0f}};
  }

  // All parts, then one of them again: only it changes. Then the game writes over another: it comes from memory.
  void Whole(const Shape& s, uint32_t levels, bool wide = false) {
    const uint32_t slices = xenos::PartSlices(Fetch(s));
    for (int frame = 0; frame < 2; ++frame) {  // twice: a depth image keeps its float copy only once something fetched it
      renderer.BeginFrame();
      for (uint32_t level = 0; level < levels; ++level)
        for (uint32_t slice = 0; slice < slices; ++slice) Resolve(s, level, slice, Part(level, slice), wide);
      const uint32_t composed = renderer.ComposeForTest(Fetch(s));
      if (frame) CHECK(composed == levels, "%s: %u levels composed instead of %u", s.name, composed, levels);
      renderer.EndFrame();
    }
    for (uint32_t level = 0; level < levels; ++level)
      for (uint32_t slice = 0; slice < slices; ++slice) Expect(s, level, slice, Part(level, slice), "all parts");

    const uint32_t level = levels - 1, slice = slices - 1;
    renderer.BeginFrame();
    Resolve(s, level, slice, Part(level, slice, 50), wide);
    renderer.ComposeForTest(Fetch(s));
    renderer.EndFrame();
    Expect(s, level, slice, Part(level, slice, 50), "one part again");
    if (slices > 1) Expect(s, 0, 0, Part(0, 0), "one part again, first part");
  }

  int Run(plume::RenderDevice* device) {
    if (!renderer.Initialize(device, memory.data(), [](uint64_t) -> const uint8_t* { return nullptr; }, &shaders, &watcher)) {
      std::fprintf(stderr, "renderer initialization failed\n");
      return 2;
    }
    Whole({"cube", kCube, 128, 128, 6, 0, 6, 0x01000000, 0}, 1);
    Whole({"cube with mips", kCube, 128, 128, 6, 3, 6, 0x02000000, 0x02800000}, 4);
    Whole({"2D with mips", k2D, 256, 128, 1, 4, 6, 0x03000000, 0x03800000}, 5);
    Whole({"3D", k3D, 64, 64, 12, 0, 6, 0x04000000, 0}, 1);
    Whole({"array", kArray, 64, 128, 5, 0, 6, 0x05000000, 0}, 1);
    Whole({"cube, 16_16_16_16_FLOAT", kCube, 64, 64, 6, 0, 32, 0x06000000, 0}, 1, true);
    Whole({"cube, depth", kCube, 256, 256, 6, 0, 22, 0x07000000, 0}, 1);

    // Faces of two host formats: those of the second kind are converted to the first's.
    const Shape mixed{"cube, two formats", kCube, 64, 64, 6, 0, 32, 0x08000000, 0};
    renderer.BeginFrame();
    for (uint32_t face = 0; face < 6; ++face) Resolve(mixed, 0, face, Part(0, face), !(face & 1));
    renderer.ComposeForTest(Fetch(mixed));
    renderer.EndFrame();
    for (uint32_t face = 0; face < 6; ++face) Expect(mixed, 0, face, Part(0, face), "converted");

    // Slices the game loaded itself come from its memory; so does one it writes over.
    const Shape partial{"3D, some slices", k3D, 64, 64, 16, 0, 6, 0x09000000, 0};
    std::memset(&memory[partial.address], 0x33, 16 * 64 * 64 * 4);
    const Color loaded{{0.2f, 0.2f, 0.2f, 0.2f}};
    renderer.BeginFrame();
    for (uint32_t slice : {1u, 9u}) Resolve(partial, 0, slice, Part(0, slice));
    renderer.ComposeForTest(Fetch(partial));
    renderer.EndFrame();
    for (uint32_t slice = 0; slice < 16; ++slice) Expect(partial, 0, slice, slice % 8 == 1 ? Part(0, slice) : loaded, "from memory");
    watcher.Write(partial.address + 8 * 64 * 64 * 4);
    renderer.BeginFrame();
    renderer.ComposeForTest(Fetch(partial));
    renderer.EndFrame();
    Expect(partial, 0, 1, Part(0, 1), "second group rewritten");
    Expect(partial, 0, 9, loaded, "second group rewritten");

    // Nothing resolved there, or a plain 2D image: no composition.
    renderer.BeginFrame();
    const Shape other{"untouched cube", kCube, 64, 64, 6, 0, 6, 0x0A000000, 0}, plain{"plain 2D", k2D, 64, 64, 1, 0, 6, 0x0B000000, 0};
    CHECK(!renderer.ComposeForTest(Fetch(other)), "untouched cube composed");
    Resolve(plain, 0, 0, Part(0, 0));
    CHECK(!renderer.ComposeForTest(Fetch(plain)), "plain 2D image composed");
    // Levels loaded by the game, base resolved: the chain is not one of resolved images.
    const Shape base{"2D, base only", k2D, 256, 256, 1, 3, 6, 0x0C000000, 0x0C800000};
    Resolve(base, 0, 0, Part(0, 0));
    CHECK(!renderer.ComposeForTest(Fetch(base)), "2D with only its base resolved composed");
    renderer.EndFrame();
    renderer.WaitIdle();
    return 0;
  }
};

}  // namespace

int main() {
  setvbuf(stdout, nullptr, _IONBF, 0);
  auto interface = plume::CreateVulkanInterface();
  auto device = interface ? interface->createDevice() : nullptr;
  if (!device) {
    std::fprintf(stderr, "no Vulkan device\n");
    return 2;
  }
  std::printf("%s\n", device->getDescription().name.c_str());
  auto test = std::make_unique<Test>();
  if (const int failed = test->Run(device.get())) return failed;
  if (std::getenv("COMPOSE_STATS"))
    for (const auto& [what, count] : test->renderer.stats()) std::printf("  %5u %s\n", count, what.c_str());
  std::printf("%d checks, %d error(s)\n", checks, errors);
  return errors != 0;
}
