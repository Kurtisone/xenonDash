// Remplacement du lecteur XMF du Dashboard 13604 (objet de vtable 92083AB8) par un lecteur hote : la page de lecture, ses
// controles, sa barre et ses evenements restent ceux d'origine. L'objet invite est conserve (le lecteur XMF interne, +64,
// n'est jamais ouvert) ; ses methodes sont remplacees ci-dessous. Actif avec DASH_MEDIA_HOST=1.
#include "dash_media_player.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include <runtime/filesystem/devices/host_path_entry.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>

namespace ngpu {
void SetVideoBackdrop(const uint8_t* base, uint32_t dev, const uint32_t* rgba, uint32_t width, uint32_t height);
}

namespace dash::media {
namespace {

// Source de synthese (en attendant FFmpeg) : 30 s, mire defilante, carre qui rebondit, temps en chiffres a sept segments.
class TestPattern final : public Decoder {
 public:
  uint32_t DurationMs() const override { return 30000; }
  uint32_t Width() const override { return 1280; }
  uint32_t Height() const override { return 720; }
  double FrameRate() const override { return 30.0; }
  void Seek(uint32_t) override {}
  bool Frame(uint32_t ms, std::vector<uint32_t>& rgba) override {
    static constexpr uint32_t kBars[8] = {0xFF606060, 0xFF007070, 0xFF707000, 0xFF007000, 0xFF700070, 0xFF000070, 0xFF700000, 0xFF202020};
    rgba.resize(size_t(Width()) * Height());
    const uint32_t shift = ms / 10;
    for (uint32_t x = 0; x < 1280; ++x) rgba[x] = kBars[((x + shift) / 160) & 7];
    for (uint32_t y = 1; y < 720; ++y) std::memcpy(&rgba[size_t(y) * 1280], rgba.data(), 1280 * 4);
    auto fill = [&](int x, int y, int w, int h, uint32_t c) {
      for (int j = std::max(y, 0); j < std::min(y + h, 720); ++j)
        std::fill(rgba.begin() + j * 1280 + std::max(x, 0), rgba.begin() + j * 1280 + std::min(x + w, 1280), c);
    };
    const int t = int(ms / 4 % 2200), bx = t < 1100 ? t : 2200 - t;
    fill(90 + bx, 90, 80, 80, 0xFFFFFFFF);
    // "SS.d" secondes
    static constexpr uint8_t kSegments[10] = {0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F};
    const uint32_t tenths = ms / 100;
    const uint32_t digits[3] = {tenths / 100 % 10, tenths / 10 % 10, tenths % 10};
    fill(380, 220, 520, 220, 0xFF000000);
    for (int i = 0; i < 3; ++i) {
      const int x = 420 + i * 150 + (i == 2 ? 50 : 0), y = 250;
      const uint8_t s = kSegments[digits[i]];
      const int seg[7][4] = {{0, 0, 90, 16},  {74, 0, 16, 88},  {74, 72, 16, 88}, {0, 144, 90, 16},
                             {0, 72, 16, 88}, {0, 0, 16, 88},   {0, 72, 90, 16}};
      for (int k = 0; k < 7; ++k)
        if (s & (1 << k)) fill(x + seg[k][0], y + seg[k][1], seg[k][2], seg[k][3], 0xFFFFFFFF);
    }
    fill(720, 394, 18, 16, 0xFFFFFFFF);
    return true;
  }
};

}  // namespace

std::unique_ptr<Decoder> OpenDecoder(const std::filesystem::path& host_file) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(host_file, ec)) return nullptr;
  return std::make_unique<TestPattern>();  // FFmpeg : ici
}

namespace {

using Clock = std::chrono::steady_clock;

// Etats de l'objet lecteur d'origine (+88), attendus par la page de lecture.
enum : uint32_t { kStopped = 0, kPlaying = 3, kForward = 4, kRewind = 5, kPaused = 6 };

struct Session {
  uint32_t self = 0, device = 0, overlay = 0, events = 0, machine = 0, scratch = 0;
  std::unique_ptr<Decoder> decoder;
  std::mutex mutex;  // les champs ci-dessous
  uint32_t state = kPaused, rate = 1000;
  double position = 0;  // ms
  Clock::time_point stamp = Clock::now();
  bool seeked = false;
  std::condition_variable finished_cv;
  bool finished = false;
  std::atomic<bool> stop{false};
  std::thread::id thread;

