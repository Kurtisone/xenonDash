// SPDX-License-Identifier: GPL-3.0-or-later
// native_gpu : facade D3D du Dashboard 13604 (XDK 2.0.20158) sur le noyau de rendu commun ngpu_core. Aucun plugin GPU, aucune lecture
// de tampon de commandes : les fonctions D3D de la XDK liees dans dash.xex sont crochetees, le noyau rend l'etat Xenos que le D3D
// invite a deja ecrit dans son peripherique (docs/ngpu_core.md, « Kinect Dashboard 13604 »).
//
// Origine : meme principe que front6770.cpp (Dashboard 6770) et que la facade generique games/_generic/native/front.cpp (reprise de la
// couche D3D native de Skate1Native, Kurtisone/Skate1Recompiled, GPL-3.0, commit 81805f51), avec les differences de la XDK 20158 :
//   - le D3D invite ecrit ses constantes et ses fetch constants DANS le peripherique (disposition canonique, sauf les objets shader
//     et le tampon d'indices decales de 184 octets) : l'ombre est un instantane du peripherique (xenos::Canonicalize), sans crochet
//     Set*ShaderConstantF ni SetTexture ;
//   - le D3D patche lui-meme les vfetch du microcode du vertex shader selon la declaration : la facade lit la partie physique de
//     l'objet APRES l'appel d'origine (comme la facade generique), sans table de declarations ;
//   - les dessins UP passent par BeginVertices (DrawVerticesUP en est une enveloppe) : ouverts au crochet, clos au prochain appel D3D
//     suivi (DrawVerticesUP fond EndVertices dans son corps) ; DrawIndexedVerticesUP est crochete a part.
// Le rendu est synchrone (comme 6770) : chaque appel est execute par le noyau dans le fil appelant, sous un verrou.
//
// Crochets : NGPU_HOOK(<adresse>) de ngpu.h, adresses de profiles/dash13604.h ; l'enveloppeur de d3d_trace.cpp les appelle.

#include <sys/stat.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <pthread.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <array>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <unistd.h>
#include <map>
#include <tuple>
#include <set>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <runtime/system/kernel_state.h>
#include <runtime/ui/flags.h>

#include "device.h"
#include "device_layout.h"
#include "nui_commands.h"
#include "parallel.h"
#include "ngpu.h"
#include "vk_backend.h"
#include "write_watcher.h"
#include NGPU_PROFILE_HEADER

// DASH_NGPU_TRACE_SEQ=1 : trace la sequence de rendu du Dashboard, dans l'ordre. C'est la mesure
// qui manquait : le Dashboard n'atteint jamais son Swap, donc aucune image n'est presentee. Il faut
// savoir jusqu'ou sa boucle d'image va (BeginTiling, Resolve, Draw...).
namespace {
void TraceSeq(const char* what) {
  static const bool on = NGPU_ENV("DASH_NGPU_TRACE_SEQ") != nullptr;
  if (!on) return;
  static std::atomic<long> n{0};
  if (++n <= 40) std::fprintf(stderr, "[seq] %s\n", what);
}
}  // namespace

namespace ngpu {
// Superposition de l'overlay du HUD de XAM (hud_front.cpp, palier N2) : symbole faible, absent des builds sans HUD recompile.
bool HudComposite(const uint32_t* pixels, uint32_t w, uint32_t h, std::vector<uint32_t>& out) __attribute__((weak));

// Lame Guide (bouton Xbox) : composee APRES le HUD, dans le meme tampon R10G10B10A2. Fournie par
// dash_guide_front.cpp quand la lame est active. Renvoie true si l'image a ete modifiee.
bool GuideComposite(uint32_t* pixels, uint32_t w, uint32_t h) __attribute__((weak));
void NullGpuAttach(uint32_t dev);
void NullGpuInsertCallback(uint32_t type, uint32_t fn, uint32_t context, uint32_t dev);
void NullGpuKick(uint32_t dev);
void NullGpuReset();
void ResetTitle();
void NullGpuCompleteNow(uint8_t* base, uint32_t dev);
void NextFrame();
void SetVideoBackdrop(const uint8_t* base, uint32_t dev, const uint32_t* rgba, uint32_t width, uint32_t height);
}  // namespace ngpu

