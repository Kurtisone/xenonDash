// Remplacement du lecteur XMF du Dashboard 13604 (objet de vtable 92083AB8) par un lecteur hote : la page de lecture, ses
// controles, sa barre et ses evenements restent ceux d'origine. L'objet invite est conserve (le lecteur XMF interne, +64,
// n'est jamais ouvert) ; ses methodes sont remplacees ci-dessous. DASH_MEDIA_HOST=0 (ou libxdmedia.so absente) : lecteur
// d'origine.
#include "dash_media_player.h"

#include <SDL3/SDL.h>
#include <dlfcn.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include <runtime/filesystem/devices/host_path_entry.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>

#include "../../media/xdmedia.h"

namespace ngpu {
void SetVideoBackdrop(const uint8_t* base, uint32_t dev, const uint32_t* rgba, uint32_t width, uint32_t height);
}

namespace dash::media {
namespace {

// libxdmedia.so (media/, FFmpeg complet, construite par tools/media_build.py), prise a cote de l'executable.
struct Library {
  decltype(&xdm_open) open = nullptr;
  decltype(&xdm_frame) frame = nullptr;
  decltype(&xdm_seek) seek = nullptr;
  decltype(&xdm_seek_audio) seek_audio = nullptr;
  decltype(&xdm_audio) audio = nullptr;
  decltype(&xdm_close) close = nullptr;

  Library() {
    std::error_code ec;
    const auto path = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path() / "libxdmedia.so";
    void* lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
      RTLOG_WARN("[media] {} : lecteur d'origine conserve", dlerror());
      return;
    }
    auto load = [&](auto& fn, const char* name) {
      fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(dlsym(lib, name));
      return fn != nullptr;
    };
    if (!(load(frame, "xdm_frame") && load(seek, "xdm_seek") && load(seek_audio, "xdm_seek_audio") && load(audio, "xdm_audio") &&
          load(close, "xdm_close") && load(open, "xdm_open")))
      open = nullptr;
  }
};

const Library& Lib() {
  static const Library library;
  return library;
}

}  // namespace

bool Enabled() {
  static const bool on = [] {
    const char* e = std::getenv("DASH_MEDIA_HOST");
    return !(e && *e == '0') && Lib().open;
  }();
  return on;
}

bool HostOnlyVideo(std::string_view path) {
  static constexpr std::string_view kExtensions[] = {"mkv",  "webm", "flv", "ts",  "m2ts", "mts", "mpg",
                                                     "mpeg", "vob",  "m2v", "ogv", "asf",  "f4v"};
  const auto dot = path.rfind('.');
  if (dot == std::string_view::npos) return false;
  const auto ext = path.substr(dot + 1);
  return std::any_of(std::begin(kExtensions), std::end(kExtensions), [&](std::string_view known) {
    return std::equal(ext.begin(), ext.end(), known.begin(), known.end(),
                      [](char a, char b) { return (a >= 'A' && a <= 'Z' ? a + 32 : a) == b; });
  });
}

namespace {

class HostDecoder final : public Decoder {
 public:
  HostDecoder(xdm_file* file, const xdm_info& info) : file_(file), info_(info) {}
  ~HostDecoder() override { Lib().close(file_); }
  uint32_t DurationMs() const override { return info_.duration_ms; }
  uint32_t Width() const override { return info_.width ? info_.width : 1280; }  // son seul : fond noir
  uint32_t Height() const override { return info_.height ? info_.height : 720; }
  double FrameRate() const override { return info_.width ? info_.frame_rate : 30.0; }
  bool HasAudio() const override { return info_.has_audio != 0; }
  bool Frame(uint32_t ms, std::vector<uint32_t>& rgba) override {
    const bool fresh = rgba.size() != size_t(Width()) * Height();
    if (fresh) rgba.assign(size_t(Width()) * Height(), 0xFF000000u);
    const int flags = info_.width ? Lib().frame(file_, ms, rgba.data()) : 0;
    ended_ = flags & XDM_ENDED;
    return fresh || (flags & XDM_PICTURE);
  }
  bool VideoEnded() const override { return ended_ || !info_.width; }
  void Seek(uint32_t ms) override { Lib().seek(file_, ms); }
  void SeekAudio(uint32_t ms) override { Lib().seek_audio(file_, ms); }
  int Audio(float* stereo, int frames, uint32_t* end_ms) override { return Lib().audio(file_, stereo, frames, end_ms); }