  void Advance() {  // mutex tenu
    const auto now = Clock::now();
    const double ms = std::chrono::duration<double, std::milli>(now - stamp).count() * rate / 1000.0;
    stamp = now;
    if (state == kPlaying || state == kForward) position += ms;
    if (state == kRewind) {
      position -= ms;
      if (position <= 0) state = kPlaying, rate = 1000;
    }
    position = std::clamp(position, 0.0, double(decoder->DurationMs()));
  }
};

std::mutex g_mutex;
std::shared_ptr<Session> g_session;  // une lecture a la fois
runtime::system::object_ref<runtime::system::XHostThread> g_thread;

bool Enabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_MEDIA_HOST");
    return e && *e && *e != '0';
  }();
  return on;
}

std::shared_ptr<Session> Find(uint32_t self) {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_session && g_session->self == self ? g_session : nullptr;
}

uint32_t Read32(const uint8_t* base, uint32_t a) {
  uint32_t v;
  std::memcpy(&v, base + a, 4);
  return __builtin_bswap32(v);
}
void Write32(uint8_t* base, uint32_t a, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(base + a, &v, 4);
}
void Write64(uint8_t* base, uint32_t a, uint64_t v) {
  v = __builtin_bswap64(v);
  std::memcpy(base + a, &v, 8);
}

// Appel d'une fonction invitee depuis le fil de lecture.
void CallGuest(uint32_t address, uint32_t r3, uint32_t r4 = 0, uint32_t r5 = 0, uint32_t r6 = 0, uint32_t r7 = 0, double f1 = 0,
               uint32_t r9 = 0) {
  auto* ks = runtime::system::kernel_state();
  auto* ts = runtime::exec::ThreadState::Get();
  PPCFunc* fn = ks->function_dispatcher()->GetFunction(address);
  if (!ts || !fn) return;
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
  ctx.r3.u64 = r3;
  ctx.r4.u64 = r4;
  ctx.r5.u64 = r5;
  ctx.r6.u64 = r6;
  ctx.r7.u64 = r7;
  ctx.r8.u64 = 0;
  ctx.r9.u64 = r9;
  ctx.r10.u64 = 0;
  ctx.f1.f64 = f1;
  fn(ctx, ks->memory()->virtual_membase());
}

// Evenements du lecteur d'origine, recus par la machine de la page (923468D8, sur, d'un autre fil).
enum : uint32_t { kEventRect = 0, kEventState = 1, kEventPosition = 6, kEventEnd = 15, kEvent16 = 16, kEventProgress = 17, kEvent22 = 22 };
constexpr uint32_t kAcquireDevice = 0x921AF0E0u, kReleaseDevice = 0x921AF100u, kClear = 0x92195E98u, kPresent = 0x9218F138u;

void PlaybackLoop(const std::shared_ptr<Session>& s) {
  uint8_t* base = runtime::system::kernel_state()->memory()->virtual_membase();
  const uint32_t black = s->scratch, rect = s->scratch + 16, rate_word = s->scratch + 36, progress = s->scratch + 40;
  auto event = [&](uint32_t id, uint32_t arg, uint32_t ptr) {
    if (!s->stop) CallGuest(s->events, s->machine, id, arg, ptr);
  };
  std::this_thread::sleep_for(std::chrono::milliseconds(100));  // Start rend la main, la page entre dans sa boucle
  event(kEventRect, 0, rect);
  event(kEvent16, 1, 0);
  uint32_t sent_state = kStopped;
  bool ended = false;
  auto next_position = Clock::now();
  std::vector<uint32_t> picture;
  bool first = true;
  while (!s->stop) {
    const auto frame_start = Clock::now();
    uint32_t state, position, rate;
    bool seeked;
    {
      std::lock_guard<std::mutex> lock(s->mutex);
      s->Advance();
      state = s->state;
      rate = s->rate;
      position = uint32_t(s->position);
      seeked = s->seeked;
      s->seeked = false;
    }
    const uint32_t duration = s->decoder->DurationMs();
    if (seeked) s->decoder->Seek(position);
    if (s->decoder->Frame(position, picture) || !picture.empty()) {
      CallGuest(kAcquireDevice, s->device, 0xFFFFFFFFu);
      ngpu::SetVideoBackdrop(base, s->device, picture.data(), s->decoder->Width(), s->decoder->Height());
      CallGuest(kClear, s->device, 0x3F, 0, black, 0, 1.0);  // l'image passe sous ce que le dessin suivant ajoute
      CallGuest(s->overlay, s->machine);                     // controles d'origine
      CallGuest(kPresent, s->device);
      CallGuest(kReleaseDevice, s->device);
    }
    if (state != sent_state) {
      sent_state = state;
      Write32(base, rate_word, rate);
      event(kEventState, state, rate_word);
      if (first) {
        first = false;
        event(kEvent22, 0, 0);
        event(kEventRect, 0, rect);
      }
    }
    if (frame_start >= next_position || seeked) {
      next_position = frame_start + std::chrono::milliseconds(100);
      event(kEventPosition, position, duration);
      Write32(base, progress, duration ? uint32_t(uint64_t(position) * 10000 / duration) : 0);  // barre : position, echelle
      Write32(base, progress + 4, 10000);
      event(kEventProgress, 0, progress);
    }
    if (!ended && position >= duration && (state == kPlaying || state == kForward)) {
      ended = true;
      RTLOG_INFO("[media] fin de lecture");
      event(kEventEnd, 0, 0);
    }
    if (position < duration) ended = false;
    std::this_thread::sleep_until(frame_start + std::chrono::milliseconds(33));
  }
}