namespace {

using namespace ngpu;
namespace ng = native_gpu;
namespace nui = native_gpu::nui;

// ---- une instance, un verrou ----
struct ShaderObject {
  bool pixel = false;
  uint64_t key = 0;
  uint32_t virtual_size = 0, physical_size = 0, microcode_offset = 0;
  std::vector<std::pair<uint32_t, uint32_t>> vfetch;  // vertex shader : (adresse d'instruction, usage) des elements d'entree
};

struct InlineDraw {
  bool open = false;
  uint32_t vertices = 0, primitive = 0, count = 0, stride = 0, vs = 0, ps = 0;
  std::vector<uint8_t> state;      // ombre au moment de BeginVertices
  std::vector<uint8_t> vs_physical;  // microcode patche pour ce dessin
  float planes[24] = {};
};

struct Front {
  std::mutex mutex;
  bool init_tried = false;
  std::unique_ptr<PhysicalWriteWatcher> watcher;
  std::unique_ptr<ng::Core> core;
  bool in_frame = false;
  uint64_t frames = 0;
  uint32_t device = 0, candidate = 0;
  uint32_t front_buffer = 0;
  std::unordered_map<uint32_t, ShaderObject> objects;               // objet D3D -> infos (cache)
  std::unordered_map<uint64_t, std::vector<uint8_t>> containers;    // cle -> conteneur (virtuel + physique), copie
  std::map<std::string, int> missing;
  InlineDraw inl;
  alignas(16) uint8_t shadow[xenos::kCanonicalStateSize] = {};
  std::vector<uint8_t> scratch, scratch_idx, vs_copy;
  uint32_t inline_vs = 0;               // vertex shader dont D3D a mis le microcode relie dans le tampon de commandes (NGP_LoadShaderInline)
  std::vector<uint8_t> inline_microcode;
  uint64_t draws = 0, clipped = 0, skipped = 0, clears = 0, resolves = 0, tiling = 0;
  struct Pending {   // Resolve de dashnui dont le contenu doit etre ecrit dans la memoire invitee
    uint32_t dest = 0, width = 0, height = 0, pitch = 0, bytes = 0, endian = 0, format = 0;
  };
  std::vector<Pending> pending;
};
// Le Dashboard et dashnui.xex (qui cree son propre peripherique D3D sur la meme bibliotheque) ont chacun leur noyau de rendu, leur
// EDRAM et leurs textures : g_fronts[0..kFronts-1] = les peripheriques, dans l'ordre de reconnaissance. En suivi complet (premier usage),
// dashnui en cree deux (principal + enregistrement de ses tampons de commande, 11081) : avec 2 fronts, celui du Dashboard etait ignore
// et rien n'etait presente (ecran noir, mesure le 2026-12-04). Dashnui s'initialise avant le premier
// dessin du Dashboard : l'ordre ne dit pas lequel est lequel ; une relecture est demandee par l'appelant : lr dans dashnui). `g` est le front du
// peripherique de l'appel en cours (SelectFront, en tete de chaque crochet).
constexpr int kFronts = 4;
Front g_fronts[kFronts + 1];  // [kFronts] : front neutre (device 0, jamais attribue) pour les appels d'un peripherique pas encore reconnu
thread_local Front* t_front = &g_fronts[kFronts];

// DASH_NGPU_DRAWINFO=<image> | <fichier> : etat de chaque dessin (et copie EDRAM) d'une image. Fichier : des qu'il existe, l'image suivante
// est decrite et le fichier efface (le numero d'image n'est pas connu d'avance).
bool DrawInfoFrame(uint64_t frame) {
  static const char* di = NGPU_ENV("DASH_NGPU_DRAWINFO");
  if (!di || !*di) return false;
  if (*di >= '0' && *di <= '9') return frame == uint64_t(std::atoll(di));
  static uint64_t seen = ~0ull, dumped = ~0ull;
  if (seen != frame) {
    seen = frame;
    if (std::remove(di) == 0) dumped = frame + 1;
  }
  return frame == dumped;
}

// Ecriture de la memoire invitee par l'hote (recopie d'export, relecture de copie EDRAM) : signalee aux surveillants de TOUS les
// fronts. Chaque front a le sien ; la trame que dashnui exporte (1D1E0000 + n x 0x30000) est lue comme texture par dash (cadre
// Kinect du menu, autre front) : signalee au seul front de dashnui, elle restait a sa premiere conversion chez dash (cadre noir).
// Les watcher vivent autant que leur titre : ResetTitle (changement de titre) les detruit avec leur front, une fois les fils du titre
// arretes. A n'appeler que d'un fil du titre ; Written n'utilise que des atomiques.
void NotifyHostWrite(uint32_t address, uint32_t size) {
  for (Front& f : g_fronts)
    if (PhysicalWriteWatcher* w = f.watcher.get()) w->Written(address, size);
}
// Adresse physique du microcode (celle d'IM_LOAD) -> objet shader D3D, tous fronts confondus (les objets sont souvent vus d'abord par le
// front neutre, a la creation) : sert au frontal PM4 des tampons de commande de dashnui.
std::mutex g_microcode_mutex;
std::map<uint32_t, uint32_t> g_microcode;
void NoteMicrocode(uint32_t physical, uint32_t microcode_offset, uint32_t object) {
  const uint32_t a = (runtime::system::kernel_memory()->GetPhysicalAddress(physical) & 0x1FFFFFFF) + microcode_offset;
  std::lock_guard<std::mutex> lock(g_microcode_mutex);
  g_microcode[a] = object;
}
#define g (*t_front)

const xenos::DeviceLayout& Layout() {
  static const xenos::DeviceLayout layout = [] {
    xenos::DeviceLayout l;
    l.index_buffer = ngpu_profile::kIndexBuffer;
    l.pixel_shader = ngpu_profile::kPixelShader;
    l.vertex_shader = ngpu_profile::kVertexShader;
    return l;
  }();
  return layout;
}

bool Evlog() {
  static const bool on = NGPU_ENV("DASH_NGPU_EVLOG") != nullptr;
  return on;
}

// Dossier des <cle>.spv : DASH_NGPU_SHADERS, sinon <game_data_root>/shaders/dash (fixé par dash_app_base.cpp ; relatif
// au dossier courant en repli, qui est le dossier de données sous l'AppImage).
std::string ShaderDir() {
  const char* e = std::getenv("DASH_NGPU_SHADERS");
  return e && *e ? e : "shaders/dash";
}
// Shader absent : un dossier absent donne un seul message (lancer la régénération) ; un dossier présent mais incomplet donne
// une ligne par shader.
void ReportMissingShader(uint64_t key, bool pixel, uint32_t object) {
  static bool dir_reported = false;
  const std::string dir = ShaderDir();
  struct stat st;
  if (::stat(dir.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
    if (!dir_reported) {
      dir_reported = true;
      NGPU_ERR("shaders natifs du Dashboard introuvables dans %s : lancer la régénération (XenonDash --regen-shaders)", dir.c_str());
    }
    return;
  }
  NGPU_ERR("SPIR-V introuvable pour le shader %s %016llX (objet %08X) dans %s", pixel ? "PS" : "VS", (unsigned long long)key, object, dir.c_str());
}

std::string MissingDir() {
  const char* e = NGPU_ENV("DASH_NGPU_MISSING");
  return e && *e ? e : "";
}

bool FileExists(const std::string& p) {
  struct stat st;
  return ::stat(p.c_str(), &st) == 0;
}

// Appelee avec g.mutex tenu.
bool EnsureCore() {
  if (g.core) return true;
  if (g.init_tried) return false;
  g.init_tried = true;
  auto* memory = runtime::system::kernel_memory();
  g.watcher = std::make_unique<PhysicalWriteWatcher>(memory);
  auto core = std::make_unique<ng::Core>();
  Front* self = &g;
  ng::Profile profile;  // Dashboard : echelle de scene (resolution choisie) ; aucune liste d'interface (pas d'image elargie)
  std::string error;
  if (!core->Initialize(
          memory->TranslatePhysical(0),
          [self](uint64_t key) -> const uint8_t* {
            auto it = self->containers.find(key);
            return it == self->containers.end() ? nullptr : it->second.data();
          },
          g.watcher.get(), profile, &error)) {
    NGPU_ERR("noyau de rendu : %s", error.c_str());
    return false;
  }
  std::fprintf(stderr, "[ngpu] noyau ngpu_core sur '%s' (profil 13604)\n", core->device_name().c_str());
  // Rampe d'affichage : meme approximation que le Dashboard 6770 (puissance 1,16 ; DASH_NGPU_GAMMA=<p>, 1 = aucune), le D3D regle l'ecran
  // par une rampe PWL ecrite dans le tampon de commandes, non lu ici.
  {
    double power = 1.16;
    if (const char* e = NGPU_ENV("DASH_NGPU_GAMMA")) power = std::atof(e);
    if (power > 0.0 && power != 1.0) {
      uint32_t ramp[256];
      for (int i = 0; i < 256; ++i) {
        const uint32_t v = uint32_t(std::lround(1023.0 * std::pow(i / 255.0, power)));
        ramp[i] = v << 20 | v << 10 | v;
      }
      core->renderer().SetGammaRamp(ramp);
    }
  }
  g.core = std::move(core);
  return true;
}

void BeginFrameIfNeeded() {
  if (!g.in_frame) {
    g.core->renderer().SetRenderScale(runtime::ui::RenderScale());  // surfaces de 1024 a 1280 de large ; frontal PM4 (dashnui) non
    g.core->renderer().BeginFrame();
    g.in_frame = true;
  }
}

// ---- peripherique : capture a l'execution (r3 d'une methode du peripherique, confirmee par deux appels de suite) ----
bool PlausibleDevice(const uint8_t* base, uint32_t device) {
  if (device < 0x10000 || device >= 0xF0000000u || (device & 3)) return false;
  const uint32_t fence = Be32(base + device + ngpu_profile::kFencePtr);
  return fence == 0 || (fence >= 0x10000 && !(fence & 3));
}
std::mutex g_cands_mutex;
uint32_t g_cands[4] = {};
int g_cands_next = 0;

// Choisit le front du peripherique `device` (en tete de chaque crochet, avant de prendre le verrou). Un peripherique inconnu est
// reconnu apres deux sightings de suite (comme avant) et prend le premier front libre : le Dashboard d'abord, dashnui ensuite.
void SelectFront(const uint8_t* base, uint32_t device) {
  static const bool trace_cand = NGPU_ENV("DASH_NGPU_DEVCAND") != nullptr;
  t_front = &g_fronts[kFronts];
  for (Front& f : g_fronts) {
    if (f.device == device && device) {
      t_front = &f;
      return;
    }
  }
  std::lock_guard<std::mutex> lock(g_cands_mutex);
  if (trace_cand) std::fprintf(stderr, "[ngpu] candidat device %08X (plausible=%d)\n", device, PlausibleDevice(base, device) ? 1 : 0);
  if (!PlausibleDevice(base, device)) return;
  for (uint32_t c : g_cands) {
    if (c != device) continue;
    for (Front& f : g_fronts) {
      if (&f == &g_fronts[kFronts] || f.device) continue;
      f.device = device;
      std::fprintf(stderr, "[ngpu] D3DDevice capture a %08X (front %d)\n", device, int(&f - g_fronts));
      t_front = &f;
      return;
    }
    return;  // plus de front libre : peripherique ignore
  }
  g_cands[g_cands_next++ & 3] = device;
}
bool IsDevice(const uint8_t*, uint32_t device) { return g.device == device; }

// ---- ombre canonique : instantane du peripherique, adresses de textures de la region E corrigees (docs/ngpu_core.md) ----
void Snapshot(const uint8_t* base, uint8_t* out) {
  xenos::Canonicalize(Layout(), base + g.device, out);
  for (uint32_t slot = 0; slot < 32; ++slot) {
    uint8_t* fetch = out + xenos::device::kFetchConstants + 24 * slot;
    uint32_t d[6];
    for (int i = 0; i < 6; ++i) d[i] = Be32(fetch + 4 * i);
    if ((d[0] & 3) != 2) continue;  // pas une texture
    const auto fix = [](uint32_t word) {
      const uint32_t addr = word & 0xFFFFF000;
      return addr >= 0xE0000000u ? (word & 0xFFF) | (addr + 0x1000) : word;
    };
    d[1] = fix(d[1]);
    if (d[5] & 0xFFFFF000) d[5] = fix(d[5]);
    for (int i = 0; i < 6; ++i) PutBe32(fetch + 4 * i, d[i]);
  }
}

// Plans de coupe utilisateur (PA_CL_UCP) : le D3D les garde dans le peripherique a +10272 (6 plans de 4 float), hors des groupes de registres de l'ombre.
constexpr uint32_t kClipPlanes = 10272;
struct ClipPlanes {
  float v[24] = {};
};
ClipPlanes CapturePlanes(const uint8_t* base) {
  ClipPlanes p;
  for (int i = 0; i < 24; ++i) p.v[i] = BeF32(base + g.device + kClipPlanes + 4 * i);
  return p;
}

// ---- shaders ----
// Objet D3D (XDK 20158) : vertex shader = en-tete de 40 octets + 832 octets d'etat de vfetch, la partie virtuelle du conteneur copiee a
// +872, pointeur vers la copie de la partie physique a +32 ; pixel shader = copie virtuelle a +40, pointeur physique a +24.
constexpr uint32_t kVsVirtual = 872, kVsPhysicalPtr = ngpu_profile::kShaderPhysicalPtr, kPsVirtual = 40, kPsPhysicalPtr = 24;

static std::string KeyName(uint64_t key) {
  char name[32];
  std::snprintf(name, sizeof name, "%016llX.spv", (unsigned long long)key);
  return name;
}

// Boucle « jouer -> reconstruire » (DASH_NGPU_MISSING=<dossier>) : le conteneur d'un shader sans SPIR-V est ecrit pour tools/dash_shaders.py.
static void WriteMissingContainer(uint64_t key, bool pixel, const std::vector<uint8_t>& container) {
  const std::string dir = MissingDir();
  if (dir.empty()) return;
  char name[48];
  std::snprintf(name, sizeof name, "/%016llX_%s.bin", (unsigned long long)key, pixel ? "PS" : "VS");
  if (FILE* f = std::fopen((dir + name).c_str(), "wb")) {
    std::fwrite(container.data(), 1, container.size(), f);
    std::fclose(f);
  }
}

// Enregistre l'objet depuis sa propre memoire (aucun crochet de creation necessaire). Renvoie nullptr si ce n'est pas un shader.
const ShaderObject* RegisterObject(const uint8_t* base, uint32_t object, bool pixel) {
  auto it = g.objects.find(object);
  if (it != g.objects.end() && it->second.pixel == pixel) return &it->second;
  if (&g != &g_fronts[kFronts]) {
    std::lock_guard<std::mutex> lock(g_fronts[kFronts].mutex);
    auto nit = g_fronts[kFronts].objects.find(object);
    if (nit != g_fronts[kFronts].objects.end() && nit->second.pixel == pixel) {
      ShaderObject info = nit->second;
      auto cit = g_fronts[kFronts].containers.find(info.key);
      if (cit != g_fronts[kFronts].containers.end()) {
        if (!g.containers.count(info.key)) {
          g.containers.emplace(info.key, cit->second);
          const std::string path = ShaderDir() + (std::string("/") + KeyName(info.key));
          if (EnsureCore()) {
            if (FileExists(path)) g.core->shaders().AddFile(info.key, path);
            else {
              ReportMissingShader(info.key, pixel, object);
              WriteMissingContainer(info.key, pixel, cit->second);
            }
          }
        }
        if (const uint32_t phys = Be32(base + object + (pixel ? kPsPhysicalPtr : kVsPhysicalPtr))) NoteMicrocode(phys, info.microcode_offset, object);
        return &(g.objects[object] = std::move(info));
      }
    }
  }
  const uint32_t virt = object + (pixel ? kPsVirtual : kVsVirtual);
  const uint32_t physical = Be32(base + object + (pixel ? kPsPhysicalPtr : kVsPhysicalPtr));
  const uint8_t* c = base + virt;
  if ((Be32(c) & 0xFFFFFFEE) != 0x102A1100 || !physical) return nullptr;  // 0x102A1100/01 (dash.xex) et 0x102A1110/11 (dashnui.xex)
  if ((Be32(c) & 1) == uint32_t(pixel)) return nullptr;  // magie 0x102A1101 = vertex, 0x102A1100 = pixel
  ShaderObject info;
  info.pixel = pixel;
  info.virtual_size = Be32(c + 4);
  info.physical_size = Be32(c + 8);
  const uint8_t* shader = c + Be32(c + 0x18);
  info.microcode_offset = Be32(shader);
  const uint32_t size = Be32(shader + 4);
  if (!size || size > 0x40000 || info.virtual_size > 0x10000 || info.physical_size > 0x80000) return nullptr;
  info.key = XXH3_64bits(base + physical + info.microcode_offset, size);
  NoteMicrocode(physical, info.microcode_offset, object);
  // Le front neutre (appels de creation, ou le peripherique n'est pas connu) memorise l'objet tel qu'il etait a la creation, avant que
  // la bibliotheque D3D ne patche le microcode (vfetch) : un front reel le reprend a son premier dessin (la cle doit rester celle de la
  // creation, comme quand il n'y avait qu'un seul peripherique).
  Front& neutral = g_fronts[kFronts];
  const bool is_neutral = &g == &neutral;
  if (!pixel) {
    const uint32_t f18 = Be32(shader + 0x18), count = Be32(shader + 0x1C);
    for (uint32_t i = 0; i < count && i < 16; ++i) {
      const uint32_t v = Be32(shader + 0x24 + 4 * (f18 + i));
      info.vfetch.push_back({v & 0xFFF, (v >> 12) & 0xF});
    }
  }
  static const bool shdebug = NGPU_ENV("DASH_NGPU_SHDEBUG") != nullptr;
  if (shdebug) std::fprintf(stderr, "[shdebug] front %d objet %08X %s cle %016llX connue=%d\n", int(&g - g_fronts), object, pixel ? "PS" : "VS", (unsigned long long)info.key, int(g.containers.count(info.key)));
  if (!g.containers.count(info.key)) {
    std::vector<uint8_t> container(info.virtual_size + info.physical_size);
    std::memcpy(container.data(), base + virt, info.virtual_size);
    std::memcpy(container.data() + info.virtual_size, base + physical, info.physical_size);
    char name[48];
    std::snprintf(name, sizeof name, "/%016llX.spv", (unsigned long long)info.key);
    const std::string path = ShaderDir() + name;
    // DASH_NGPU_MISSING_ALL=1 : tous les conteneurs vus, pas seulement les manquants (retraduction complete, ex. XENOS_RECOMP_NGPU).
    static const bool all = [] { const char* e = NGPU_ENV("DASH_NGPU_MISSING_ALL"); return e && e[0] == '1'; }();
    if (all) WriteMissingContainer(info.key, pixel, container);
    if (!is_neutral && EnsureCore()) {
      if (FileExists(path)) {
        g.core->shaders().AddFile(info.key, path);
      } else {
        ReportMissingShader(info.key, pixel, object);
        WriteMissingContainer(info.key, pixel, container);
      }
    }
    g.containers.emplace(info.key, std::move(container));
  }
  return &(g.objects[object] = std::move(info));
}

// ---- elements de sommets : lus dans les vfetch du microcode patche (slot 0, format, decalage, pas) ----
struct Elem {
  uint32_t offset, format;
};
size_t ElementBytes(uint32_t format) {
  switch (format) {
    case 36: case 6: case 25: case 31: return 4;
    case 37: case 26: case 32: return 8;
    case 57: return 12;
    case 38: return 16;
    default: return 4;
  }
}
std::vector<Elem> Elements(const ShaderObject& vs, const uint8_t* physical, uint32_t physical_size) {
  std::vector<Elem> out;
  for (const auto& [address, usage] : vs.vfetch) {
    const uint32_t at = vs.microcode_offset + address * 12;
    if (at + 12 > physical_size) continue;
    const uint32_t w1 = Be32(physical + at + 4), w2 = Be32(physical + at + 8);
    out.push_back({((w2 >> 8) & 0x7FFFFF) * 4, (w1 >> 16) & 0x3F});
  }
  return out;
}

// Developpe rect list (8), fan (5) et quads indexes (13) en liste de triangles : le quatrieme sommet d'un rectangle = b + c - a.
void ExpandPrimitive(uint32_t prim, uint32_t count, const uint8_t* data, uint32_t stride, const uint8_t* indices, bool indices32,
                     const std::vector<Elem>& elems, std::vector<uint8_t>& out, uint32_t& out_count) {
  auto index = [&](uint32_t i) -> uint32_t {
    if (!indices) return i;
    return indices32 ? Be32(indices + 4 * size_t(i)) : Be16(indices + 2 * size_t(i));
  };
  auto vertex = [&](uint32_t i) { return data + size_t(index(i)) * stride; };
  out.clear();
  out_count = 0;
  auto emit = [&](const uint8_t* v) {
    out.insert(out.end(), v, v + stride);
    ++out_count;
  };
  std::vector<uint8_t> fourth(stride);
  auto combine = [&](const uint8_t* a, const uint8_t* b, const uint8_t* c) {
    std::memcpy(fourth.data(), c, stride);
    for (const Elem& e : elems) {
      if (e.offset + ElementBytes(e.format) > stride) continue;
      uint8_t* d = fourth.data() + e.offset;
      switch (e.format) {
        case 36: case 37: case 57: case 38: {
          const uint32_t n = e.format == 36 ? 1 : e.format == 37 ? 2 : e.format == 57 ? 3 : 4;
          for (uint32_t k = 0; k < n; ++k) {
            const float r = BeF32(b + e.offset + 4 * k) + BeF32(c + e.offset + 4 * k) - BeF32(a + e.offset + 4 * k);
            uint32_t bits;
            std::memcpy(&bits, &r, 4);
            PutBe32(d + 4 * k, bits);
          }
          break;
        }
        case 6:
          for (int k = 0; k < 4; ++k) d[k] = uint8_t(std::clamp(int(b[e.offset + k]) + c[e.offset + k] - a[e.offset + k], 0, 255));
          break;
        case 25: case 26: {
          const uint32_t n = e.format == 25 ? 2 : 4;
          for (uint32_t k = 0; k < n; ++k) {
            const int v = int(int16_t(Be16(b + e.offset + 2 * k))) + int16_t(Be16(c + e.offset + 2 * k)) - int16_t(Be16(a + e.offset + 2 * k));
            const uint16_t u = uint16_t(int16_t(std::clamp(v, -32768, 32767)));
            d[2 * k] = u >> 8;
            d[2 * k + 1] = u & 0xFF;
          }
          break;
        }
        default:
          std::memcpy(d, a + e.offset, ElementBytes(e.format));
          break;
      }
    }
    return fourth.data();
  };
  if (prim == 8) {
    for (uint32_t i = 0; i + 2 < count; i += 3) {
      const uint8_t *a = vertex(i), *b = vertex(i + 1), *c = vertex(i + 2);
      std::vector<uint8_t> dd(combine(a, b, c), combine(a, b, c) + stride);
      emit(a); emit(b); emit(c); emit(c); emit(b); emit(dd.data());
    }
  } else if (prim == 5) {
    for (uint32_t i = 1; i + 1 < count; ++i) {
      emit(vertex(0)); emit(vertex(i)); emit(vertex(i + 1));
    }
  } else if (prim == 13) {
    for (uint32_t i = 0; i + 3 < count; i += 4) {
      emit(vertex(i)); emit(vertex(i + 1)); emit(vertex(i + 2)); emit(vertex(i)); emit(vertex(i + 2)); emit(vertex(i + 3));
    }
  }
}

// ---- dessin ----
struct DrawSource {
  uint32_t primitive = 0, count = 0, stride = 0;
  const uint8_t* vertices = nullptr;   // sommets en ligne (UP / BeginVertices) ou nullptr (flux du peripherique)
  uint32_t vertex_bytes = 0;
  const uint8_t* indices = nullptr;    // indices en ligne, grand-boutistes
  bool indices32 = false;
  uint32_t start = 0, base_vertex = 0, indices_address = 0, indices_size = 0;  // dessins par flux
  uint32_t color_targets = 1;  // MRT (frontal PM4 de dashnui)
  bool pm4 = false;  // dessin du frontal PM4 : PA_CL_VTE_CNTL respecte
};

// Appelee avec g.mutex tenu. `state` : ombre figee ; `vs_physical` : microcode patche pour ce dessin.
void ExecuteDraw(const uint8_t* base, uint32_t vs_obj, uint32_t ps_obj, const uint8_t* state, const uint8_t* vs_physical, uint32_t vs_physical_size,
                 const DrawSource& src, const float* planes) {
  ++g.draws;
  auto skip = [&](const char* why) {
    ++g.skipped;
    if (g.skipped < 20 || g.skipped % 1000 == 0) NGPU_ERR("dessin %llu ignore : %s (vs %08X ps %08X, %llu ignores)", (unsigned long long)g.draws, why, vs_obj, ps_obj, (unsigned long long)g.skipped);
  };
  if (NGPU_ENV("DASH_NGPU_NODRAW") || !EnsureCore()) return;
  if (!vs_obj) return skip("aucun vertex shader lie");
  // Sans pixel shader (SetPixelShader(NULL)), le Xenos ne produit aucune couleur : passe de profondeur / stencil seule. Mesure du
  // 2026-11-27 (My Xbox, avatar du profil connecte) : 6 dessins par image (vs 410C3FD0 / 410C44E0 du Dashboard), RB_COLOR_MASK = 0,
  // profondeur en ecriture : la passe Z de l'avatar, suivie de sa passe couleur avec shader. Rendue par un pipeline sans etage
  // fragment (ps_key 0). Un dessin sans PS qui ecrirait de la couleur n'a pas de sens : ignore, journalise une fois.
  const bool depth_only = !ps_obj;
  // Dessin sans PS dont RB_COLOR_MASK demande de la couleur (suivi du squelette de dashnui, vs 4114C150 : mesure du 2026-11-28) : sans
  // pixel shader le Xenos n'ecrit aucune couleur (comme Xenia : masque couleur force a 0) ; le dessin est rendu en profondeur / stencil
  // seuls, sur une copie de l'ombre dont le masque couleur est nul.
  std::vector<uint8_t> masked_state;
  if (depth_only && (xenos::DeviceState{state}.Reg(xenos::reg::RB_COLOR_MASK) & 0xF) != 0) {
    masked_state.assign(state, state + xenos::kCanonicalStateSize);
    uint8_t* r = masked_state.data() + xenos::RegisterOffset(xenos::reg::RB_COLOR_MASK);
    PutBe32(r, Be32(r) & ~0xFu);
    state = masked_state.data();
    static bool noted = false;
    if (!noted) {
      noted = true;
      std::fprintf(stderr, "[ngpu] dessin sans pixel shader avec masque couleur non nul (vs %08X) : rendu en profondeur seule\n", vs_obj);
    }
  }
  const ShaderObject* vs = RegisterObject(base, vs_obj, false);
  const ShaderObject* ps = depth_only ? nullptr : RegisterObject(base, ps_obj, true);
  if (!vs || (!ps && !depth_only)) return skip("objet shader illisible");
  BeginFrameIfNeeded();
  ng::DrawCall call;
  call.state.data = state;
  {  // plans de coupe utilisateur (PA_CL_CLIP_CNTL 0x2204, bits 0-5) : alignes sur les axes -> rectangle de coupe ; obliques -> distances de
     // coupe ecrites par le vertex shader (DrawCall::clip_mask)
    const xenos::DeviceState st{state};
    const uint32_t clip = st.Reg(0x2204);
    const uint32_t enabled = (clip & (1u << 16)) ? 0 : clip & 0x3F;
    if (enabled && planes) {
      float lo[2] = {-1e30f, -1e30f}, hi[2] = {1e30f, 1e30f};  // bornes en NDC (x, y)
      bool empty = false;
      for (int i = 0; i < 6; ++i) {
        if (!(enabled >> i & 1)) continue;
        const float a = planes[4 * i], b = planes[4 * i + 1], c = planes[4 * i + 2], d = planes[4 * i + 3];
        if (c != 0.0f || (a != 0.0f && b != 0.0f)) {
          call.clip_mask |= 1u << i;
          std::memcpy(call.clip_planes[i], planes + 4 * i, sizeof call.clip_planes[i]);
          continue;
        }
        if (a == 0.0f && b == 0.0f) { if (d < 0.0f) empty = true; continue; }   // plan constant : tout ou rien
        const int axis = a != 0.0f ? 0 : 1;
        const float k = axis ? b : a, bound = -d / k;                          // k * v + d >= 0
        if (k > 0.0f) lo[axis] = std::max(lo[axis], bound); else hi[axis] = std::min(hi[axis], bound);
      }
      if (call.clip_mask) {
        static int detailed = 0;
        if (NGPU_ENV("DASH_NGPU_DIAG") && detailed++ < 12) {  // mesure : quels plans, quel dessin
          std::fprintf(stderr, "[ngpu] plan oblique : dessin %llu vs %08X ps %08X masque %02X cntl %08X", (unsigned long long)g.draws, vs_obj, ps_obj, enabled, clip);
          for (int i = 0; i < 6; ++i)
            if (enabled >> i & 1) std::fprintf(stderr, " | p%d (%g %g %g %g)", i, planes[4 * i], planes[4 * i + 1], planes[4 * i + 2], planes[4 * i + 3]);
          std::fprintf(stderr, "\n");
        }
      }
      if (lo[0] > hi[0] || lo[1] > hi[1]) empty = true;
      if (empty) { ++g.clipped; return; }
      if (lo[0] > -1e29f || hi[0] < 1e29f || lo[1] > -1e29f || hi[1] < 1e29f) {
        const float xs = st.RegF(0x210F), xo = st.RegF(0x2110), ys = st.RegF(0x2111), yo = st.RegF(0x2112);
        float px0 = lo[0] > -1e29f ? xo + xs * lo[0] : -1e30f, px1 = hi[0] < 1e29f ? xo + xs * hi[0] : 1e30f;
        float py0 = lo[1] > -1e29f ? yo + ys * lo[1] : -1e30f, py1 = hi[1] < 1e29f ? yo + ys * hi[1] : 1e30f;
        if (ys < 0) {  // y inverse : NDC y bas -> pixel y haut
          py0 = hi[1] < 1e29f ? yo + ys * hi[1] : -1e30f;
          py1 = lo[1] > -1e29f ? yo + ys * lo[1] : 1e30f;
        }
        call.has_scissor = true;
        call.scissor[0] = int32_t(std::floor(std::max(px0, -1e6f)));
        call.scissor[1] = int32_t(std::floor(std::max(py0, -1e6f)));
        call.scissor[2] = int32_t(std::ceil(std::min(px1, 1e6f)));
        call.scissor[3] = int32_t(std::ceil(std::min(py1, 1e6f)));
        if (call.scissor[2] <= call.scissor[0] || call.scissor[3] <= call.scissor[1]) { ++g.clipped; return; }
      }
    }
  }
  call.vs_key = vs->key;
  call.ps_key = ps ? ps->key : 0;  // 0 : passe de profondeur / stencil seule
  call.color_targets = src.color_targets;
  call.honor_vte = src.pm4;
  call.window_coords_vte = ngpu_profile::kWindowCoordsVte;
  // Dessin en coordonnees de fenetre qu'un profil n'honore pas : sommets en pixels pris pour des NDC (rien de juste a l'ecran). Signale une
  // fois par VS (8 au plus) : kWindowCoordsVte est alors a passer a vrai.
  if (!ngpu_profile::kWindowCoordsVte && !src.pm4 && (xenos::DeviceState{state}.Reg(0x2206) & 0xF) == 0) {
    static std::set<uint64_t> seen;
    if (seen.size() < 8 && seen.insert(vs->key).second)
      std::fprintf(stderr, "[ngpu] sommets en coordonnees de fenetre ignores par ce profil (vs %016llX ps %016llX)\n", (unsigned long long)vs->key,
                   (unsigned long long)call.ps_key);
  }
  call.vs_physical = vs_physical;
  call.vs_physical_size = vs_physical_size;
  uint32_t prim = src.primitive;
  if (src.vertices) {
    uint32_t max_index = src.count;
    if (src.indices) {
      max_index = 0;
      for (uint32_t i = 0; i < src.count; ++i) {
        const uint32_t v = src.indices32 ? Be32(src.indices + 4 * size_t(i)) : Be16(src.indices + 2 * size_t(i));
        max_index = std::max(max_index, v + 1);
      }
    }
    if (prim == 5 || prim == 8 || (prim == 13 && src.indices)) {
      uint32_t out_count = 0;
      ExpandPrimitive(prim, src.count, src.vertices, src.stride, src.indices, src.indices32, Elements(*vs, vs_physical, vs_physical_size), g.scratch, out_count);
      if (!out_count) return;
      call.primitive = 4;
      call.count = out_count;
      call.inline_vertices = g.scratch.data();
      call.inline_size = uint32_t(g.scratch.size());
    } else {
      call.primitive = prim;
      call.count = src.count;
      call.inline_vertices = src.vertices;
      call.inline_size = max_index * src.stride;
      if (src.indices) {
        call.inline_indices = src.indices;
        call.indices_size = src.count * (src.indices32 ? 4 : 2);
        call.indices_32bit = src.indices32;
      }
    }
  } else {
    call.primitive = prim;
    call.count = src.count;
    call.start = src.start;
    call.base_vertex = src.base_vertex;
    call.indices_address = src.indices_address;
    call.indices_size = src.indices_size;
    call.indices_32bit = src.indices32;
  }
  {  // DASH_NGPU_DRAWRANGE="a:b" : ne dessine que les dessins a..b de chaque image (bissection) ; DASH_NGPU_DRAWINFO=<image> : etat de chaque dessin
    static uint64_t frame = ~0ull, k = 0;
    if (frame != g.frames) { frame = g.frames; k = 0; }
    ++k;
    static const char* range = NGPU_ENV("DASH_NGPU_DRAWRANGE");
    if (range) {
      unsigned a = 0, b = ~0u;
      std::sscanf(range, "%u:%u", &a, &b);
      if (k < a || k > b) return;
    }
    if (const char* rv = NGPU_ENV("DASH_NGPU_REGVARY"); rv && g.frames == uint64_t(std::atoll(rv))) {  // registres qui varient d'un dessin a l'autre
      static uint8_t last[xenos::kCanonicalStateSize];
      static bool have = false;
      static std::map<uint32_t, int> changed;
      if (have)
        for (uint32_t o = 10368; o < 10960; o += 4)
          if (std::memcmp(last + o, state + o, 4) && changed[o]++ == 0)
            std::fprintf(stderr, "[regvary] dessin %llu : +%u %08X -> %08X\n", (unsigned long long)k, o, Be32(last + o), Be32(state + o));
      std::memcpy(last, state, xenos::kCanonicalStateSize);
      have = true;
    }
    static const char* skip_range = NGPU_ENV("DASH_NGPU_DRAWSKIP");
    if (skip_range) {  // "a:b" : saute les dessins a..b de chaque image
      unsigned a = 0, b = 0;
      std::sscanf(skip_range, "%u:%u", &a, &b);
      if (k >= a && k <= b) return;
    }
    if (const char* rd = NGPU_ENV("DASH_NGPU_REGDUMP"); rd && g.frames == uint64_t(std::atoll(rd)) && (k == 46 || k == 48)) {  // image fixe, dessins 46 et 48
      for (uint32_t o = 10368; o < 10960; o += 4) std::fprintf(stderr, "[regdump %llu] +%u %08X %g\n", (unsigned long long)k, o, Be32(state + o), BeF32(state + o));
    }
    if (DrawInfoFrame(g.frames)) {
      const xenos::DeviceState st{state};
      std::fprintf(stderr, "[di %llu] surface=%08X color0=%08X vte=%08X mask=%08X alphactl=%08X blendRGBA=%g,%g,%g,%g ps_bool=%08X\n", (unsigned long long)k,
                   st.Reg(0x2000), st.Reg(0x2001), st.Reg(0x2206), st.Reg(0x2104), st.Reg(0x2202), st.RegF(0x2105), st.RegF(0x2106), st.RegF(0x2107), st.RegF(0x2108), st.Reg(0x4908));
      std::fprintf(stderr, "[di %llu] prim=%u n=%u stride=%u vs=%016llX ps=%016llX blend=%08X cc=%08X dc=%08X mode=%08X vp=%g,%g,%g,%g r200E=%08X r200F=%08X r2011=%08X r2012=%08X r2080=%08X\n",
                   (unsigned long long)k, prim, src.count, src.stride, (unsigned long long)vs->key, (unsigned long long)(ps ? ps->key : 0), st.Reg(0x2201), st.Reg(0x2202), st.Reg(0x2200),
                   st.Reg(0x2205), st.RegF(0x210F), st.RegF(0x2110), st.RegF(0x2111), st.RegF(0x2112), st.Reg(0x200E), st.Reg(0x200F), st.Reg(0x2011), st.Reg(0x2012), st.Reg(0x2080));
      std::fprintf(stderr, "     vsc0:");
      for (int c = 0; c < 8; ++c) std::fprintf(stderr, " %g", BeF32(state + xenos::device::kVertexConstants + 4 * c));
      std::fprintf(stderr, " | psc0:");
      for (int c = 0; c < 8; ++c) std::fprintf(stderr, " %g", BeF32(state + xenos::device::kPixelConstants + 4 * c));
      std::fprintf(stderr, " | planes(ena %X):", st.Reg(0x2204) & 0x3F);
      for (int c = 0; c < 16; ++c) std::fprintf(stderr, " %g", planes[c]);
      std::fprintf(stderr, " | v0:");
      for (int c = 0; c < 4 && src.vertices; ++c) std::fprintf(stderr, " %g", BeF32(src.vertices + 4 * c));
      std::fputc('\n', stderr);
      if (prim == 1) {  // listes de points : sprites (taille, param_gen) et texture 0
        const xenos::TextureFetch t = xenos::DecodeTextureFetch(st, 0);
        std::fprintf(stderr, "     points: SQ_PROGRAM_CNTL=%08X SQ_CONTEXT_MISC=%08X SQ_INTERPOLATOR_CNTL=%08X PA_SU_POINT_SIZE=%08X MINMAX=%08X"
                     " PA_SU_SC_MODE_CNTL=%08X | tex0 valid=%d fmt=%u %ux%u addr=%08X\n", st.Reg(0x2180), st.Reg(0x2181), st.Reg(0x2182), st.Reg(0x2280),
                     st.Reg(0x2281), st.Reg(0x2205), t.valid, t.format, t.width, t.height, t.address);
        std::fprintf(stderr, "     points: vsc0 hex %08X %08X %08X %08X | COHER_DEST_BASE_0..7", Be32(state + xenos::device::kVertexConstants),
                     Be32(state + xenos::device::kVertexConstants + 4), Be32(state + xenos::device::kVertexConstants + 8),
                     Be32(state + xenos::device::kVertexConstants + 12));
        for (uint32_t r = 0x2006; r <= 0x200D; ++r) std::fprintf(stderr, " %08X", st.Reg(r));
        std::fputc('\n', stderr);
      }
      for (uint32_t slot = 0; slot < 32; ++slot) {  // textures liees (consommateurs des exports, VTF)
        const xenos::TextureFetch t = xenos::DecodeTextureFetch(st, slot);
        if (t.valid)
          std::fprintf(stderr, "     tex%u fmt=%u %ux%u pitch=%u tiled=%d addr=%08X entier=%d signe=%d exp=%d\n", slot, t.format, t.width, t.height, t.pitch, t.tiled,
                       t.address, t.is_integer, t.is_signed, t.exp_adjust);
      }
    }
  }
  if (Evlog() && g.draws <= 40) {
    std::fprintf(stderr, "[ev] draw %llu prim=%u count=%u stride=%u vs=%016llX ps=%016llX inline=%d indexed=%d\n", (unsigned long long)g.draws, prim, src.count,
                 src.stride, (unsigned long long)vs->key, (unsigned long long)(ps ? ps->key : 0), src.vertices != nullptr, src.indices != nullptr || src.indices_address != 0);
  }
  // Export memoire (memexport) d'un dessin D3D : fenetres des COHER_DEST_BASE_n ouvertes avant le dessin, puis GPU attendu et
  // plage ecrite recopiee dans la memoire invitee (comme Pm4Reg pour les tampons de commandes de dashnui). Plage = descripteur de flux
  // en constante VS c0 (XenosRecomp : MemExportStreamConstant). Cas mesure : cadre Kinect du menu, 3 passes de 12288 points
  // (vs CE950F3EB8C7788D, k_16 128x96 vers 1DBB6000 / 1DBB0000) lues ensuite comme texture par le quad du cadre ; sans export, cadre noir.
  // DASH_NGPU_D3DEXPORT=0 : desactive (diagnostic).
  uint32_t export_base = 0, export_size = 0;
  {
    static const bool on = [] { const char* e = NGPU_ENV("DASH_NGPU_D3DEXPORT"); return !e || e[0] != '0'; }();
    const xenos::DeviceState st{state};
    bool any = false;
    for (uint32_t r = 0x2006; on && r <= 0x200D; ++r) {
      const uint32_t b = st.Reg(r) & 0x1FFFFFFF;
      if (!b) continue;
      bool fresh = false;
      uint8_t* window = g.core->renderer().ExportWindow(b, fresh);
      if (!window) continue;
      any = true;
      if (fresh) std::memcpy(window, runtime::system::kernel_memory()->TranslatePhysical(b), std::min<uint32_t>(ng::Renderer::kExportWindowSize, 0x20000000u - b));
    }
    const uint8_t* c0 = state + xenos::device::kVertexConstants;
    const uint32_t sx = Be32(c0), sy = Be32(c0 + 4), sz = Be32(c0 + 8), sw = Be32(c0 + 12);
    if (any && sx >> 30 == 1 && sy >> 23 == 0x96 && sz >> 23 == 0x96 && sw >> 23 == 0x96) {
      int log2 = -1;  // shader_common.h, exportPack
      switch ((sz >> 8) & 63) {
        case 2: case 8: case 9: log2 = 0; break;
        case 3: case 4: case 5: case 10: case 15: case 24: case 30: log2 = 1; break;
        case 6: case 14: case 50: case 7: case 54: case 16: case 55: case 17: case 56: case 25: case 31: case 36: log2 = 2; break;
        case 26: case 32: case 37: log2 = 3; break;
        case 38: log2 = 4; break;
      }
      const uint32_t count = sw & 0x7FFFFF, index = sy & 0x7FFFFF;
      if (log2 >= 0 && count > index) {
        export_base = ((sx & 0x3FFFFFFF) << 2) + (index << log2);
        export_size = std::min((count - index) << log2, 16u << 20);
      }
    }
  }
  g.core->renderer().Draw(call);
  if (export_size) {
    ng::Renderer& renderer = g.core->renderer();
    if (renderer.ExportsPending()) {
      renderer.FinishExports();
      static uint64_t flushes = 0;
      if (++flushes == 1) std::fprintf(stderr, "[ngpu] export memoire D3D : %08X + %X (premier, vs %016llX)\n", export_base, export_size, (unsigned long long)vs->key);
      for (uint32_t off = 0; off < export_size; off += 4096) {
        const uint32_t n = std::min(4096u, export_size - off);
        const uint8_t* from = renderer.ExportedBytes(export_base + off, n);
        uint8_t* to = runtime::system::kernel_memory()->TranslatePhysical(export_base + off);
        if (!from || !to) continue;
        std::memcpy(to, from, n);
        NotifyHostWrite(export_base + off, n);
      }
      renderer.GuestMemoryWritten();
      // DASH_NGPU_D3DEXPORTLOG=N : N premiers exports D3D (plage, octets non nuls recopies, adresse du fetch 16 lu par le VS).
      static const long log_n = [] { const char* e = NGPU_ENV("DASH_NGPU_D3DEXPORTLOG"); return e ? std::atol(e) : 0L; }();
      static long logged = 0;
      if (logged < log_n) {
        ++logged;
        uint32_t nonzero = 0;
        const uint8_t* m = runtime::system::kernel_memory()->TranslatePhysical(export_base);
        for (uint32_t i = 0; m && i < export_size; ++i) nonzero += m[i] != 0;
        const uint8_t* f16 = state + xenos::device::kFetchConstants + 16 * 24;
        std::fprintf(stderr, "[ngpu-d3dexport] vs %016llX : %08X + %X, %u octets non nuls ; fetch16 %08X %08X %08X\n", (unsigned long long)vs->key,
                     export_base, export_size, nonzero, Be32(f16), Be32(f16 + 4), Be32(f16 + 8));
      }
    }
  }
}

// Cloture le dessin ouvert par BeginVertices (appelee avec g.mutex tenu).
void CloseInline(const uint8_t* base) {
  if (!g.inl.open) return;
  g.inl.open = false;
  if (!g.inl.vertices || !g.inl.count || !g.inl.stride) return;
  DrawSource src;
  src.primitive = g.inl.primitive;
  src.count = g.inl.count;
  src.stride = g.inl.stride;
  src.vertices = base + g.inl.vertices;
  src.vertex_bytes = g.inl.count * g.inl.stride;
  ExecuteDraw(base, g.inl.vs, g.inl.ps, g.inl.state.data(), g.inl.vs_physical.data(), uint32_t(g.inl.vs_physical.size()), src, g.inl.planes);
}

// Copie de la partie physique de l'objet vertex shader tel que D3D l'a patche.
bool CopyVsPhysical(const uint8_t* base, uint32_t vs_obj, std::vector<uint8_t>& out) {
  if (!vs_obj) return false;
  const ShaderObject* vs = RegisterObject(base, vs_obj, false);
  if (!vs) return false;
  const uint32_t physical = Be32(base + vs_obj + kVsPhysicalPtr);
  out.assign(base + physical, base + physical + vs->physical_size);
  return true;
}
// Microcode que le GPU execute pour un dessin du peripherique : la copie du tampon de commandes si D3D l'y a reliee, sinon celle de l'objet.
bool CopyLoadedVs(const uint8_t* base, uint32_t vs_obj, std::vector<uint8_t>& out) {
  if (!CopyVsPhysical(base, vs_obj, out)) return false;
  if (g.inline_vs != vs_obj || g.inline_microcode.empty()) return true;
  const uint32_t offset = g.objects.at(vs_obj).microcode_offset;
  if (offset + g.inline_microcode.size() <= out.size()) std::copy(g.inline_microcode.begin(), g.inline_microcode.end(), out.begin() + offset);
  return true;
}

}  // namespace

// ----------------------------------------------------------------------------------------------------------
// Cycle de vie du GPU nul : attentes de la XDK D3D
// ----------------------------------------------------------------------------------------------------------
NGPU_HOOK(NGP_WaitFence) {
  ngpu::NullGpuCompleteNow(base, ctx.r3.u32);
  return false;
}
// (dev) : sub_92198978 attend dev+11012 == 0 ; sans file reelle le compteur (incremente par sub_921AE7B8) ne redescend jamais.
// On le remet a zero a l'entree puis on laisse le code d'origine s'executer (la boucle sort aussitot).
NGPU_HOOK(NGP_WaitBatches) {
  const uint32_t dev = ctx.r3.u32;
  if (dev) ngpu::PutBe32(base + dev + ngpu_profile::kBatchCounter, 0);
  return false;
}
// (dev, pos, taille) : GPU draine = pointeur de lecture (mot +60 du bloc de retour) a la position demandee.
NGPU_HOOK(NGP_WaitDrain) {
  const uint32_t dev = ctx.r3.u32;
  ngpu::NullGpuCompleteNow(base, dev);
  const uint32_t idp = ngpu::Be32(base + dev + ngpu_profile::kFencePtr);
  if (idp) ngpu::PutBe32(base + idp + ngpu_profile::kDrainWord, ctx.r4.u32);
  return false;
}
// (dev, a, b) : second mot du bloc de retour (+4), ecrit par le GPU ; condition de sortie ((b - mot) & 3) == 0.
NGPU_HOOK(NGP_WaitSecond) {
  const uint32_t dev = ctx.r3.u32;
  ngpu::NullGpuCompleteNow(base, dev);
  const uint32_t idp = ngpu::Be32(base + dev + ngpu_profile::kFencePtr);
  if (idp) ngpu::PutBe32(base + idp + ngpu_profile::kSecondWord, ctx.r5.u32);
  return false;
}

// ----------------------------------------------------------------------------------------------------------
// Shaders (l'objet est aussi lu paresseusement au premier dessin : ces crochets ne font qu'avancer l'enregistrement)
// ----------------------------------------------------------------------------------------------------------
NGPU_HOOK(NGP_CreateVertexShader) {
  NGPU_ORIG(NGP_CreateVertexShader);
  const uint32_t object = ctx.r3.u32;
  if (object) {
    for (int i = 0; i < kFronts; ++i) {  // l'objet est recree : les entrees des fronts reels sont perimees
      std::lock_guard<std::mutex> lock(g_fronts[i].mutex);
      g_fronts[i].objects.erase(object);
    }
    t_front = &g_fronts[kFronts];
    std::lock_guard<std::mutex> lock(g.mutex);
    g.objects.erase(object);
    RegisterObject(base, object, false);
  }
  return true;
}
NGPU_HOOK(NGP_CreatePixelShader) {
  NGPU_ORIG(NGP_CreatePixelShader);
  const uint32_t object = ctx.r3.u32;
  if (object) {
    for (int i = 0; i < kFronts; ++i) {  // l'objet est recree : les entrees des fronts reels sont perimees
      std::lock_guard<std::mutex> lock(g_fronts[i].mutex);
      g_fronts[i].objects.erase(object);
    }
    t_front = &g_fronts[kFronts];
    std::lock_guard<std::mutex> lock(g.mutex);
    g.objects.erase(object);
    RegisterObject(base, object, true);
  }
  return true;
}

#ifdef NGP_LinkShaders
// Liaison du vertex shader au moment du dessin. D3D ecrit les vfetch (tampon, format, pas) dans la copie de l'objet, SAUF si les sorties du
// VS ne correspondent pas aux entrees du PS (tete de l'avatar de « Kinect ID ») ou si le GPU lit encore cette copie : le microcode relie part
// alors dans le tampon de commandes (IM_LOAD_IMMEDIATE) et l'objet garde des vfetch vides (format 0, pas 0 : rien n'est dessine).
// (dev, etats a envoyer) : un nouveau chargement (memes conditions que le code d'origine) perime la copie precedente.
NGPU_HOOK(NGP_LinkShaders) {
  const uint32_t dev = ctx.r3.u32;
  SelectFront(base, dev);
  const bool no_pixel = !ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  if ((ctx.r4.u64 & ngpu_profile::kLinkDirty) || (no_pixel && (ngpu::Be32(base + dev + ngpu_profile::kEdramMode) & 7) != 5)) {
    std::lock_guard<std::mutex> lock(g.mutex);
    g.inline_vs = 0;
  }
  return false;
}
// (dev, interpolateurs a relier, objet VS, ..., [r10] variante) -> commandes ecrites : 3 mots d'en-tete puis le microcode, dev+48 = dernier mot.
NGPU_HOOK(NGP_LoadShaderInline) {
  const uint32_t dev = ctx.r3.u32, vs = ctx.r5.u32, variant = ctx.r10.u32;
  NGPU_ORIG(NGP_LoadShaderInline);
  SelectFront(base, dev);
  std::lock_guard<std::mutex> lock(g.mutex);
  if (variant || !IsDevice(base, dev) || !RegisterObject(base, vs, false)) return true;
  const uint32_t shader = vs + kVsVirtual + ngpu::Be32(base + vs + kVsVirtual + 0x18), size = ngpu::Be32(base + shader + 4);
  const uint32_t start = ngpu::Be32(base + dev + ngpu_profile::kCommandPtr) + 4 - size;
  if (!size || ((ngpu::Be32(base + start - 12) >> 8) & 0x7F) != 0x2B || ngpu::Be32(base + start - 4) != size / 4) return true;  // plus de place : rien d'ecrit
  g.inline_vs = vs;
  g.inline_microcode.assign(base + start, base + start + size);
  return true;
}
#endif

// ----------------------------------------------------------------------------------------------------------
// Dessins
// ----------------------------------------------------------------------------------------------------------
// (dev, prim, count, stride) -> pointeur ou le jeu ecrit les sommets : le dessin est clos au prochain appel D3D suivi.
NGPU_HOOK(NGP_BeginVertices) {
  SelectFront(base, ctx.r3.u32);
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, count = ctx.r5.u32, stride = ctx.r6.u32;
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    CloseInline(base);
  }
  NGPU_ORIG(NGP_BeginVertices);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !ctx.r3.u32) return true;
  g.inl.open = true;
  g.inl.vertices = ctx.r3.u32;
  g.inl.primitive = prim;
  g.inl.count = count;
  g.inl.stride = stride;
  g.inl.vs = ngpu::Be32(base + dev + ngpu_profile::kVertexShader);
  g.inl.ps = ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  g.inl.state.resize(xenos::kCanonicalStateSize);
  Snapshot(base, g.inl.state.data());
  std::memcpy(g.inl.planes, CapturePlanes(base).v, sizeof g.inl.planes);
  if (!CopyLoadedVs(base, g.inl.vs, g.inl.vs_physical)) g.inl.vs_physical.clear();
  return true;
}
NGPU_HOOK(NGP_EndVertices) {
  SelectFront(base, ctx.r3.u32);
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    CloseInline(base);
  }
  return false;
}
// DrawIndexedVerticesUP(dev, prim, minVertex, nbSommets, nbIndices, indices, format (4 = 32 bits sinon 16), sommets, stride [pile : r1+84]).
NGPU_HOOK(NGP_DrawIndexedVerticesUP) {
  SelectFront(base, ctx.r3.u32);
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, nidx = ctx.r7.u32, pidx = ctx.r8.u32, fmt = ctx.r9.u32, pv = ctx.r10.u32;
  const uint32_t stride = ngpu::Be32(base + ctx.r1.u32 + 84);
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    CloseInline(base);
  }
  NGPU_ORIG(NGP_DrawIndexedVerticesUP);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || (!g.core && !EnsureCore())) return true;
  if (!nidx || !stride || stride > 1020) return true;
  const uint32_t vs = ngpu::Be32(base + dev + ngpu_profile::kVertexShader), ps = ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  if (!CopyLoadedVs(base, vs, g.vs_copy)) return true;
  Snapshot(base, g.shadow);
  DrawSource src;
  src.primitive = prim;
  src.count = nidx;
  src.stride = stride;
  src.vertices = base + pv;
  src.indices = base + pidx;
  src.indices32 = fmt & 4;
  ExecuteDraw(base, vs, ps, g.shadow, g.vs_copy.data(), uint32_t(g.vs_copy.size()), src, CapturePlanes(base).v);
  return true;
}
// DrawVertices(dev, prim, premier sommet, nombre) et DrawIndexedVertices(dev, prim, sommet de base, premier indice, nombre) : flux du peripherique.
static void StreamDraw(uint8_t* base, bool indexed, uint32_t dev, uint32_t prim, uint32_t a, uint32_t b, uint32_t n) {
  SelectFront(base, dev);
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return;
  CloseInline(base);
  const uint32_t vs = ngpu::Be32(base + dev + ngpu_profile::kVertexShader), ps = ngpu::Be32(base + dev + ngpu_profile::kPixelShader);
  if (!CopyLoadedVs(base, vs, g.vs_copy)) return;
  Snapshot(base, g.shadow);
  DrawSource src;
  src.primitive = prim;
  src.count = n;
  if (indexed) {
    const uint32_t ib = ngpu::Be32(base + dev + ngpu_profile::kIndexBuffer);
    if (!ib) return;
    src.base_vertex = a;
    src.start = b;
    src.indices32 = ngpu::Be32(base + ib) >> 31;
    src.indices_address = runtime::system::kernel_memory()->GetPhysicalAddress(ngpu::Be32(base + ib + 24));
    src.indices_size = ngpu::Be32(base + ib + 28);
  } else {
    src.start = a;
  }
  ExecuteDraw(base, vs, ps, g.shadow, g.vs_copy.data(), uint32_t(g.vs_copy.size()), src, CapturePlanes(base).v);
}
NGPU_HOOK(NGP_DrawVertices) {
  TraceSeq("DrawVertices");
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, a = ctx.r5.u32, n = ctx.r6.u32;
  NGPU_ORIG(NGP_DrawVertices);
  StreamDraw(base, false, dev, prim, a, 0, n);
  return true;
}
NGPU_HOOK(NGP_DrawIndexedVertices) {
  const uint32_t dev = ctx.r3.u32, prim = ctx.r4.u32, a = ctx.r5.u32, b = ctx.r6.u32, n = ctx.r7.u32;
  NGPU_ORIG(NGP_DrawIndexedVertices);
  StreamDraw(base, true, dev, prim, a, b, n);
  return true;
}