 private:
  xdm_file* file_;
  xdm_info info_;
  bool ended_ = false;
};

}  // namespace

std::unique_ptr<Decoder> OpenDecoder(const std::filesystem::path& host_file) {
  std::error_code ec;
  if (!Lib().open || !std::filesystem::is_regular_file(host_file, ec)) return nullptr;
  xdm_info info{};
  xdm_file* file = Lib().open(host_file.c_str(), 1920, 1080, &info);
  return file ? std::make_unique<HostDecoder>(file, info) : nullptr;
}

namespace {

// Sortie son de l'hote : la piste est decodee en avance de 300 ms dans un flux SDL, dont ce qui reste a jouer donne
// l'horloge de la lecture.
class Speaker {
 public:
  explicit Speaker(Decoder& decoder) : decoder_(decoder) {
    if (!decoder.HasAudio()) return;
    const SDL_AudioSpec spec{SDL_AUDIO_F32, 2, XDM_AUDIO_RATE};
    if (SDL_InitSubSystem(SDL_INIT_AUDIO))
      stream_ = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream_) RTLOG_WARN("[media] pas de sortie son : {}", SDL_GetError());
  }
  ~Speaker() {
    if (stream_) SDL_DestroyAudioStream(stream_);
  }
  Speaker(const Speaker&) = delete;

  // `playing` : lecture a vitesse normale ; `jumped` : la position a change sans que le son l'ait suivie. Rend la position
  // entendue, ou -1 quand le son ne mene pas l'horloge.
  double Update(bool playing, bool paused, bool jumped, uint32_t position) {
    if (!stream_) return -1;
    if (jumped || (!playing && !paused)) {  // saut, avance ou retour rapides : muet, puis repris a la position
      SDL_ClearAudioStream(stream_);
      resync_ = true;
    }
    if (!playing) {
      SDL_PauseAudioStreamDevice(stream_);
      return -1;
    }
    if (resync_) {
      decoder_.SeekAudio(position);
      resync_ = ended_ = false;
    }
    constexpr int kChunk = 2048, kFrameBytes = 2 * sizeof(float), kAhead = XDM_AUDIO_RATE * 3 / 10 * kFrameBytes;
    float samples[kChunk * 2];
    while (!ended_ && SDL_GetAudioStreamQueued(stream_) < kAhead) {
      const int got = decoder_.Audio(samples, kChunk, &end_ms_);
      if (got <= 0)
        ended_ = true;
      else
        SDL_PutAudioStreamData(stream_, samples, got * kFrameBytes);
    }
    SDL_ResumeAudioStreamDevice(stream_);
    if (ended_) return -1;
    return std::max(0.0, end_ms_ - SDL_GetAudioStreamQueued(stream_) / kFrameBytes * 1000.0 / XDM_AUDIO_RATE);
  }

 private:
  Decoder& decoder_;
  SDL_AudioStream* stream_ = nullptr;
  uint32_t end_ms_ = 0;
  bool resync_ = true, ended_ = false;
};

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
  std::atomic<bool> stop{false}, notify_end{false};  // notify_end : arret demande par le bouton, la page attend la fin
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
    position = std::clamp(position, 0.0, Limit());
  }
  double Limit() const { return decoder->DurationMs() ? double(decoder->DurationMs()) : 4e9; }  // duree inconnue
};

std::mutex g_mutex;
std::shared_ptr<Session> g_session;  // une lecture a la fois
runtime::system::object_ref<runtime::system::XHostThread> g_thread;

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
  bool first = true, drawn_once = false;
  Speaker speaker(*s->decoder);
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
    if (const double heard = speaker.Update(state == kPlaying, state == kPaused, seeked, position); heard >= 0) {
      std::lock_guard<std::mutex> lock(s->mutex);
      if (s->state == kPlaying && !s->seeked) {
        const double drift = heard - s->position;
        s->position = std::clamp(s->position + (std::abs(drift) > 250 ? drift : drift / 8), 0.0, s->Limit());
        position = uint32_t(s->position);
      }
    }
    drawn_once |= s->decoder->Frame(position, picture);
    if (drawn_once) {  // les controles sont redessines meme quand l'image ne change pas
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
    const bool over = duration ? position >= duration : s->decoder->VideoEnded();
    if (!ended && over && (state == kPlaying || state == kForward)) {
      ended = true;
      RTLOG_INFO("[media] fin de lecture");
      event(kEventEnd, 0, 0);
    }
    if (!over) ended = false;
    std::this_thread::sleep_until(frame_start + std::chrono::milliseconds(33));
  }
  if (s->notify_end) CallGuest(s->events, s->machine, kEventEnd);
}