void StopSession(uint32_t self, const char* why) {
  std::shared_ptr<Session> s;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_session || g_session->self != self) return;
    s = std::move(g_session);
    g_session.reset();
  }
  s->stop = true;
  RTLOG_INFO("[media] arret ({})", why);
  std::unique_lock<std::mutex> lock(s->mutex);
  if (std::this_thread::get_id() == s->thread) return;  // demande par le dessin des controles : le fil s'arrete seul
  if (!s->finished_cv.wait_for(lock, std::chrono::seconds(2), [&] { return s->finished; }))
    RTLOG_WARN("[media] le fil de lecture ne s'est pas arrete en 2 s");
}

// Start(self, desc) : +4 chemin invite (UTF-8), +32 pointeur de position initiale, +36 son type (8 : entier 100 ns).
uint32_t Start(uint8_t* base, uint32_t self, uint32_t desc) {
  StopSession(self, "nouvelle lecture");
  auto* ks = runtime::system::kernel_state();
  const std::string guest(reinterpret_cast<const char*>(base + Read32(base, desc + 4)));
  auto* entry = ks->file_system()->ResolvePath(guest);
  auto* host = dynamic_cast<runtime::filesystem::HostPathEntry*>(entry);
  auto decoder = host ? OpenDecoder(host->host_path()) : nullptr;
  if (!decoder) {
    RTLOG_WARN("[media] '{}' : {}", guest, entry ? "format non lisible" : "chemin introuvable");
    return 0x80004005u;
  }
  auto s = std::make_shared<Session>();
  s->self = self;
  s->device = Read32(base, self + 68);
  s->overlay = Read32(base, self + 76);
  s->events = Read32(base, self + 80);
  s->machine = Read32(base, self + 84);
  static const uint32_t scratch = ks->memory()->SystemHeapAlloc(64);
  s->scratch = scratch;
  std::memset(base + scratch, 0, 64);
  Write32(base, scratch + 24, decoder->Width());
  Write32(base, scratch + 28, decoder->Height());
  Write32(base, scratch + 32, 1);
  if (const uint32_t at = Read32(base, desc + 32); at && Read32(base, desc + 36) == 8)
    s->position = double((uint64_t(Read32(base, at)) << 32 | Read32(base, at + 4)) / 10000);
  s->decoder = std::move(decoder);
  s->position = std::clamp(s->position, 0.0, double(s->decoder->DurationMs()));
  RTLOG_INFO("[media] '{}' -> {} ({} ms, {}x{}, depart {} ms)", guest, host->host_path().string(), s->decoder->DurationMs(),
             s->decoder->Width(), s->decoder->Height(), uint32_t(s->position));
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_session = s;
  }
  g_thread = runtime::system::object_ref<runtime::system::XHostThread>(new runtime::system::XHostThread(ks, 256 * 1024, 0, [s] {
    {
      std::lock_guard<std::mutex> lock(s->mutex);
      s->thread = std::this_thread::get_id();
    }
    PlaybackLoop(s);
    std::lock_guard<std::mutex> lock(s->mutex);
    s->finished = true;
    s->finished_cv.notify_all();
    return 0;
  }));
  g_thread->set_name("Lecteur multimedia");
  g_thread->Create();
  return 0;
}

// Play / pause / vitesse / position : sous le verrou de la seance.
template <typename F>
uint32_t WithSession(uint32_t self, F f) {
  if (auto s = Find(self)) {
    std::lock_guard<std::mutex> lock(s->mutex);
    s->Advance();
    f(*s);
  }
  return 0;
}

uint32_t SetRate(uint32_t self, uint32_t rate, bool forward) {
  return WithSession(self, [&](Session& s) {
    s.rate = rate ? rate : 1000;
    s.state = !forward ? kRewind : s.rate == 1000 ? kPlaying : kForward;
  });
}