// ----------------------------------------------------------------------------------------------------------
// Clear, Resolve, Swap
// ----------------------------------------------------------------------------------------------------------
// Effacement emis par BeginTiling en cours (fil courant) : union des tuiles (voir NGP_BeginTiling).
static thread_local struct {
  bool active = false;
  int32_t rect[4] = {};
} t_tiling_clear;
// ClearF(dev, drapeaux, rect*, couleur* (4 float grand-boutistes), f1 = z, r8 = stencil)
NGPU_HOOK(NGP_ClearF) {
  SelectFront(base, ctx.r3.u32);
  TraceSeq("ClearF");
  const uint32_t dev = ctx.r3.u32, flags = ctx.r4.u32, rect = ctx.r5.u32, color = ctx.r6.u32, stencil = ctx.r8.u32;
  const double z = ctx.f1.f64;
  ngpu::NullGpuAttach(dev);
  NGPU_ORIG(NGP_ClearF);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return true;
  CloseInline(base);
  BeginFrameIfNeeded();
  Snapshot(base, g.shadow);
  ng::ClearCall clear;
  clear.state.data = g.shadow;
  clear.flags = flags & 0x3F;
  if (rect) {
    clear.has_rect = true;
    for (int i = 0; i < 4; ++i) clear.rect[i] = int32_t(ngpu::Be32(base + rect + 4 * i));
  }
  if (t_tiling_clear.active) {  // effacement de BeginTiling : toutes les tuiles (avatars de l'OOBE : sinon image precedente a x >= 600)
    clear.has_rect = true;
    std::copy(t_tiling_clear.rect, t_tiling_clear.rect + 4, clear.rect);
    clear.surface_width = uint32_t(std::max(t_tiling_clear.rect[2], 0));
  }
  for (int c = 0; c < 4 && color; ++c) clear.color[c] = ngpu::BeF32(base + color + 4 * c);
  clear.depth = float(z);
  clear.stencil = stencil;
  ++g.clears;
  if (Evlog() && g.clears <= 20)
    std::fprintf(stderr, "[ev] clear flags=%X rect=%d,%d,%d,%d color=%g,%g,%g,%g z=%g\n", flags, clear.rect[0], clear.rect[1], clear.rect[2], clear.rect[3],
                 clear.color[0], clear.color[1], clear.color[2], clear.color[3], z);
  if (DrawInfoFrame(g.frames)) {
    const xenos::DeviceState st{g.shadow};
    std::fprintf(stderr, "[di clear] flags=%X has_rect=%d rect=%d,%d,%d,%d color=%g,%g,%g,%g surface=%08X color0=%08X depth=%08X\n", flags, int(clear.has_rect), clear.rect[0],
                 clear.rect[1], clear.rect[2], clear.rect[3], clear.color[0], clear.color[1], clear.color[2], clear.color[3], st.Reg(0x2000), st.Reg(0x2001), st.Reg(0x2002));
  }
  g.core->renderer().Clear(clear);
  return true;
}
// Appel venant du runtime NUI (ngpu_profile::kNuiRanges : dashnui.xex, dont le thunk d'import conserve LR ; ou code NUI lie dans le titre).
static bool InNui(uint32_t lr) {
  for (const auto& r : ngpu_profile::kNuiRanges)
    if (lr >= r.lo && lr < r.hi) return true;
  return false;
}
// Front qui execute les Resolve de dashnui (son peripherique d'enregistrement) : celui des tampons de commande rejoues.
static Front* g_nui_front = nullptr;