void StopSession(uint32_t self, const char* why, bool notify = false) {
  std::shared_ptr<Session> s;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!g_session || g_session->self != self) return;
    s = std::move(g_session);
    g_session.reset();
  }
  s->notify_end = notify;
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
  // Rectangle de l'evenement 0 (scratch + 16) : {x0, y0, x1, y1, espace de couleur} du plan ou les controles sont dessines.
  // Taille = ecran invite (1280x720), jamais celle du film (l'image hote est ajustee a part) ; espace 0 = RVB. Le presentateur
  // d'origine annonce 1 (BT.601) : XUI dessine alors en (Cr, Y, Cb) pour la surface YUV du film (panneau violet, signes verts).
  Write32(base, scratch + 24, 1280);
  Write32(base, scratch + 28, 720);
  Write32(base, scratch + 32, 0);
  if (const uint32_t at = Read32(base, desc + 32); at && Read32(base, desc + 36) == 8)
    s->position = double((uint64_t(Read32(base, at)) << 32 | Read32(base, at + 4)) / 10000);
  s->decoder = std::move(decoder);
  s->position = std::clamp(s->position, 0.0, s->Limit());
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

// Bascule de titre : la session vit dans les objets du Dashboard (device, page), le fil de lecture les appellerait encore.
void ReleaseTitle() {
  uint32_t self = 0;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_session) self = g_session->self;
  }
  if (self) StopSession(self, "changement de titre");
}

}  // namespace dash::media

// Fiche d'un fichier (icone et metadonnees) : dash l'ouvre avec son resolveur de sources (sub_922966C0), qui ne connait ni EBML
// ni les autres conteneurs ajoutes : icone « interdit ». Pour eux, son echec devient celui d'un MP4 (C00DF236, codec absent :
// fichier video). Chemin vu a l'ouverture du flux (92430D50), resultat corrige au retour du resolveur (924318B0).
namespace {
thread_local bool t_host_only_entry = false;
}

extern "C" void __imp__sub_92430D50(PPCContext& __restrict, uint8_t*);
extern "C" void sub_92430D50(PPCContext& __restrict ctx, uint8_t* base) {
  if (uint32_t(ctx.lr) == 0x922967D8u)
    t_host_only_entry = dash::media::Enabled() && dash::media::HostOnlyVideo(reinterpret_cast<const char*>(base + ctx.r3.u32));
  __imp__sub_92430D50(ctx, base);
}

extern "C" void __imp__sub_924318B0(PPCContext& __restrict, uint8_t*);
extern "C" void sub_924318B0(PPCContext& __restrict ctx, uint8_t* base) {
  const bool entry = uint32_t(ctx.lr) == 0x922968A8u && t_host_only_entry;
  __imp__sub_924318B0(ctx, base);
  if (entry && ctx.r3.s32 < 0) ctx.r3.u64 = 0xC00DF236u;
}

// Methodes de la vtable 92083AB8.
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
// Bouton stop (9233F188, retour 9233F208) : la page ne revient a la fiche du fichier que sur l'evenement de fin ; B navigue seul.
MEDIA_HOOK(92434950, StopSession(self, "stop", uint32_t(ctx.lr) == 0x9233F208u); ctx.r3.u64 = 0;)
MEDIA_HOOK(924364A8, StopSession(self, "destruction"); __imp__sub_924364A8(ctx, base);)
MEDIA_HOOK(924348D8, uint32_t ms = 0; WithSession(self, [&](Session& s) { ms = uint32_t(s.position); });
           Write64(base, ctx.r4.u32, uint64_t(ms) * 10000); ctx.r3.u64 = 0;)
MEDIA_HOOK(924357B8, ctx.r3.u64 = WithSession(self, [&](Session& s) {
             s.position = std::clamp(double(ctx.r4.u64 / 10000), 0.0, s.Limit());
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