// Structure d'etat (112 octets), relevee sur le lecteur d'origine (924364F8).
uint32_t GetInfo(uint8_t* base, uint32_t self, uint32_t out) {
  std::memset(base + out, 0, 112);
  auto s = Find(self);
  uint32_t state = kStopped, rate = 1000, duration = 0, position = 0, width = 0, height = 0;
  double fps = 0;
  if (s) {
    std::lock_guard<std::mutex> lock(s->mutex);
    s->Advance();
    state = s->state;
    rate = s->rate;
    position = uint32_t(s->position);
    duration = s->decoder->DurationMs();
    width = s->decoder->Width();
    height = s->decoder->Height();
    fps = s->decoder->FrameRate();
  }
  Write32(base, out + 0, 0x00010001);
  Write32(base, out + 4, 6);
  Write32(base, out + 8, state);
  Write32(base, out + 12, 1);
  Write32(base, out + 16, 1);
  Write32(base, out + 24, 1);
  Write32(base, out + 32, duration);
  Write32(base, out + 36, rate);
  Write32(base, out + 44, 10000);
  Write32(base, out + 52, 10000);  // +48..+52 : partie disponible, en dix-milliemes de la duree (tout)
  Write64(base, out + 64, uint64_t(duration) * 10000);
  Write64(base, out + 72, uint64_t(position) * 10000);
  Write32(base, out + 88, width);
  Write32(base, out + 92, height);
  uint64_t bits;
  std::memcpy(&bits, &fps, 8);
  Write64(base, out + 96, bits);
  return 0;
}

}  // namespace
}  // namespace dash::media

// Methodes de la vtable 92083AB8. Sans DASH_MEDIA_HOST : code d'origine.
#define MEDIA_HOOK(address, ...)                                              \
  extern "C" void __imp__sub_##address(PPCContext& __restrict, uint8_t*);     \
  extern "C" void sub_##address(PPCContext& __restrict ctx, uint8_t* base) {  \
    using namespace dash::media;                                              \
    if (!Enabled()) return __imp__sub_##address(ctx, base);                   \
    const uint32_t self = ctx.r3.u32;                                         \
    (void)self;                                                               \
    __VA_ARGS__                                                               \
  }

MEDIA_HOOK(92435818, ctx.r3.u64 = Start(base, self, ctx.r4.u32);)
MEDIA_HOOK(924355B8, ctx.r3.u64 = Start(base, self, ctx.r4.u32);)
MEDIA_HOOK(92434950, StopSession(self, "stop"); ctx.r3.u64 = 0;)
MEDIA_HOOK(924364A8, StopSession(self, "destruction"); __imp__sub_924364A8(ctx, base);)
MEDIA_HOOK(924348D8, uint32_t ms = 0; WithSession(self, [&](Session& s) { ms = uint32_t(s.position); });
           Write64(base, ctx.r4.u32, uint64_t(ms) * 10000); ctx.r3.u64 = 0;)
MEDIA_HOOK(924357B8, ctx.r3.u64 = WithSession(self, [&](Session& s) {
             s.position = std::clamp(double(ctx.r4.u64 / 10000), 0.0, double(s.decoder->DurationMs()));
             s.seeked = true;
           });)
MEDIA_HOOK(92434C30, CallGuest(kAcquireDevice, Read32(base, self + 68), 0xFFFFFFFFu); ctx.r3.u64 = 0;)
MEDIA_HOOK(92434C68, CallGuest(kReleaseDevice, Read32(base, self + 68)); ctx.r3.u64 = 0;)
MEDIA_HOOK(92435A20, ctx.r3.u64 = WithSession(self, [](Session& s) { s.state = kPlaying, s.rate = 1000; });)
MEDIA_HOOK(92435A80, const bool resume = ctx.r4.u32; ctx.r3.u64 = WithSession(self, [&](Session& s) {
             if (resume && s.state == kPaused) s.state = kPlaying, s.rate = 1000;
             else s.state = kPaused;
           });)
MEDIA_HOOK(92435D38, ctx.r3.u64 = SetRate(self, ctx.r4.u32, true);)   // avance rapide (etat 4)
MEDIA_HOOK(92435D50, ctx.r3.u64 = SetRate(self, ctx.r4.u32, false);)  // retour rapide (etat 5)
MEDIA_HOOK(924364F8, ctx.r3.u64 = GetInfo(base, self, ctx.r4.u32);)
MEDIA_HOOK(92435558, ctx.r3.u64 = 0;)
MEDIA_HOOK(92435E48, ctx.r3.u64 = 0;)  // chapitre suivant / precedent / premier : pas de chapitres
MEDIA_HOOK(92435EB0, ctx.r3.u64 = 0;)
MEDIA_HOOK(92435F18, ctx.r3.u64 = 0;)
MEDIA_HOOK(92434CA0, std::memset(base + ctx.r4.u32, 0, 24); ctx.r3.u64 = 0;)  // pistes audio : aucune
MEDIA_HOOK(92434D98, std::memset(base + ctx.r4.u32, 0, 32); ctx.r3.u64 = 0;)  // sous-titres : aucun