// ---- Resolve de dashnui : relecture CPU ----
// Le suivi du squelette de dashnui.xex lit sur le processeur le resultat de ses Resolve (pyramide de cibles reduites). Sur la console, le GPU
// l'ecrit dans la memoire invitee ; ici le rendu est dans une texture hote : apres chaque Resolve venant de dashnui, la texture est relue
// (soumission + attente, DASH_NGPU_NUIREADBACK=0 pour l'inhiber) et ecrite en memoire invitee, en pavage materiel, avec l'endianness de
// la texture de destination. Hypothese : echelle de rendu 1 (sinon la relecture est refusee et comptee).
using NuiResolveInfo = nui::CopyInfo;
static NuiResolveInfo NuiInfoFrom(const uint8_t* base, const uint8_t* shadow, uint32_t tex, uint32_t flags, const ng::ResolveCall& call) {
  const xenos::DeviceState state{const_cast<uint8_t*>(shadow)};
  NuiResolveInfo info;
  info.flags = flags;
  info.dest = state.Reg(0x2319) & 0xFFFFF000;
  info.pitch = state.Reg(0x231A) & 0x3FFF;
  info.height = (state.Reg(0x231A) >> 16) & 0x3FFF;
  int32_t rect[4] = {0, 0, int32_t(info.pitch), int32_t(info.height)};
  if (call.has_rect) std::copy(call.rect, call.rect + 4, rect);
  info.x = uint32_t(call.has_dest_point ? call.dest_x : rect[0]);
  info.y = uint32_t(call.has_dest_point ? call.dest_y : rect[1]);
  info.rw = uint32_t(rect[2] - rect[0]);
  info.rh = uint32_t(rect[3] - rect[1]);
  // La texture de destination : constante de fetch a +28 de l'objet D3D (d1 : format dans les 6 bits bas, endianness dans les bits 6-7).
  if (tex > 0x10000 && tex < 0xF0000000u && (Be32(base + tex + 28) & 3) == 2) {
    const uint32_t d1 = Be32(base + tex + 32);
    info.format = d1 & 0x3F;
    info.endian = (d1 >> 6) & 3;
  }
  return info;
}
// Ecrit `count` resultats dans les fichiers de DASH_NGPU_NUIDUMP (res_NNNN.bin : memoire invitee de la surface en pavage ; res_meta.txt).
static void NuiDump(const NuiResolveInfo& i, int seq, const char* tag) {
  const char* dir = NGPU_ENV("DASH_NGPU_NUIDUMP");
  if (!dir) return;
  const uint32_t bytes = ((i.pitch + 31) & ~31u) * ((i.height + 31) & ~31u) * 8;  // au plus 8 octets/pixel (16_16_16_16)
  const uint8_t* mem = runtime::system::kernel_memory()->TranslatePhysical(i.dest);
  char name[512];
  std::snprintf(name, sizeof name, "%s/%s_%04d.bin", dir, tag, seq);
  if (FILE* f = std::fopen(name, "wb")) {
    std::fwrite(mem, 1, bytes, f);
    std::fclose(f);
  }
  std::snprintf(name, sizeof name, "%s/%s_meta.txt", dir, tag);
  if (FILE* f = std::fopen(name, "ab")) {
    std::fprintf(f, "%04d flags=%X dest=%08X pitch=%u height=%u point=%u,%u rect=%ux%u endian=%u format=%u bytes=%u\n", seq, i.flags, i.dest, i.pitch, i.height,
                 i.x, i.y, i.rw, i.rh, i.endian, i.format, bytes);
    std::fclose(f);
  }
}
static bool NuiWriteBack(const NuiResolveInfo& info, int n, bool trace);  // plus bas (NuiHost)
static void NuiResolved(const uint8_t* base, uint32_t tex, uint32_t lr, uint32_t flags, const ng::ResolveCall& resolve) {
  static const bool trace = NGPU_ENV("DASH_NGPU_NUITRACE") != nullptr;
  static const bool readback = [] { const char* e = NGPU_ENV("DASH_NGPU_NUIREADBACK"); return !e || std::strcmp(e, "0") != 0; }();
  static std::atomic<int> seq{0};
  const int n = seq++;
  const NuiResolveInfo info = NuiInfoFrom(base, g.shadow, tex, flags, resolve);
  if (trace && n < 24)
    std::fprintf(stderr, "[nui-resolve] #%d flags=%X lr=%08X dest=%08X pitch=%u height=%u point=%u,%u rect=%ux%u endian=%u format=%u\n", n, flags, lr, info.dest, info.pitch,
                 info.height, info.x, info.y, info.rw, info.rh, info.endian, info.format);
  if (!readback) return;
  if (NuiWriteBack(info, n, trace) && n < 64) NuiDump(info, n, "nat");
}
// Mode « oracle » (--gpu_plugin=xenos, DASH_NGPU_DISABLE=1, DASH_NGPU_NUIDUMP=<dir>) : le GPU emule ecrit le resultat de facon asynchrone ;
// 250 ms apres chaque Resolve de dashnui, la memoire invitee de la destination est ecrite dans les memes fichiers (orc_NNNN.bin).
extern "C" void ngpu_oracle_resolve_after(uint32_t r3, uint32_t r4, uint32_t r8, uint32_t lr, uint8_t* base) {
  static std::atomic<int> seq{0};
  if (!InNui(lr) || !NGPU_ENV("DASH_NGPU_NUIDUMP")) return;
  const int n = seq++;
  if (n >= 64) return;
  alignas(16) static thread_local uint8_t shadow[xenos::kCanonicalStateSize];
  xenos::Canonicalize(Layout(), base + r3, shadow);
  ng::ResolveCall none;
  const NuiResolveInfo info = NuiInfoFrom(base, shadow, r8, r4, none);
  std::thread([info, n] {
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    NuiDump(info, n, "orc");
  }).detach();
}
// Resolve public (dev, drapeaux, rect source*, texture, point destination*, ..., f1 = z de remise a zero) : enveloppe de 921A57B8.
NGPU_HOOK(NGP_Resolve) {
  SelectFront(base, ctx.r3.u32);
  TraceSeq("Resolve");
  const uint32_t dev = ctx.r3.u32, flags = ctx.r4.u32, rect_arg = ctx.r5.u32, point_arg = ctx.r7.u32;
  const uint32_t rect = rect_arg >= 0x10000 ? rect_arg : 0, point = point_arg >= 0x10000 ? point_arg : 0;  // dashnui passe d'autres valeurs (pas des pointeurs)
  const uint32_t tex = ctx.r8.u32;  // objet texture de destination (appels de dashnui)
  const uint32_t lr = uint32_t(ctx.lr);
  const double z = ctx.f1.f64;
  ngpu::NullGpuAttach(dev);
  NGPU_ORIG(NGP_Resolve);
  SelectFront(base, dev);  // les appels imbriques ont pu changer le front du fil
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return true;
  CloseInline(base);
  BeginFrameIfNeeded();
  Snapshot(base, g.shadow);
  ng::ResolveCall resolve;
  resolve.state.data = g.shadow;
  resolve.flags = flags;
  if (rect) {
    resolve.has_rect = true;
    for (int i = 0; i < 4; ++i) resolve.rect[i] = int32_t(ngpu::Be32(base + rect + 4 * i));
  }
  if (point) {
    resolve.has_dest_point = true;
    resolve.dest_x = int32_t(ngpu::Be32(base + point));
    resolve.dest_y = int32_t(ngpu::Be32(base + point + 4));
  }
  resolve.clear_depth = float(z);
  ++g.resolves;
  const uint32_t dest = xenos::DeviceState{g.shadow}.Reg(0x2319);  // RB_COPY_DEST_BASE
  if (!(flags & 4)) g.front_buffer = dest;
  if (Evlog() && g.resolves <= 20)
    std::fprintf(stderr, "[ev] resolve flags=%X rect=%d,%d,%d,%d point=%d,%d dest=%08X pitch=%08X\n", flags, resolve.rect[0], resolve.rect[1], resolve.rect[2],
                 resolve.rect[3], resolve.dest_x, resolve.dest_y, dest, xenos::DeviceState{g.shadow}.Reg(0x231A));
  if (DrawInfoFrame(g.frames)) {
    const xenos::DeviceState st{g.shadow};
    std::fprintf(stderr, "[di resolve] flags=%X rect=%d,%d,%d,%d point=%d,%d dest=%08X pitch=%08X info=%08X surface=%08X color0=%08X\n", flags, resolve.rect[0], resolve.rect[1],
                 resolve.rect[2], resolve.rect[3], resolve.dest_x, resolve.dest_y, dest, st.Reg(0x231A), st.Reg(0x231B), st.Reg(0x2000), st.Reg(0x2001));
  }
  g.core->renderer().Resolve(resolve);
  if (InNui(lr)) {
    g_nui_front = t_front;
    NuiResolved(base, tex, lr, flags, resolve);
  }
  return true;
}

// ----------------------------------------------------------------------------------------------------------
// Tampons de commande enregistres de dashnui : execution native (frontal PM4)
// ----------------------------------------------------------------------------------------------------------
// dashnui enregistre a l'init sa passe de classification GPU (pyramide 640x240 -> 32x8, 4 cibles par dessin) dans 3 tampons de
// commande (D3D 11081/11083/10775 ; docs/kinect_skeleton.md « Black view / skeleton ») et les rejoue a chaque image par appel asynchrone :
// 11562 (921A7850) reserve un creneau dans l'anneau, 11561 (921A7F08)(dev, jeton, tampon, selecteur) y ecrit SET_BIN_SELECT_HI =
// selecteur puis un INDIRECT_BUFFER par segment du tampon. Sans GPU qui lise l'anneau, rien n'etait execute : les propositions de
// parties du corps restaient nulles (0 squelette). Ici, a l'appel 11561, les segments du tampon sont decodes (PM4 types 0/1/3) et
// rendus par le noyau natif du front qui a execute l'enregistrement : registres et constantes dans une ombre canonique, shaders
// (IM_LOAD -> objet D3D deja enregistre par la facade), dessins (DRAW_INDX / DRAW_INDX_2 sous predication SET_BIN_MASK/SELECT,
// jusqu'a 4 cibles couleur), copies EDRAM (RB_MODECONTROL = 6 -> Resolve de la cible RB_COPY_CONTROL bits 0-2) relues dans la
// memoire invitee comme les Resolve de dashnui. Aucun emulateur : chaque paquet devient un appel du noyau Vulkan.
// DASH_NGPU_NUICMD=0 : desactive ; DASH_NGPU_NUICMDLOG=1 : bilan des premieres executions puis toutes les 300.
namespace {

uint32_t MicrocodeObject(uint32_t address) {
  std::lock_guard<std::mutex> lock(g_microcode_mutex);
  const auto it = g_microcode.find(address);
  return it == g_microcode.end() ? 0 : it->second;
}
// Diagnostic : l'adresse connue la plus proche d'un microcode inconnu (decalage d'adresse ou objet jamais vu).
std::string MicrocodeNearest(uint32_t address) {
  std::lock_guard<std::mutex> lock(g_microcode_mutex);
  char b[64];
  auto it = g_microcode.lower_bound(address);
  uint32_t best = 0;
  if (it != g_microcode.end()) best = it->first;
  if (it != g_microcode.begin() && (!best || address - std::prev(it)->first < best - address)) best = std::prev(it)->first;
  std::snprintf(b, sizeof b, "(proche %08X, %zu connus)", best, g_microcode.size());
  return b;
}

// Ce que l'executeur commun (ngpu_core/src/nui_commands.h) demande au Dashboard : front courant (g), memoire, objets shader D3D.
class NuiHost final : public nui::Host {
 public:
  const uint8_t* base = nullptr;
  ng::Renderer& renderer() override { return g.core->renderer(); }
  uint8_t* Translate(uint32_t physical) override { return runtime::system::kernel_memory()->TranslatePhysical(physical); }
  void Written(uint32_t address, uint32_t size) override { NotifyHostWrite(address, size); }
  bool FindShader(bool vertex, uint32_t address, uint32_t, nui::ShaderRef& out) override {
    out.object = MicrocodeObject(address);
    if (!out.object) return false;
    if (vertex) {   // partie physique telle que D3D l'a patchee
      if (!CopyVsPhysical(base, out.object, g.vs_copy)) return false;
      out.physical = g.vs_copy.data();
      out.physical_size = uint32_t(g.vs_copy.size());
    }
    const auto it = g.objects.find(out.object);
    out.key = it == g.objects.end() ? 0 : it->second.key;
    return true;
  }
  void Draw(const nui::ShaderRef& vs, const nui::ShaderRef* ps, const uint8_t* state, const nui::DrawParams& p) override {
    DrawSource src;
    src.primitive = p.primitive;
    src.count = p.count;
    src.start = p.start;
    src.base_vertex = p.base_vertex;
    src.indices_address = p.indices_address;
    src.indices_size = p.indices_size;
    src.indices32 = p.indices32;
    src.color_targets = p.color_targets;
    src.pm4 = true;
    ExecuteDraw(base, vs.object, ps ? ps->object : 0, state, vs.physical, vs.physical_size, src, nullptr);
  }
};

// Diagnostic (DASH_NGPU_DIAG) : fils du processus les plus occupes depuis l'appel precedent (/proc/self/task/*/stat, utime + stime),
// en % d'un coeur, et total : dit si la cadence NUI est limitee par le processeur (Deck : 4 coeurs / 8 fils).
std::string TopThreads(int count) {
  static std::map<int, std::pair<std::string, uint64_t>> prev;
  static auto prev_t = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  const double secs = std::chrono::duration<double>(now - prev_t).count();
  const long hz = sysconf(_SC_CLK_TCK);
  std::map<int, std::pair<std::string, uint64_t>> cur;
  std::vector<std::pair<double, std::string>> busy;
  double total = 0;
  for (const auto& e : std::filesystem::directory_iterator("/proc/self/task")) {
    std::ifstream f(e.path() / "stat");
    std::string line;
    if (!std::getline(f, line)) continue;
    const size_t l = line.find('('), r = line.rfind(')');
    if (l == std::string::npos || r == std::string::npos) continue;
    const std::string name = line.substr(l + 1, r - l - 1);
    std::istringstream rest(line.substr(r + 2));
    std::string field;
    uint64_t ut = 0, st = 0;
    for (int i = 3; i <= 15 && rest >> field; ++i) {
      if (i == 14) ut = std::strtoull(field.c_str(), nullptr, 10);
      if (i == 15) st = std::strtoull(field.c_str(), nullptr, 10);
    }
    const int tid = std::atoi(e.path().filename().c_str());
    cur[tid] = {name, ut + st};
    auto it = prev.find(tid);
    if (it != prev.end() && secs > 0) {
      const double pct = 100.0 * double(ut + st - it->second.second) / hz / secs;
      total += pct;
      if (name.rfind("llvmpipe", 0) != 0) busy.emplace_back(pct, name);  // GPU logiciel du banc : compte dans le total seulement
    }
  }
  prev = std::move(cur);
  prev_t = now;
  std::sort(busy.rbegin(), busy.rend());
  std::string out = "processus " + std::to_string(int(total + 0.5)) + " %";
  for (int i = 0; i < count && i < int(busy.size()); ++i) out += ", " + busy[i].second + " " + std::to_string(int(busy[i].first + 0.5)) + " %";
  return out;
}

// Mesure (DASH_NGPU_DIAG, par tampon de dashnui) : attente du verrou du rendu (g.mutex, tenu aussi par les rappels GPU et le rendu
// de dash), debut d'image + instantane d'etat, EndFrame (soumission, attente d'une image ancienne).
double g_nui_lock_ms = 0, g_nui_begin_ms = 0, g_nui_end_ms = 0;
void ExecuteNuiCommandBuffer(uint8_t* base, uint32_t cmdbuf, uint32_t select_hi) {
  t_front = g_nui_front;
  using clk = std::chrono::steady_clock;
  auto ms_since = [](clk::time_point t) { return std::chrono::duration<double, std::milli>(clk::now() - t).count(); };
  const auto l0 = clk::now();
  std::lock_guard<std::mutex> lock(g.mutex);
  g_nui_lock_ms += ms_since(l0);
  if (!g.device || !EnsureCore()) return;
  const auto b0 = clk::now();
  CloseInline(base);
  BeginFrameIfNeeded();
  alignas(16) static uint8_t state[xenos::kCanonicalStateSize];
  Snapshot(base, state);
  g_nui_begin_ms += ms_since(b0);  // etat de depart : le peripherique d'enregistrement (le tampon ecrit ensuite ce qu'il utilise)
  static const bool copies_log = [] { const char* e = NGPU_ENV("DASH_NGPU_NUICMDLOG"); return e && (e[0] == '2' || e[0] == '3'); }();
  // =3 : trace meme sans joueur (moteur leger du menu : parametre de joueur nul)
  static const bool any_player = [] { const char* e = NGPU_ENV("DASH_NGPU_NUICMDLOG"); return e && e[0] == '3'; }();
  static std::map<uint32_t, uint64_t> traced;
  static const uint64_t trace_at = [] { const char* e = NGPU_ENV("DASH_NGPU_NUICMDAT"); return e ? std::strtoull(e, nullptr, 0) : 40ull; }();
  // Trace d'une image : a partir de la trace_at-ieme execution, le premier tampon a selecteur (passe de tete) dont le parametre de
  // joueur (1DB9E000 + 0x20) n'est pas nul, puis le tampon suivant de chaque adresse (meme image).
  static int trace_phase = 0;  // 0 attente, 1 image en cours, 2 fait
  static std::set<uint32_t> traced_frame;
  bool trace_now = false;
  // Chaque adresse (petit, intermediaire, grand tampon) tracee une fois, a sa trace_at-ieme execution ou apres, parametre de joueur non nul.
  if (copies_log && ++traced[cmdbuf] >= trace_at && trace_phase < 2) {
    const uint32_t player = ngpu::Be32(runtime::system::kernel_memory()->TranslatePhysical(0x1DB9E020));
    if ((player || any_player) && !traced_frame.count(cmdbuf)) { traced_frame.insert(cmdbuf); trace_now = true; }
    if (traced_frame.size() >= 3) trace_phase = 2;
    if (trace_now) std::fprintf(stderr, "[nui-cmd] trace %08X parametre joueur %08X\n", cmdbuf, player);
  }
  if (trace_now)
    for (const auto& [what, n] : g.core->renderer().stats()) std::fprintf(stderr, "[nui-cmd] noyau avant %08X : %s : %u\n", cmdbuf, what.c_str(), n);
  NuiHost host;
  host.base = base;
  const nui::RunStats x = nui::ExecuteCommandBuffer(host, base, cmdbuf, select_hi, state, trace_now);
  g.resolves += x.copies;
  static const bool log = [] { const char* e = NGPU_ENV("DASH_NGPU_NUICMDLOG"); return e && (e[0] == '1' || e[0] == '2'); }();
  static std::map<uint32_t, uint64_t> runs;
  const uint64_t r = ++runs[cmdbuf];
  if (log && (r <= 3 || r % 300 == 0)) {
    std::string ops, micro;
    for (const auto& [op, c] : x.unknown_ops) ops += " " + std::to_string(op) + ":" + std::to_string(c);
    for (const auto& [m, c] : x.unknown_microcode) {
      char b[32];
      std::snprintf(b, sizeof b, " %08X:%u", m, c);
      micro += b + MicrocodeNearest(m);
    }
    std::fprintf(stderr, "[nui-cmd] tampon %08X (selecteur %08X, execution %llu) : %u segments, %u dessins, %u copies (%u relues), %u predication, %u shader inconnu, %u shader interne, %u autre, %u exports (%u octets) ; opcodes inconnus%s ; microcode inconnu%s\n",
                 cmdbuf, select_hi, (unsigned long long)r, x.segments, x.draws, x.copies, x.readback, x.predicated, x.unknown_shader, x.immediate, x.other_mode, x.exports, x.export_bytes,
                 ops.empty() ? " -" : ops.c_str(), micro.empty() ? " -" : micro.c_str());
  }
  // Le front de dashnui ne presente jamais (pas de Swap) : sans fin d'image, tampons d'envoi de debordement, tampons et textures
  // retires ne sont jamais rendus (fuite mesuree : 22,5 Go de memoire partagee lavapipe, OOM le 2026-12-04 13:09). Une image par tampon.
  const auto e0 = clk::now();
  g.core->renderer().EndFrame(0);
  g_nui_end_ms += ms_since(e0);
  g.in_frame = false;
}
}  // namespace
static bool NuiWriteBack(const NuiResolveInfo& info, int n, bool trace) {
  NuiHost host;
  return nui::WriteBack(host, info, n, trace);
}

// Diagnostic (DASH_NGPU_NUIPARAMS=N) : 1DB9E000 (sommets/parametres de l'emplacement 94) aux N premiers appels 11561 / InsertCallback.
static void NuiParamsTrace(const char* where, uint32_t a, uint32_t b) {
  static const long limit = [] { const char* e = NGPU_ENV("DASH_NGPU_NUIPARAMS"); return e ? std::atol(e) : 0L; }();
  static std::atomic<long> n{0};
  if (!limit || where[0] != '1' || !a) return;  // appels 11561 avec un tampon seulement
  const long k = ++n;
  if (k > limit && k % 30) return;
  const uint8_t* m = runtime::system::kernel_memory()->TranslatePhysical(0x1DB9E000);
  std::fprintf(stderr, "[nui-params] %ld %s %08X %08X :", k, where, a, b);
  for (int i = 0; i < 16; ++i) std::fprintf(stderr, " %08X", ngpu::Be32(m + 4 * i));
  std::fprintf(stderr, "\n");
}

// 11561 (dev, jeton, tampon, selecteur) : appel asynchrone d'un tampon de commande (voir plus haut). L'original remplit le creneau ;
// le tampon est ensuite execute nativement.
#ifdef NGP_RunCommandBufferAsync
NGPU_HOOK(NGP_RunCommandBufferAsync) {
  const uint32_t cmdbuf = ctx.r5.u32, select_hi = ctx.r6.u32;
  NuiParamsTrace("11561", cmdbuf, select_hi);
  {
    static const long limit = [] { const char* e = NGPU_ENV("DASH_NGPU_NUIPARAMS"); return e ? std::atol(e) : 0L; }();
    static std::atomic<long> calls{0};
    const long k = ++calls;
    if (limit && (k <= limit || k % 50 == 0))
      std::fprintf(stderr, "[nui-11561] %ld r3 %08X r4 %08X r5 %08X r6 %08X r7 %08X lr %08X\n", k, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32,
                   ctx.r6.u32, ctx.r7.u32, uint32_t(ctx.lr));
  }
  NGPU_ORIG(NGP_RunCommandBufferAsync);
  static const bool on = [] { const char* e = NGPU_ENV("DASH_NGPU_NUICMD"); return !e || std::strcmp(e, "0") != 0; }();
  // Un seul fil a la fois sur le front de dashnui (normalement le relais des rappels ; voir NullGpuKick).
  static std::mutex exec_mutex;
  if (on && cmdbuf && g_nui_front) {
    std::lock_guard<std::mutex> lock(exec_mutex);
    static double wait_ms0 = 0;
    static uint64_t waits0 = 0;
    static double tex_ms0 = 0, alias_ms0 = 0, hash_ms0 = 0, untile_ms0 = 0;
    static uint64_t up0 = 0, upb0 = 0;
    static uint64_t alias0 = 0;
    const auto t0 = std::chrono::steady_clock::now();
    const auto renderer = [] { return g.core ? &g.core->renderer() : nullptr; };
    nui::RunClock clock(renderer());
    ExecuteNuiCommandBuffer(base, cmdbuf, select_hi);
    clock.Stop(renderer());
    static const bool diag = NGPU_ENV("DASH_NGPU_DIAG") != nullptr;
    if (diag) {  // cadence NUI (kinect_skeleton.md CAUSE 11) : tampons de dashnui executes, temps moyen/max, toutes les 10 s
      static auto since = t0;
      static double sum = 0, mx = 0;
      static uint32_t n = 0;
      const auto t1 = std::chrono::steady_clock::now();
      const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
      sum += ms;
      mx = std::max(mx, ms);
      ++n;
      const double secs = std::chrono::duration<double>(t1 - since).count();
      if (secs >= 10) {
        char nom[32] = "?";
        pthread_getname_np(pthread_self(), nom, sizeof nom);
        nui::Costs& c = nui::costs();
        std::fprintf(stderr, "[ngpu-diag] nui : %.1f tampons/s, %.2f ms moyen, %.2f ms max, occupation %.0f %% (fil %s) ; par tampon : "
                     "FinishExports %.2f ms, recopies %.2f ms (%.0f Kio), copies %.1f, attentes de copies %.1f ; attentes GPU %.1f (%.2f ms), "
                     "verrou %.2f ms, debut %.2f ms, EndFrame %.2f ms, dessins %.2f ms (textures %.2f ms : %.1f envois %.0f Kio, empreintes %.2f, envois %.2f ; alias profondeur %.1f / %.2f ms), conversion des copies %.2f ms, vidages %.2f ms, resolutions %.2f ms\n", n / secs, sum / n, mx,
                     100.0 * sum / (secs * 1000), nom, c.finish_ms / n, c.copy_ms / n, c.copy_bytes / 1024.0 / n,
                     double(c.copies) / n, double(c.flushes) / n, double(g.core->renderer().submit_waits() - waits0) / n,
                     (g.core->renderer().submit_wait_ms() - wait_ms0) / n, g_nui_lock_ms / n, g_nui_begin_ms / n, g_nui_end_ms / n, c.draw_ms / n, (g.core->renderer().guest_texture_ms - tex_ms0) / n,
                     double(g.core->renderer().tex_uploads - up0) / n, (g.core->renderer().tex_upload_bytes - upb0) / 1024.0 / n,
                     (g.core->renderer().tex_hash_ms - hash_ms0) / n, (g.core->renderer().tex_untile_ms - untile_ms0) / n,
                     double(g.core->renderer().alias_count - alias0) / n, (g.core->renderer().alias_ms - alias_ms0) / n, c.write_back_ms / n, c.flush_total_ms / n, c.resolve_ms / n);
        tex_ms0 = g.core->renderer().guest_texture_ms;
        up0 = g.core->renderer().tex_uploads;
        upb0 = g.core->renderer().tex_upload_bytes;
        hash_ms0 = g.core->renderer().tex_hash_ms;
        untile_ms0 = g.core->renderer().tex_untile_ms;
        alias0 = g.core->renderer().alias_count;
        alias_ms0 = g.core->renderer().alias_ms;
        std::fprintf(stderr, "[ngpu-diag] fils (%% d'un coeur) : %s\n", TopThreads(10).c_str());
        wait_ms0 = g.core->renderer().submit_wait_ms();
        waits0 = g.core->renderer().submit_waits();
        g_nui_lock_ms = g_nui_begin_ms = g_nui_end_ms = 0;
        c = nui::Costs{};
        since = t1;
        sum = mx = 0;
        n = 0;
      }
    }
  }
  return true;
}
#endif

// InsertCallback(dev, type, fonction, contexte) : voir null_gpu.cpp. Seulement pour les appels de dashnui.xex (la chaine de suivi du
// squelette en depend) ; ceux de la bibliotheque D3D elle-meme (sub_921966E0...) gardent leur comportement, sans GPU pour les executer.
#ifdef NGP_InsertCallback
NGPU_HOOK(NGP_InsertCallback) {
  const uint32_t dev = ctx.r3.u32, type = ctx.r4.u32, fn = ctx.r5.u32, context = ctx.r6.u32, lr = uint32_t(ctx.lr);
  if (InNui(lr)) NuiParamsTrace("InsertCallback", fn, context);
  NGPU_ORIG(NGP_InsertCallback);
  static const bool relay = [] { const char* e = NGPU_ENV("DASH_NGPU_GPUCALLBACKS"); return !e || std::strcmp(e, "0") != 0; }();  // =0 : diagnostic (ancien comportement)
  if (relay && InNui(lr)) ngpu::NullGpuInsertCallback(type, fn, context, dev);
  return true;
}
#endif

// 10780 (92198738, dev) : kick (soumission du segment courant de l'anneau). Publie la consommation (le GPU nul finit tout de suite) et
// libere les rappels inseres par dashnui sur ce peripherique.
#ifdef NGP_Kick
NGPU_HOOK(NGP_Kick) {
  const uint32_t dev = ctx.r3.u32, lr = uint32_t(ctx.lr);
  NGPU_ORIG(NGP_Kick);
  ngpu::NullGpuCompleteNow(base, dev);
  if (InNui(lr)) ngpu::NullGpuKick(dev);
  return true;
}
#endif
// BeginTiling(dev, drapeaux, nombre, rects {x1,y1,x2,y2}, couleur*, f1 = z, r9 = stencil) : rendu sans tuiles (surface hote = image
// entiere). L'effacement qu'il emet (ClearF(63) rect {0,0,largeur et hauteur max des tuiles}, drapeaux bit 0 nul) est rejoue par le GPU
// pour chaque tuile : ici, union des tuiles, sur la surface de l'image (sa largeur, la fenetre etant alors celle de l'effacement).
NGPU_HOOK(NGP_BeginTiling) {
  TraceSeq("BeginTiling");
  const uint32_t count = ctx.r5.u32, rects = ctx.r6.u32;
  ++g.tiling;
  if (Evlog() && g.tiling <= 5) std::fprintf(stderr, "[ev] BeginTiling flags=%X count=%u\n", ctx.r4.u32, count);
  if (!count || count > 64 || !rects) return false;
  auto& t = t_tiling_clear;
  t.rect[0] = t.rect[1] = INT32_MAX;
  t.rect[2] = t.rect[3] = INT32_MIN;
  for (uint32_t i = 0; i < count; ++i)
    for (int c = 0; c < 4; ++c) {
      const int32_t v = int32_t(ngpu::Be32(base + rects + 16 * i + 4 * c));
      t.rect[c] = c < 2 ? std::min(t.rect[c], v) : std::max(t.rect[c], v);
    }
  t.active = true;
  NGPU_ORIG(NGP_BeginTiling);
  t.active = false;
  return true;
}

// Swap : soumet l'image, recupere celle terminee (le noyau a une image de retard) et la presente.
NGPU_HOOK(NGP_Swap) {
  SelectFront(base, ctx.r3.u32);
  TraceSeq("Swap");
  // DASH_NGPU_TRACE_SWAP=1 : trace le Swap du Dashboard. Sans lui, le presentateur ne recoit
  // aucune image — d'ou un ecran noir meme quand le HUD dessine. Sert a savoir si le Dashboard
  // atteint sa fonction de presentation (0x9218EAB0, qui appelle VdSwap).
  if (NGPU_ENV("DASH_NGPU_TRACE_SWAP")) {
    static std::atomic<long> n{0};
    if (++n <= 5) std::fprintf(stderr, "[swap] NGP_Swap atteint (%ld)\n", n.load());
  }
  const uint32_t dev = ctx.r3.u32;
  ngpu::NullGpuAttach(dev);
  {
    std::lock_guard<std::mutex> lock(g.mutex);
    if (IsDevice(base, dev) && EnsureCore()) {
      CloseInline(base);
      ng::Renderer& renderer = g.core->renderer();
      BeginFrameIfNeeded();
      if (Evlog() && g.frames < 5) std::fprintf(stderr, "[ev] swap %llu front=%08X draws=%llu clears=%llu resolves=%llu skipped=%llu\n", (unsigned long long)g.frames,
                                                g.front_buffer, (unsigned long long)g.draws, (unsigned long long)g.clears, (unsigned long long)g.resolves, (unsigned long long)g.skipped);
      const auto diag_t0 = std::chrono::steady_clock::now();
      renderer.EndFrame(g.front_buffer);
      const auto diag_t1 = std::chrono::steady_clock::now();
      g.in_frame = false;
      g.frames++;
      auto diag_t2 = diag_t1;
      auto diag_t3 = diag_t1;
      if (const uint32_t* pixels = renderer.presented()) {
        static std::vector<uint32_t> composed;
        // le HUD de XAM (boite de message...) est superpose a l'image du Dashboard
        if (ngpu::HudComposite && ngpu::HudComposite(pixels, renderer.presented_width(), renderer.presented_height(), composed))
          pixels = composed.data();
        // Le Guide n'est PLUS une lame dessinee par le titre : sur Xbox 360 c'est une interface de
        // XAM (XamShowGuideUI). Mais ce point d'appel reste celui qui LIT le bouton Guide (0x0400)
        // une fois par image, et c'est lui qui declenche la demande de Guide de la console
        // (dash::hudui::RequestGuide). Retirer la composition sans garder cette lecture laissait le
        // bouton Guide sans effet : mesure du 2026-11-20, aucune ligne [guide] dans le journal.
        // La lame maison n'est composee que si DASH_GUIDE_LEGACY=1 (diagnostic).
        static const bool legacy_guide = std::getenv("DASH_GUIDE_LEGACY") != nullptr;
        if (ngpu::GuideComposite) {
          // GuideFrame lit les entrees et, hors mode legacy, appelle RequestGuide() sur front montant sans rien dessiner :
          // copie de l'image (4 Mo) en mode legacy seulement, tampon nul sinon.
          uint32_t* target = nullptr;
          if (legacy_guide) {
            if (pixels != composed.data()) composed.assign(pixels, pixels + size_t(renderer.presented_width()) * renderer.presented_height());
            target = composed.data();
          }
          if (ngpu::GuideComposite(target, renderer.presented_width(), renderer.presented_height()) && target) pixels = target;
        }
        if (const char* dm = NGPU_ENV("DASH_NGPU_DUMP")) {  // "<image>:<fichier.ppm>" : image presentee par le noyau
          char* colon = nullptr;
          const unsigned long want = std::strtoul(dm, &colon, 10);
          if (colon && *colon == ':' && want == g.frames) {
            if (FILE* f = std::fopen(colon + 1, "wb")) {
              const uint32_t w = renderer.presented_width(), h = renderer.presented_height();
              std::fprintf(f, "P6\n%u %u\n255\n", w, h);
              for (size_t i = 0; i < size_t(w) * h; ++i) {
                const uint8_t rgb[3] = {uint8_t((pixels[i] & 1023) >> 2), uint8_t(((pixels[i] >> 10) & 1023) >> 2), uint8_t(((pixels[i] >> 20) & 1023) >> 2)};
                std::fwrite(rgb, 1, 3, f);
              }
              std::fclose(f);
            }
          }
        }
        diag_t2 = std::chrono::steady_clock::now();
        const auto image = renderer.presented_image();
        if (pixels == image.pixels) VkPresentPacked(pixels, image.width, image.height, image.memory, image.memory_bytes);
        else VkPresentPacked(pixels, image.width, image.height);
        diag_t3 = std::chrono::steady_clock::now();
      } else {
        diag_t2 = std::chrono::steady_clock::now();
        VkPresent();
        diag_t3 = std::chrono::steady_clock::now();
      }
      static const bool diag_on = NGPU_ENV("DASH_NGPU_DIAG") != nullptr;  // mesure de temps par image : opt-in
      if (diag_on) {  // mesure seule : moyennes sur 600 images
        using ms = std::chrono::duration<double, std::milli>;
        static double s_rendu = 0, s_copie = 0, s_present = 0;
        static int s_n = 0;
        static std::chrono::steady_clock::time_point s_debut = diag_t0;
        s_rendu += ms(diag_t1 - diag_t0).count();
        s_copie += ms(diag_t2 - diag_t1).count();
        s_present += ms(diag_t3 - diag_t2).count();
        if (++s_n == 600) {
          const double dt = std::chrono::duration<double>(diag_t3 - s_debut).count();
          std::fprintf(stderr, "[ngpu-diag] fps=%.1f rendu_ms=%.3f copie_ms=%.3f present_ms=%.3f\n", dt > 0 ? 600.0 / dt : 0.0,
                       s_rendu / 600, s_copie / 600, s_present / 600);
          s_rendu = s_copie = s_present = 0;
          s_n = 0;
          s_debut = diag_t3;
        }
      }
      if (g.frames == 1 || g.frames % 600 == 0) {
        for (const auto& [what, n] : renderer.stats()) NGPU_LOG("noyau : %s : %u", what.c_str(), n);
        if (NGPU_ENV("DASH_NGPU_STATS"))
          for (const auto& [what, n] : renderer.stats()) std::fprintf(stderr, "[ngpu] image %llu : %s : %u\n", (unsigned long long)g.frames, what.c_str(), n);
      }
    }
  }
#ifdef NGP_SWAP_ACK
  // Le presentateur video (XMF, 924BB510) demande au Swap d'attendre le GPU, dont l'interruption de fin d'echange
  // n'existe pas en natif : lecture video figee sur un ecran noir. Notre presentation est synchrone, tout ce qui a ete
  // envoye est fait.
  if (ngpu::Be32(base + dev + ngpu_profile::kSwapFlags) & 4)
    std::memcpy(base + dev + ngpu_profile::kSwapDone, base + dev + ngpu_profile::kSwapSent, 4);
#endif
  NGPU_ORIG(NGP_Swap);
  ngpu::NextFrame();
  return true;
}

namespace ngpu {
// Fin de titre (fils du titre arrêtés, XAM et son HUD restent) : noyaux de rendu, surveillants, objets et périphériques reconnus
// sont détruits ; le titre suivant repart comme au premier lancement.
void ResetTitle() {
  NullGpuReset();
  for (Front& f : g_fronts) {
    f.~Front();
    new (&f) Front;
  }
  {
    std::lock_guard<std::mutex> lock(g_cands_mutex);
    std::memset(g_cands, 0, sizeof g_cands);
    g_cands_next = 0;
  }
  std::lock_guard<std::mutex> lock(g_microcode_mutex);
  g_microcode.clear();
}
}  // namespace ngpu

namespace ngpu {
static std::atomic<uint64_t> g_frame{0};
uint64_t FrameCounter() { return g_frame.load(); }
void NextFrame() { g_frame++; }
}  // namespace ngpu

namespace ngpu {
// Image hote (lecteur multimedia, common/src/dash_media_player.cpp) dessinee sous l'interface invitee : apres le prochain
// effacement de la couleur de ce peripherique.
void SetVideoBackdrop(const uint8_t* base, uint32_t dev, const uint32_t* rgba, uint32_t width, uint32_t height) {
  SelectFront(base, dev);
  std::lock_guard<std::mutex> lock(g.mutex);
  if (!IsDevice(base, dev) || !EnsureCore()) return;
  g.core->renderer().SetBackdrop(rgba, width, height);
}
}  // namespace ngpu
