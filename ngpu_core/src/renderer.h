// SPDX-License-Identifier: GPL-3.0-or-later
// ngpu_core - noyau de rendu natif Vulkan commun (XenonDash, P8), voir docs/ngpu_core.md.
// Reprise de Skate1Native (Kurtisone/Skate1Recompiled, GPL-3.0), src/native_gpu/renderer.h, commit 81805f51,
// elle-meme derivee d'Unleashed Recompiled (hedge-dev, GPL-3.0). Texte d'origine : "skate1 - native D3D layer: renderer".
//
// Turns the game's D3D calls into plume work: draws (XenosRecomp shaders,
// state from the D3D device shadow, vertex/index buffers and textures from
// guest memory), clears and resolves. EDRAM render targets become host
// surfaces keyed by EDRAM base, format and pitch; resolves copy them into
// host textures keyed by destination address, which later texture fetches
// of that address sample instead of guest memory. Fed by the in-game hooks or
// by tools/native_replay from a frame capture.

#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <utility>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <plume_render_interface.h>

#include "constant_extent.h"
#include "fetch_filters.h"
#include "frame_map.h"
#include "interpolator_link.h"
#include "profile.h"
#include "shader_provider.h"
#include "stats.h"
#include "xenos_decode.h"


namespace native_gpu {

// DrawIndexedVertices / DrawVertices / EndVertices as the device saw them.
struct DrawCall {
  xenos::DeviceState state;
  uint64_t vs_key = 0;
  uint64_t ps_key = 0;
  uint32_t primitive = 0;  // Xenos primitive type
  uint32_t base_vertex = 0;
  uint32_t start = 0;      // first index or vertex
  uint32_t count = 0;
  // The vertex shader's physical part as D3D patched it for this draw.
  const uint8_t* vs_physical = nullptr;
  uint32_t vs_physical_size = 0;
  // Indexed draws: the guest index buffer (physical address, size in bytes).
  uint32_t indices_address = 0;
  uint32_t indices_size = 0;
  // Indexed draws from user memory (DrawIndexedVerticesUP): the big-endian indices
  // themselves (indices_size bytes), used instead of indices_address.
  const uint8_t* inline_indices = nullptr;
  bool indices_32bit = false;
  // BeginVertices / EndVertices: the vertices written into the command buffer.
  const uint8_t* inline_vertices = nullptr;
  uint32_t inline_size = 0;
  // Rectangle de coupe en pixels invites (x0, y0, x1, y1) : plans de coupe utilisateur alignes sur les axes que la facade a convertis
  // (le Dashboard 13604 coupe ses textes ainsi). Hors de la plage, ou has_scissor faux : toute la cible.
  bool has_scissor = false;
  int32_t scissor[4] = {};
  // Plans de coupe utilisateur non alignes sur les axes (PA_CL_UCP_0..5, espace de coupe : a x + b y + c z + d w >= 0) : le VS en tire ses
  // distances de coupe. Bit i de clip_mask = plan i actif ; 0 = aucun.
  uint32_t clip_mask = 0;
  float clip_planes[6][4] = {};
  // Cibles couleur simultanees (MRT) : 1 = RB_COLOR_INFO seule (facades D3D) ; 2..4 = aussi RB_COLOR1/2/3_INFO, masques et
  // melanges par cible (frontal PM4 des tampons de commande de dashnui) ; 0 = d'apres RB_COLOR_MASK et les sorties du pixel shader
  // (jeux recompiles par leur D3D : G-buffer de Trials HD, dont seule la premiere cible etait dessinee).
  uint32_t color_targets = 1;
  // PA_CL_VTE_CNTL (0x2206) respecte : sans echelle ni decalage x/y (bits 0-3), sommets en coordonnees de fenetre, ramenes en NDC
  // par le VS (g_ScreenMul / g_ScreenAdd, shaders XENOS_RECOMP_NGPU) sur un viewport couvrant la surface. Frontal PM4 de dashnui
  // (VTE 0x400) ; les facades D3D ont window_coords_vte.
  bool honor_vte = false;
  // Frontal PM4 generique (jeux recompiles) : les tuiles EDRAM d'une autre surface ne vident pas la couleur (voir TrackEdram). Trials Fusion
  // efface la couleur puis une profondeur MSAA 4x de meme base (0x214) avant la scene : la moitie haute de l'image restait noire.
  bool keep_edram_color = false;
  // Facades D3D : PA_CL_VTE_CNTL lu (sans les autres effets de honor_vte) ; bits 0-3 nuls = sommets en coordonnees de fenetre, ramenes
  // en NDC par g_ScreenMul / g_ScreenAdd (shaders XENOS_RECOMP_NGPU). HUD de XAM : image de profondeur du Kinect Tuner (VTE 0). Jeux recompiles :
  // passes plein ecran de Crackdown (VTE 0x400).
  bool window_coords_vte = false;
  // VS lisant un flux lie par xeRawVertexFetch (vfetch absent de l'en-tete du conteneur, shader XENOS_RECOMP_NGPU) : table des fetch
  // constantes et indices de rectangles comme au frontal PM4. HUD de XAM : curseur main du Guide Kinect.
  bool raw_fetch = false;
  // Predicated tiling: the only tile this draw is for (SetPredication), -1 = all. It then reads what that tile resolved (ResolveCall::tile).
  int32_t tile = -1;
  // The result outlives the frame (memexport: pages copied once into a virtual texture cache): a rewritten texture is uploaded now, never
  // left for a later frame (upload budget of GetGuestTexture).
  bool exact_textures = false;
};

// ClearF(flags, rect, color): flags 0xF color targets, 0x10 depth, 0x20 stencil.
struct ClearCall {
  xenos::DeviceState state;
  uint32_t flags = 0;
  bool has_rect = false;
  int32_t rect[4] = {};  // x1, y1, x2, y2
  float color[4] = {};
  float depth = 1.0f;    // the Z argument (f1)
  uint32_t stencil = 0;  // the stencil argument
  uint32_t color_target = 0;  // cible couleur effacee (0..3, RB_COLORn_INFO)
  bool unscaled = false;      // effacement demande par une copie du frontal PM4 (ResolveCall::unscaled) : memes surfaces qu'elle
  // PM4 copy: the raw word (RB_COLOR_CLEAR) the clear leaves in EDRAM, read by the next colour target laid there, whatever its format.
  uint32_t edram_word = 0;
  bool has_edram_word = false;
  // Predicated tiling: width of the tiled image (right of the union of the tiles) for the clear BeginTiling issues, the
  // viewport then being its own; 0 = from the viewport (SurfaceWidth). The draws use that image's host surface.
  uint32_t surface_width = 0;
};

// Resolve(flags, source rect, texture, dest point, ...): flags & 4 = depth,
// 0x100 / 0x200 clear color / depth afterwards. The destination comes from
// the RB_COPY_* registers.
struct ResolveCall {
  xenos::DeviceState state;
  uint32_t flags = 0;
  bool unscaled = false;  // frontal PM4 : surfaces a la taille invitee (pas d'echelle de scene), comme ses dessins
  bool has_rect = false;
  int32_t rect[4] = {};
  bool has_dest_point = false;
  int32_t dest_x = 0;
  int32_t dest_y = 0;
  float clear_depth = 1.0f;  // ClearZ (f1), for flags 0x200
  // Image rendue par tuiles sur la console, d'un bloc ici : l'effacement (0x100 / 0x200) ne touche la-bas que la tuile presente en EDRAM, meme
  // si le rectangle couvre toute l'image. Differe jusqu'au prochain dessin : la copie de la tuile suivante lit encore l'image (Crackdown).
  bool tiled = false;
  uint32_t color_target = 0;  // cible couleur source (0..3, RB_COPY_CONTROL bits 0-2 ; D3DRESOLVE_RENDERTARGETn : drapeaux, bits 0-1)
  // Appel D3D : ce que dit la constante de fetch de la texture de destination (RB_COPY_DEST_INFO vaut 0 dans l'ombre de D3D de certains XDK,
  // ex. 2.0.8276). Format 0 = inconnu.
  uint32_t dest_format = 0;
  bool dest_signed = false;       // signes de x et y
  int32_t dest_exp_adjust = 0;    // la valeur lue est multipliee par 2^dest_exp_adjust
  bool dest_swap_rb = false;      // swizzle ARGB : la copie range x = bleu
  // Appel D3D dont le point de destination est deja compte dans RB_COPY_DEST_BASE (et dans la hauteur de RB_COPY_DEST_PITCH) : octets et
  // lignes a rendre pour retrouver la texture entiere. 0 = rien a corriger.
  uint32_t dest_base_offset = 0;
  uint32_t dest_base_rows = 0;
  // D3D call into a cube face, an array layer, a 3D slice or a mip level (resolve_target.h): size of the level (0 = plain 2D texture, unknown).
  // A 3D slice shares its address with the 7 others of its group: 1 + its rank there (0 = not 3D), and the memory of the group.
  uint32_t dest_width = 0, dest_height = 0;
  uint32_t dest_slice = 0, dest_group_bytes = 0;
  // Predicated tiling: the only tile this copy is for, -1 = all. tile_height != 0: a tile below the first resolved at the top of a texture of
  // that height, over what the tiles above put there. The console replays the frame per tile, so the draws of each tile read their own copy;
  // here everything runs once, so the renderer keeps one image per tile. dest_base_offset is then negative (modulo 2^32).
  int32_t tile = -1;
  uint32_t tile_height = 0;
  // Sortie, copie PM4 : mis a vrai quand l'image porte deja le biais de RB_COPY_DEST_INFO (conversion en UNORM 16_16, qui borne a
  // 0..1 : la console applique le biais avant) ; la relecture en memoire ne l'applique alors plus. nullptr = ignore.
  bool* bias_applied = nullptr;
};

// Tells the renderer when the game writes guest memory it has converted
// (textures, vertex and index buffers), so it converts them again. Physical
// addresses.
class WriteWatcher {
 public:
  virtual ~WriteWatcher() = default;
  // Watches the range for writes, before its contents are read; returns the
  // stamp to pass to Dirty. Ranges may overlap, each has its own stamp.
  virtual uint32_t Watch(uint32_t address, uint32_t size) = 0;
  // Whether the range was written to since the Watch that returned `stamp`.
  virtual bool Dirty(uint32_t address, uint32_t size, uint32_t stamp) = 0;
};

class Renderer {
 public:
  // `physical` is the guest physical memory; `container` returns the shader
  // container (big-endian) for a cache key, for the vertex elements;
  // `watcher` may be null (guest memory never changes, as in a replay).
  // `shaders` supplies the recompiled SPIR-V by microcode key (mandatory);
  // `profile` carries what is specific to a game (interface shaders, scene sizes).
  bool Initialize(plume::RenderDevice* device, const uint8_t* physical,
                  std::function<const uint8_t*(uint64_t key)> container, ShaderProvider* shaders,
                  WriteWatcher* watcher = nullptr, const Profile& profile = {});

  void BeginFrame();
  void Draw(const DrawCall& call);
  void Clear(const ClearCall& call);
  // Host image (RGBA8, R in the low byte) drawn, letterboxed, right after the next full color clear of target 0: what the
  // following draws composite over (media player video under the guest's controls).
  void SetBackdrop(const uint32_t* rgba, uint32_t width, uint32_t height);
  void Resolve(const ResolveCall& call);
  // Requetes d'occlusion : `key` designe la requete ouverte, `id` la reponse attendue. Tous les dessins emis entre les deux appels comptent. Un
  // dessin que le moteur n'a pas pu emettre, une requete sans dessin ou a cheval sur deux images : reponse « visible ».
  void BeginOcclusionQuery(uint32_t key);
  void EndOcclusionQuery(uint32_t key, uint64_t id);
  struct OcclusionResult {
    uint64_t id;
    uint32_t samples;   // echantillons de l'EDRAM ayant passe le test de profondeur
  };
  // Reponses des images que le GPU a terminees, sans attente (fil de rendu, hors BeginFrame..EndFrame).
  void TakeOcclusionResults(std::vector<OcclusionResult>& out);
  bool occlusion_pending() const { return !occlusion_[0].spans.empty() || !occlusion_[1].spans.empty(); }

  // Submits the frame and waits for it. With a front buffer address, also
  // packs that resolved texture as A2B10G10R10 for presented().
  void EndFrame(uint32_t present_address = 0);

  // The packed front buffer of the frame before the last EndFrame's (frames
  // are pipelined; row pitch = width * 4), or null.
  const uint32_t* presented() const {
    return presented_ && presented_->present_ready ? presented_->present->pixels : nullptr;
  }
  // The same image to keep beyond the next EndFrame: with `memory`, its pixels do not change while `lease` is held, and another Vulkan device can
  // import the pages (host_memory.h). Without, they are only good until the next EndFrame: to copy.
  struct PresentedImage {
    const uint32_t* pixels = nullptr;
    uint32_t width = 0, height = 0;
    std::shared_ptr<void> lease, memory;
    size_t memory_bytes = 0;
  };
  PresentedImage presented_image() const;
  // Scene surfaces are rendered and displayed this many times larger.
  // Takes effect at the next frame; smaller passes (shadows) keep their size.
  void SetRenderScale(float scale) { requested_scale_ = scale; }
  // The display gamma ramp to apply to presented frames (256 packed entries).
  void SetGammaRamp(const uint32_t* entries);
  // Scene surfaces this many times wider than 16:9; the interface stays centered.
  void SetWidth(float wide) { requested_wide_ = wide; }
  // Compiled pipelines kept between sessions: a first visit to a zone then costs
  // no compilation. Saving needs no pause and only happens after new pipelines.
  void LoadPipelineCache(const std::string& path);
  void SavePipelineCache();
  // Receives the pacing line, on top of stderr (a game's session log holds no stderr).
  void (*pace_log_)(const char*) = nullptr;
  // The frame EndFrame just submitted, to read as soon as the GPU finishes it.
  // Its pixels stay valid until the next EndFrame, which the caller must not
  // enter before WaitSubmitted has returned.
  struct Submitted {
    const void* fence = nullptr;
    const uint32_t* pixels = nullptr;
    uint32_t width = 0, height = 0;
  };
  Submitted submitted() const;
  void WaitSubmitted(const Submitted& submitted);
  uint32_t presented_width() const { return presented_ && presented_->present ? presented_->present->width : 0; }
  uint32_t presented_height() const { return presented_ && presented_->present ? presented_->present->height : 0; }

  // Waits for all submitted frames.
  void WaitIdle();

  // Reads back a resolved texture (RGBA8, or R16G16 as 4 bytes per texel) by
  // its guest address.
  // Like ReadResolved, but in the middle of a frame: the commands recorded so far are submitted and waited for (synchronous readback,
  // for guest code that reads a Resolve's result on the CPU, as the Kinect runtime does); recording then goes on in the same frame.
  // `scale_x`/`scale_y` are the host texture's scale over the guest one (1 unless the render scale is raised).
  // Export memoire (memexport, XenosRecomp XENOS_NGPU_EXT) : fenetres de kExportWindowSize octets de memoire invitee physique,
  // servies aux shaders (g_ExportMemory / g_ExportRegions) des dessins dont COHER_DEST_BASE_0..7 (0x2006-0x200D) en nomme une.
  // ExportWindow ouvre une fenetre (fresh : nouvelle, a remplir depuis la memoire invitee ; nullptr : plus de place) ;
  // FinishExports soumet et attend le GPU, puis ExportedBytes donne les octets ecrits (nullptr hors fenetre).
  static constexpr uint32_t kExportWindowSize = 4u << 20, kExportWindows = 16, kExportWindowPages = kExportWindowSize >> 12;
  uint8_t* ExportWindow(uint32_t guest_base, bool& fresh);
  const uint8_t* ExportedBytes(uint32_t guest_address, uint32_t size) const;
  // La page de 4 Kio de `guest_address` telle que le GPU l'a laissee, nullptr s'il ne l'a pas ecrite depuis le dernier appel.
  const uint8_t* TakeExportedPage(uint32_t guest_address, uint32_t* window_base = nullptr);
  // Export consomme sur le GPU (frontal PM4) : tant que les resultats ne sont que dans les fenetres, les dessins les y lisent au lieu
  // d'attendre le GPU et de repasser par la memoire invitee.
  // Plage de memoire invitee dont la derniere version est dans la fenetre `window_base` ; la plus recente en dernier.
  struct ExportLive {
    uint32_t from, to, window_base;
    bool operator==(const ExportLive&) const = default;
  };
  void SetExportLive(const std::vector<ExportLive>& ranges);
  // Ecrit `data` dans la fenetre (`at` : octet rendu par ExportWindow) a la place que les commandes lui donnent : les dessins deja
  // enregistres lisent l'ancien contenu. ExportUploadDone avant le dessin suivant.
  void ExportUpload(const uint8_t* at, const uint8_t* data, uint32_t size);
  void ExportUploadDone();
  // Toutes les fenetres sont prises et aucune ne commence a `guest_base` : la prochaine en reprend une (resultats a recopier avant).
  bool ExportWindowsFull(uint32_t guest_base) const;
  // Appele avant qu'un dessin lise [from, to) dans la fenetre `window_base` : le frontal y pousse ce que le processeur a ecrit depuis.
  std::function<void(uint32_t window_base, uint32_t from, uint32_t to)> export_refresh;
  // Vrai une fois si le dernier Draw n'a rien dessine parce qu'il lit par le processeur une plage d'ExportLive (texture, indices,
  // flux converti) : recopier les resultats en memoire invitee puis redessiner.
  bool TakeExportRetry() { return std::exchange(export_retry_, false); }
  bool ExportsPending() const { return exports_pending_; }
  // Recopie differee d'une image (facade des jeux) : au lieu de FinishExports, SubmitExports soumet la suite d'exports sans attendre ; la recopie
  // se fait pendant une image suivante, apres WaitPreviousExports si c'est la toute suivante (`frame_serial` = celui de l'enregistrement + 1).
  void SealExports();     // barriere des ecritures des shaders vers l'hote
  void SubmitExports();   // SealExports, puis soumission de la liste en cours avec sa propre barriere de fin
  void WaitPreviousExports();   // attend les seuls exports de l'image precedente, pas sa fin
  uint64_t frame_serial() const { return frame_serial_; }
  // Memoire invitee reecrite hors du CPU (export memoire, relecture d'une copie) : les liaisons de textures memorisees par fetch
  // constante (bindings_) sont a refaire, le cache des textures invitees reverifiant ensuite ses pages.
  void GuestMemoryWritten() { ++texture_generation_; }
  // The game was told within the frame that the draws so far are done: it may have written new contents at the addresses they read.
  void GuestMemoryReused() {
    ++texture_generation_;
    pm4_fetch_uploads_.Clear();
  }
  // Copie PM4 reecrite en memoire invitee (format de destination converti sur le CPU) : la texture resolue hote, au format de la
  // cible source, n'est plus celle que les passes suivantes echantillonnent (masque DXT3A_AS_1_1_1_1 de dashnui) ; la memoire fait foi.
  void ForgetResolved(uint32_t address);
  // Copie PM4 reecrite en memoire dans un format equivalent a la cible hote (RGBA16F -> k_16_16_16_16_FLOAT, sans echelle ni
  // echange) : la texture resolue hote est gardee pour les fetchs 2D de ce format et de cette taille (sans depavage ni conversion
  // a chaque re-ecriture) ; les autres lecteurs (vfetch, 1D, CPU) lisent la memoire. DASH_NGPU_PM4KEEP=0 : ForgetResolved.
  void KeepResolved(uint32_t address, uint32_t guest_format);
  // Integer k_1_5_5_5 guest texture (a page table) fetched this frame whose base level or mip chain holds `address`: the WriteWatcher stamp
  // its host image was read from memory at (the oldest one if several fetches read it). False: none.
  bool IntegerTextureStamp(uint32_t address, uint32_t& stamp) const;
  // Masque DXT3A_AS_1_1_1_1 ecrit en memoire par une copie de dashnui, rouge au bit 0 (voir ExpandDXT3AAs1111).
  // True if GetGuestTexture builds this fetch from resolved host images alone (no guest memory read): a pending PM4 copy it reads
  // need not be written back first. DASH_NGPU_GPURES=0 disables the whole path.
  bool ServesFromResolved(const xenos::TextureFetch& t);
  void MarkLowRedMask(uint32_t address) { low_red_masks_.insert(address & 0x1FFFF000); }
  // Diagnostic (trace PM4) : cible couleur `target` de l'etat courant relue apres un dessin : pixels non nuls et leur rectangle.
  std::string DebugColorStats(const xenos::DeviceState& state, uint32_t target);
  void FinishExports();
  bool ReadResolvedNow(uint32_t address, std::vector<uint8_t>& data, uint32_t& width, uint32_t& height, plume::RenderFormat& format,
                       uint32_t& bytes_per_pixel, float& scale_x, float& scale_y, uint32_t tile_image = 0);
  // Lecture differee d'un Resolve : la copie vers un tampon de relecture est enregistree sans attente ; WaitQueuedReads() (une seule
  // soumission + attente pour toutes) rend les donnees lisibles par QueuedData(). Evite une attente du GPU par copie (dashnui : jusqu'a
  // 57 copies par tampon, ~70 ms par tampon sur le Deck, kinect_skeleton.md CAUSE 11).
  struct QueuedRead {
    std::unique_ptr<plume::RenderBuffer> buffer;
    uint64_t size = 0;  // octets du tampon (réserve de RecycleRead)
    uint32_t width = 0, height = 0, bytes_per_pixel = 0;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    float scale_x = 1, scale_y = 1;
  };
  bool QueueResolvedRead(uint32_t address, QueuedRead& out);
  // Après WaitQueuedReads() et lecture : le tampon resservira (créer puis détruire un tampon de relecture par copie coûte cher :
  // jusqu'à 57 copies par tampon NUI, plus d'un mégaoctet chacune).
  void RecycleRead(QueuedRead& read) {
    if (read.buffer && read_pool_.size() < kReadPool) read_pool_.emplace_back(read.size, std::move(read.buffer));
  }
  void WaitQueuedReads() { SubmitAndWait(); }
  // Mesure (DASH_NGPU_DIAG) : temps cumule et nombre de SubmitAndWait (soumission + attente du GPU).
  double submit_wait_ms() const { return submit_wait_ms_; }
  uint64_t submit_waits() const { return submit_waits_; }
  // Mesure : alias couleur -> profondeur (nombre, ms, attente comprise) et textures invitees chargees (GetGuestTexture, ms).
  uint64_t alias_count = 0, guest_texture_loads = 0;
  double alias_ms = 0, guest_texture_ms = 0;
  double tex_hash_ms = 0, tex_untile_ms = 0;  // part de guest_texture_ms : empreintes, depavage + conversion + envoi
  uint64_t tex_uploads = 0, tex_upload_bytes = 0;
  bool ReadResolved(uint32_t address, std::vector<uint8_t>& rgba, uint32_t& width,
                    uint32_t& height);

  // The color surface the last crop resolve read (debugging: dumps).
  bool ReadCropSource(std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height);

  // The guest addresses of the resolved textures (debugging: dumps).
  std::vector<uint32_t> ResolvedAddresses() const {
    std::vector<uint32_t> addresses;
    for (const auto& entry : resolved_)
      if (!(entry.first & 0xFFF)) addresses.push_back(entry.first);
    return addresses;
  }

  // Test (tools/compose): the texture made of resolved parts for this fetch, as a draw binds it, between BeginFrame and EndFrame; then, after
  // EndFrame, the texels of one part. levels = 0: nothing was composed.
  uint32_t ComposeForTest(const xenos::TextureFetch& t);
  bool ReadComposed(const xenos::TextureFetch& t, uint32_t level, uint32_t slice, std::vector<uint8_t>& texels, uint32_t& width, uint32_t& height,
                    plume::RenderFormat& format);

  // Why draws or textures were skipped, and counts, for reports.
  std::map<std::string, uint32_t> stats() const { return stats_.All(); }
  // Where the renderer thread's time goes, for the pacing log.
  struct Timings {
    double gpu_wait_ms = 0.0, texture_ms = 0.0, buffer_ms = 0.0, submit_ms = 0.0, worst_texture_frame_ms = 0.0,
           worst_buffer_frame_ms = 0.0, worst_submit_ms = 0.0, texture_watch_ms = 0.0, texture_create_ms = 0.0;
    uint32_t textures = 0, buffers = 0, textures_unchanged = 0, textures_deferred = 0;
  };
  Timings TakeTimings() { return std::exchange(timings_, {}); }
  // Pipelines compiled since the last call, and the time spent (hitches).
  std::pair<uint32_t, double> TakePipelineStats() {
    return {pipelines_created_.exchange(0), pipeline_ms_.exchange(0.0)};
  }

 private:
  struct Shader {
    bool valid = false;
    uint32_t microcode_offset = 0;
    struct Element {
      uint32_t address, usage, usage_index;
      uint32_t dst_register;  // the original vfetch's destination register
      uint32_t dst_swizzle;   // and its destination swizzle (components written)
      uint32_t index_source = 0;  // the original vfetch's index: register | component << 6
      bool indexed = false;   // index computed by the shader (bone palettes, instances; vertex_index.h): read by the shader
    };
    std::vector<Element> elements;
    std::unique_ptr<plume::RenderShader> shader;
    // Cibles couleur exportees (bit t : sortie Location t du SPIR-V). Xenos laisse intacte une cible que le pixel shader n'exporte pas ;
    // Vulkan y ecrirait une valeur indefinie (dashnui : passe BodyPartClear, oC0 seul sur 4 cibles liees).
    uint32_t color_outputs = 0xF;
    ConstantExtent constants;  // blocs de constantes lus
    std::vector<ngpu_core::Interpolator> interpolators;  // table of the container (interpolator_link.h)
    ngpu_core::FetchFilters filters;  // per fetch constant, what its tfetch force (fetch_filters.h)
  };
  struct Texture {
    float scale = 1.0f;  // host pixels per guest pixel, vertically
    float scale_x = 1.0f;  // and horizontally
    std::unique_ptr<plume::RenderTexture> texture;
    std::unique_ptr<plume::RenderTextureView> view;
    plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
    uint32_t width = 0, height = 0;
    uint32_t dimension = 1;  // 1 2D, 2 3D, 3 cube
    uint32_t index = 0;      // in its descriptor heap
    // Depth surfaces: a view of the stencil aspect, for depth resolves.
    std::unique_ptr<plume::RenderTextureView> stencil_view;
    uint32_t stencil_index = 0;
    // Resolved textures: views with the swizzles fetches asked for, and
    // their heap indices.
    std::unordered_map<uint32_t, std::pair<std::unique_ptr<plume::RenderTextureView>, uint32_t>>
        swizzled_views;
    uint32_t resolved_size = 0;  // the guest memory a resolve writes
    bool linear_stored = false;     // 8_8_8_8_GAMMA target (last draw) and its copies: linear values where the hardware has the gamma curve
    uint32_t pm4_guest_format = 0;  // resolved textures kept by KeepResolved: the guest texture format they stand for (0: any fetch)
    uint64_t content_hash = 0;   // guest textures, NATIVE_GPU_VERIFY_TEXTURES
    uint32_t watch_stamp = 0;    // guest and resolved textures: WriteWatcher::Watch's
    uint32_t table_base = 0, table_mips = 0, table_bytes = 0;  // integer k_1_5_5_5 guest textures (IntegerTextureStamp)
    uint64_t upload_frame = 0;   // guest textures: frame of the last re-upload (0: never re-uploaded)
    uint64_t last_used = 0;      // guest textures: frame of the last fetch (TrimGuestCaches)
    uint64_t guest_bytes = 0;    // and the size they are counted for
    uint32_t offset_bytes = 0;       // guest textures: signed bytes of the texel stored offset by 128 (xenos::OffsetSignedBytes)
    bool signs_applied = false;      // guest textures: the conversion pass already applied TextureSign (mode 11): no SignBits on the draw
    uint32_t levels = 0, depth = 0;  // guest textures: mip levels and depth of the host image (re-upload in place)
    // PM4 resolves (Resolve, call.unscaled): serial of the last resolve into this image, the destination region it fully rewrote
    // (host pixels from (0,0); 0 = not usable) and the guest format+endian its memory copy stands for (format | endian << 8).
    uint64_t serial = 0;
    bool pm4 = false;  // resolved by the PM4 front (dashnui): fetched through GetGuestTexture, directly only once kept (KeepResolved)
    uint32_t cover_w = 0, cover_h = 0, gpu_guest_format = 0;
    int32_t fixed_bias = 0;  // resolve k_16_16 entier signe garde en flottant : octets bruts = image * 2^fixed_bias (RB_COPY_DEST_INFO ; image deja mise a l'echelle de RB_COLOR_INFO)
    // PM4 copy of the first rows of a taller image (guest pitch and height of RB_COPY_DEST_PITCH): the next slices are written below.
    uint32_t partial_pitch = 0, partial_height = 0;
    // Guest textures built on the GPU from resolved images (GuestFromResolved): serials of the resolves they were copied from.
    std::vector<uint64_t> gpu_serials;
    uint64_t edram_layout = 0;  // color surfaces: base tile, pitch, MSAA and sample size of the last write (TrackEdram)
    uint64_t edram_frame = 0;   // frame of that write
    bool render_target = false;        // created as a color target (GuestPassFromResolved): can be drawn into
    std::vector<uint32_t> gpu_stamps;  // stacked: watch stamp of the layers read from guest memory
    bool in_composite = false;  // resolved textures: copied into another texture (composites_, guest textures), to be redone after the next resolve
  };
  uint32_t ResolvedIndex(Texture& texture, uint32_t swizzle);
  bool ReadHostTexture(Texture& texture, std::vector<uint8_t>& rgba, uint32_t& width, uint32_t& height, uint32_t level = 0, uint32_t slice = 0);
  Texture* crop_source_ = nullptr;
  // Releases a resolved texture once the recording frame has completed.
  void RetireResolved(Texture& texture);

  Shader* GetShader(uint64_t key);
  // The pixel shader as linked with this vertex shader: its own, or a copy reading other locations (interpolator_link.h).
  const plume::RenderShader* LinkedPixelShader(const Shader& vs, uint64_t vs_key, const Shader& ps, uint64_t ps_key, const xenos::DeviceState& state);
  // exact_contents: DrawCall::exact_textures.
  Texture* GetGuestTexture(const xenos::TextureFetch& fetch, bool exact_contents = false);
  void RetireGuest(Texture& guest);
  // Stacked 2D fetch whose layers are all fully rewritten resolved images of the equivalent format: those images (layers in order).
  bool ResolvedLayers(const xenos::TextureFetch& t, std::vector<Texture*>& layers);
  Texture* GuestFromResolved(const xenos::TextureFetch& t, Texture& guest, const std::vector<Texture*>& layers);
  // Tableau 2D empile 8_8_8_8 (LUT de colorimetrie de Trials Fusion : 16 couches 32x32) dont les couches sont les tuiles d'UNE resolution
  // en bande (512x32) : couche z = colonnes 32 z.. de l'image resolue.
  Texture* ResolvedStrip(const xenos::TextureFetch& t);
  Texture* GuestFromResolvedStrip(const xenos::TextureFetch& t, Texture& guest, Texture& strip);
  // PM4 image resolved wider or taller than the texture read from it (EDRAM copy padded to 32 texels): its top-left corner, cut on the GPU.
  Texture* ResolvedCrop(const xenos::TextureFetch& t);
  Texture* GuestFromResolvedCrop(const xenos::TextureFetch& t, Texture& guest, Texture& source);
  // dashnui mask (k_DXT3A_AS_1_1_1_1) or k_8 fetch whose memory is a fully rewritten resolved 8_8_8_8 image: that image, and the
  // host format and resolve shader mode that make the texture the memory copy would give.
  Texture* ResolvedPass(const xenos::TextureFetch& t, plume::RenderFormat& format, uint32_t& mode, float& scale);
  Texture* GuestPassFromResolved(const xenos::TextureFetch& t, Texture& guest, Texture& source, plume::RenderFormat format, uint32_t mode, float scale);
  // D3D fetch of a cube map, an array, a 3D or a mipmapped texture whose faces, layers, slices or levels were resolved, each into a 2D image of
  // its own: one host texture made of them (composites_). nullptr: nothing there that a plain fetch would miss.
  Texture* ComposeResolved(const xenos::TextureFetch& t);
  // The image of one part, dropped if the game wrote over it; `depth`: its float copy.
  Texture* ResolvedPart(uint32_t key, bool depth);
  // The image drawn at another size or format, for copies only (retired with the frame).
  void ConvertResolved(Texture& source, plume::RenderFormat format, uint32_t width, uint32_t height, float scale_x, float scale, Texture& out);
  bool sliced_resolves_ = false;  // a 3D slice was resolved
  // 2D fetch of the same size and format as a kept resolved image (sampled directly).
  static bool DirectUsable(const Texture& resolved, const xenos::TextureFetch& t);
  uint64_t resolve_serial_ = 0;
  bool depth_fetched_ = false;  // a k_24_8 / k_24_8_FLOAT fetch was seen: D3D depth resolves also keep a float copy
  bool serve_query_ = false;  // ServesFromResolved en cours (diagnostic)
  // Converted guest memory: `buffer` + `offset`, or its device address.
  struct GuestRange {
    const plume::RenderBuffer* buffer = nullptr;
    uint64_t offset = 0, address = 0;
  };
  // A guest vertex or index buffer converted to host order by `convert`.
  // Device address of a guest buffer in host order, for the shader to read (computed vertex indices); 0: none.
  uint64_t GuestBufferAddress(uint32_t address, uint32_t size, uint32_t endian, bool part);
  // `plain`: `convert` only swaps bytes, as `endian` says (copied straight to its place).
  // `host_size` (0: `size`): what `convert` leaves in convert_buffer_.
  GuestRange GetGuestBuffer(uint32_t address, uint32_t size, uint64_t layout, uint32_t endian, bool plain,
                            const std::function<void(uint8_t*)>& convert, bool part = false, uint32_t host_size = 0);
  // Bytes of a vertex stream the draw needs. A fetch constant runs to the end of its buffer: streams packed in one buffer (Crackdown: 5.7 MB
  // shared by every dynamic draw, each at its own offset) all have the same end, and copying each up to there took 768 MB a second.
  // Only buffers seen from several offsets are cut to what the draw can read; the others are copied whole, once for every draw.
  uint32_t StreamSize(const DrawCall& call, uint32_t address, uint32_t size, uint32_t stride, uint32_t margin = 0);
  struct StreamEnd { uint32_t address = 0; bool shared = false; };
  std::unordered_map<uint32_t, StreamEnd> stream_ends_;  // by end address
  // ResolveCall::tiled. L'etat de l'appel est copie : il ne reste valable que le temps de Resolve.
  std::vector<std::pair<ClearCall, std::vector<uint8_t>>> pending_clears_;
  void FlushClears();
  int64_t drawn_vertices_ = -1;  // vertices the current draw can read (StreamSize; -1: not counted yet)
  uint32_t GetSampler(const xenos::TextureFetch& fetch);
  float SurfaceScale(uint32_t pitch) const;
  float SurfaceWide(uint32_t pitch) const;
  uint64_t ColorSurfaceKey(uint32_t color_info, uint32_t scene_pitch, uint32_t width) const;
  uint64_t DepthSurfaceKey(uint32_t depth_info, uint32_t scene_pitch, uint32_t width) const;
  uint32_t draws_since_submit_ = 0;
  bool keep_edram_color_ = false;  // DrawCall::keep_edram_color du dessin en cours
  bool msaa_grid_ = false;  // PM4 : 4x MSAA = grille d'echantillons (MsaaGrid)
  bool msaa_own_ = false;   // D3D clear of a whole color target that keeps no scene depth (KeepsSceneDepth): no MsaaAlias
  float MsaaGrid(const xenos::DeviceState& state) const;
  bool DataTarget(const xenos::DeviceState& state) const;
  uint32_t ScalePitch(const xenos::DeviceState& state, float grid) const;
  bool MsaaAlias(const xenos::DeviceState& state) const;
  bool KeepsSceneDepth(const ClearCall& call) const;
  bool unscaled_ = false;  // dessin ou copie du frontal PM4 en cours : SurfaceScale/SurfaceWide = 1
  Texture& GetColorSurface(const xenos::DeviceState& state, uint32_t target = 0, uint32_t tiled_width = 0);
  Texture& GetDepthSurface(const xenos::DeviceState& state, uint32_t tiled_width = 0);
  Texture& CreateSurface(uint64_t key, uint32_t width, uint32_t height, plume::RenderFormat format,
                         bool depth);
  void Transition(plume::RenderTexture* texture, plume::RenderTextureLayout layout);
  void SetTargets(plume::RenderTexture* color, plume::RenderTexture* depth);
  void SubmitAndWait();  // soumet la liste en cours, attend, puis la reprend (etat lie a refaire)
  // Soumet la liste en cours sans attendre et continue l'image dans une autre (Profile::split_draws, SubmitExports).
  void SubmitPart(plume::RenderCommandFence* fence = nullptr);
  void ForgetBoundState();
  double submit_wait_ms_ = 0;
  uint64_t submit_waits_ = 0;
  void SetTargetsMrt(plume::RenderTexture* const* colors, uint32_t count, plume::RenderTexture* depth);
  void SetMainLayout();
  // Records which EDRAM tiles the pass's targets write (`height` rows from the
  // top). With `check`, first clears the color target's tiles that another
  // surface wrote since it did. `clears_color`: the draw is a D3D color clear
  // done by depth writes (see Draw); the tiles it writes then read as zero.
  // Alias EDRAM : couleur 8888 relue comme D24S8 aux memes tuiles (frontal PM4 de dashnui : stencil ecrit en couleur).
  void AliasColorToDepth(const xenos::DeviceState& state, Texture& depth);
  void DumpStencil(Texture& depth, const char* tag, bool files = true);  // diagnostic DASH_NGPU_STENCILDUMP
  // Hands the EDRAM bits of `source` over to `color`, a surface of another format at the same tiles; false: formats not handled.
  bool TransferColorBits(Texture& source, Texture& color, Texture& depth, const std::vector<plume::RenderRect>& rects);
  void TrackEdram(const xenos::DeviceState& state, Texture& color, Texture& depth, bool color_written,
                  bool depth_written, uint32_t height, bool check, bool clears_color = false);
  // Tiles of colour target `target` (0-3, RB_COLORn_INFO) now hold `color`: what TrackEdram does for target 0, without its checks.
  void OwnEdram(const xenos::DeviceState& state, uint32_t target, Texture& color, uint32_t height);
  // Tiles a clear of colour target `target` wrote: the other surfaces laid over them hold `word`, each read in its own format.
  // PM4 copy: the tiles of `rect` still holding a clear word written through another surface are filled with it.
  void FillClearedTiles(const xenos::DeviceState& state, uint32_t target, Texture& color, const int32_t* rect);
  // Clears rects of the bound colour target 0 with the raw EDRAM word `word` read in `format` (RB_COLOR_INFO bits 16-19).
  void FillWithEdramWord(uint32_t format, uint32_t word, const plume::RenderRect* rects, uint32_t count);
  void MarkEdramCleared(const xenos::DeviceState& state, uint32_t target, const Texture& color, const int32_t* rect, uint32_t bottom,
                        uint32_t word = 0);
  uint64_t Allocate(const void* data, uint64_t size, uint64_t alignment = 256);

  struct GuestBuffer {
    std::unique_ptr<plume::RenderBuffer> buffer;
    uint64_t content_hash = 0;  // NATIVE_GPU_VERIFY_TEXTURES
    uint32_t watch_stamp = 0;
    uint32_t rewrites = 0;  // times the game changed it
    uint32_t address = 0, size = 0;
    uint64_t last_used = 0;  // frame
    bool part = false;       // only the vertices one draw could read (StreamSize)
    // Rewritten again and again (rewrites >= kStreamRewrites): a converted copy per frame in the upload memory instead of a buffer.
    const plume::RenderBuffer* stream = nullptr;
    uint64_t stream_offset = 0, stream_address = 0;
    uint64_t stream_frame = 0;   // frame of that copy
    uint32_t steady_frames = 0;  // frames in a row without a write: back to a buffer
  };
  static constexpr uint32_t kStreamRewrites = 3, kSteadyFrames = 16;

  plume::RenderDevice* device_ = nullptr;
  WriteWatcher* watcher_ = nullptr;
  ShaderProvider* shader_provider_ = nullptr;
  Profile profile_;
  std::unordered_map<uint64_t, GuestBuffer> guest_buffers_;
  // Direct-mapped front of guest_buffers_ (several lookups a draw); emptied when an entry is erased.
  struct BufferLookup {
    uint64_t key = 0;
    GuestBuffer* buffer = nullptr;
  };
  std::vector<BufferLookup> buffer_lookup_ = std::vector<BufferLookup>(4096);
  // Copies of guest memory (buffers, textures) are kept until written to; a title that streams its world leaves them behind at addresses
  // it no longer draws from. Past the budget (DASH_NGPU_CACHE_MB), the ones unused for the longest time go. Called between two frames.
  void TrimGuestCaches();
  uint64_t guest_buffer_bytes_ = 0, guest_texture_bytes_ = 0;
  // DASH_NGPU_MEMLOG=1: every 60 frames, what the caches hold and the guest buffers and textures created meanwhile.
  void LogMemory();
  void NoteCreated(char kind, uint32_t address, uint32_t size, uint64_t bytes);
  uint64_t overflow_buffers_ = 0;
  struct Created { uint64_t count = 0, bytes = 0; };
  std::map<std::tuple<char, uint32_t, uint32_t>, Created> created_;  // ('b' buffer | 't' texture, address, size)
  std::vector<std::unique_ptr<plume::RenderBuffer>> retired_buffers_;
  static constexpr size_t kReadPool = 96;
  std::vector<std::pair<uint64_t, std::unique_ptr<plume::RenderBuffer>>> read_pool_;  // RecycleRead
  // Alias couleur -> profondeur sur le GPU (shaders/alias_depth.comp) : pipeline de calcul Vulkan et tampons persistants.
  struct AliasGpu;  // renderer.cpp
  std::shared_ptr<AliasGpu> alias_gpu_;
  bool AliasColorToDepthGpu(const Texture& owner, Texture& depth, uint32_t width, uint32_t height);
  const uint8_t* physical_ = nullptr;
  std::unordered_set<uint32_t> signed_k1616_;  // adresses (page) de resolves k_16_16 relus en entier signe : le resolve garde le flottant
  FrameMap pm4_fetch_uploads_;  // frontal PM4 : fetch constantes de sommets deja envoyees dans cette image
  std::function<const uint8_t*(uint64_t)> container_;

  // Where a frame reads its packed front buffer back: pages of ours when the device imports them, else a buffer of plume.
  struct PresentBuffer {
    uint32_t width = 0, height = 0;
    const uint32_t* pixels = nullptr;
    std::shared_ptr<void> memory;
    size_t memory_bytes = 0;
    void* vk = nullptr;              // VkBuffer
    std::function<void()> release;   // of the import
    std::unique_ptr<plume::RenderBuffer> readback;
    std::shared_ptr<void> lease = std::make_shared<int>();  // held by the frame that writes it and by who displays it: alone here = free
    ~PresentBuffer() { if (release) release(); }
  };
  std::vector<std::unique_ptr<PresentBuffer>> present_buffers_;
  bool present_import_ = true;  // until the device refuses
  PresentBuffer* AcquirePresentBuffer(uint32_t width, uint32_t height);

  // Frames in flight: the game's render thread records frame N while the GPU
  // runs frame N-1. Each slot owns what its commands use.
  struct Frame {
    std::unique_ptr<plume::RenderCommandList> commands;
    std::unique_ptr<plume::RenderCommandFence> fence;
    std::unique_ptr<plume::RenderBuffer> upload;  // per-frame uploads
    uint8_t* upload_memory = nullptr;             // mapped once, at creation
    bool pending = false;
    std::vector<std::unique_ptr<plume::RenderCommandList>> parts;  // listes suivantes de l'image (SubmitPart)
    size_t parts_used = 0;
    std::vector<std::unique_ptr<plume::RenderCommandFence>> export_fences;  // une par SubmitExports
    size_t export_fences_used = 0;
    // Released once the frame has completed.
    std::vector<std::unique_ptr<plume::RenderBuffer>> retired_buffers;
    std::vector<std::unique_ptr<plume::RenderTexture>> retired_textures;
    std::vector<std::unique_ptr<plume::RenderTextureView>> retired_views;
    std::vector<std::unique_ptr<plume::RenderFramebuffer>> retired_framebuffers;
    std::vector<std::pair<uint32_t, uint32_t>> retired_slots;  // heap (dimension), index
    // The packed front buffer read back by this frame.
    PresentBuffer* present = nullptr;
    std::shared_ptr<void> present_lease;
    bool present_ready = false;
  };
  static constexpr uint32_t kFramesInFlight = 2;
  // Diagnostic DASH_NGPU_GPUPROF=1 : horodatages GPU autour de chaque dessin / resolution, cumules par (VS, PS) ; journal « [gpuprof] » toutes les 300 images.
  struct GpuProf {
    void* pool = nullptr;  // VkQueryPool
    uint32_t count = 0;
    std::vector<uint64_t> labels;  // une etiquette par paire de horodatages
  };
  GpuProf gpuprof_[kFramesInFlight];
  std::unordered_map<uint64_t, std::pair<double, uint32_t>> gpuprof_total_;
  uint32_t gpuprof_frames_ = 0;
  bool gpuprof_on_ = false;
  void GpuProfBegin(uint64_t label);
  void GpuProfEnd();
  void GpuProfCollect(uint32_t slot);
  struct GpuProfScope {
    Renderer* r;
    GpuProfScope(Renderer* renderer, uint64_t label) : r(renderer) { if (r->gpuprof_on_) r->GpuProfBegin(label); }
    ~GpuProfScope() { if (r->gpuprof_on_) r->GpuProfEnd(); }
  };
  // Requetes d'occlusion : une requete Vulkan par dessin (une requete ne traverse pas une passe de rendu), sommees par `Span`.
  struct Occlusion {
    void* pool = nullptr;  // VkQueryPool
    struct Segment { float scale_x, scale_y; uint32_t msaa; };
    std::vector<Segment> segments;  // une par requete Vulkan employee
    struct Span { uint64_t id; uint32_t first, end; };
    std::vector<Span> spans;
  };
  static_assert(kFramesInFlight == 2);
  Occlusion occlusion_[kFramesInFlight];
  struct OpenOcclusion {
    uint32_t key, first;
    uint64_t requested, emitted;  // dessins demandes et emis au debut : un ecart = un dessin perdu
  };
  std::vector<OpenOcclusion> occlusion_open_;
  std::vector<OcclusionResult> occlusion_ready_;
  uint64_t draws_requested_ = 0, draws_emitted_ = 0;
  bool occlusion_full_ = false, occlusion_precise_ = false;
  void ReadOcclusion(uint32_t slot);
  // Tampon de relecture de ReadHostTexture, reutilise tant que la taille ne change pas (WaitIdle avant chaque relecture : jamais en vol).
  std::unique_ptr<plume::RenderBuffer> host_readback_;
  uint64_t host_readback_size_ = 0;
  void WaitFrame(Frame& frame);
  void UseUploadBuffer(plume::RenderBuffer* buffer, uint8_t* memory, uint64_t size);

  std::unique_ptr<plume::RenderCommandQueue> queue_;
  Frame frames_[kFramesInFlight];
  uint32_t frame_ = 0;
  uint64_t frame_number_ = 0;
  uint64_t dump_frame_ = ~0ull;  // DASH_NGPU_RESOLVEDUMP_FILE : image dont les resolutions sont videes en PPM
  uint32_t dump_serial_ = 0;
  const Frame* presented_ = nullptr;
  plume::RenderCommandList* commands_ = nullptr;  // the recording frame's
  std::unique_ptr<plume::RenderDescriptorSet> texture_2d_set_, texture_3d_set_, texture_cube_set_;
  std::unique_ptr<plume::RenderDescriptorSet> sampler_set_;
  std::unique_ptr<plume::RenderPipelineLayout> layout_, resolve_layout_;
  std::unique_ptr<plume::RenderShader> resolve_vs_, resolve_ps_, pack_ps_;
  std::unique_ptr<plume::RenderTexture> present_texture_;
  uint32_t present_width_ = 0, present_height_ = 0;
  // The recording frame's upload buffer (its slot's, or an overflow one).
  plume::RenderBuffer* upload_ = nullptr;
  uint8_t* upload_memory_ = nullptr;
  uint64_t upload_address_ = 0, upload_offset_ = 0, upload_size_ = 0;
  static constexpr uint64_t kUploadSize = 64ull << 20;

  std::unique_ptr<plume::RenderTexture> null_2d_, null_3d_, null_cube_;
  std::unique_ptr<plume::RenderTextureView> null_cube_view_;
  uint32_t next_2d_ = 1, next_3d_ = 1, next_cube_ = 1;
  // Descriptor slots by heap (Texture::dimension - 1). A replaced texture gets
  // a new one: commands already recorded, and the frame on the GPU, keep
  // reading the old texture through the old slot until they have completed.
  uint32_t AllocateSlot(uint32_t dimension);
  // Writes a texture into its slot of the heap, allocated on first use (index 0).
  void WriteSlot(uint32_t dimension, uint32_t& index, const plume::RenderTexture* texture, const plume::RenderTextureView* view);
  std::vector<uint32_t> free_slots_[3];
  std::vector<std::pair<uint32_t, uint32_t>> retired_slots_;

  std::unordered_map<uint64_t, Shader> shaders_;
  std::map<std::tuple<uint64_t, uint16_t, std::array<uint8_t, 16>>, std::unique_ptr<plume::RenderShader>> linked_shaders_;  // key, flat, link
  std::unordered_map<uint64_t, std::unique_ptr<plume::RenderPipeline>> pipelines_;
  std::unordered_map<uint64_t, Texture> guest_textures_;
  std::vector<uint64_t> integer_tables_;  // keys in guest_textures_ of the integer k_1_5_5_5 textures
  std::unordered_map<uint64_t, Texture> composites_;  // ComposeResolved
  std::unordered_map<uint64_t, uint32_t> sampler_indices_;
  std::vector<std::unique_ptr<plume::RenderSampler>> samplers_;
  std::unordered_map<uint64_t, Texture> surfaces_;   // EDRAM render targets
  std::unordered_set<uint32_t> low_red_masks_;       // masques de dashnui a rouge au bit 0 (MarkLowRedMask)
  // By destination address (4 KB aligned); tags: 0x80000000 float copy of a depth, 0x40000000 copy at the guest size, bits 0-4 = tile + 1
  // for the image of one tile (ResolveCall::tile_height), bits 5-8 = ResolveCall::dest_slice.
  std::unordered_map<uint32_t, Texture> resolved_;
  std::unordered_map<uint32_t, uint32_t> tile_images_;  // address -> mask of the tiles that have their own image in resolved_
  void ForgetTileImages(uint32_t address);
  std::map<std::pair<plume::RenderTexture*, plume::RenderTexture*>,
           std::unique_ptr<plume::RenderFramebuffer>> framebuffers_;
  std::unordered_map<plume::RenderTexture*, plume::RenderTextureLayout> layouts_;
  // Textures replaced during the frame, released once it has completed.
  std::vector<std::unique_ptr<plume::RenderTexture>> retired_textures_;
  std::vector<std::unique_ptr<plume::RenderTextureView>> retired_views_;
  std::vector<std::unique_ptr<plume::RenderFramebuffer>> retired_framebuffers_;
  std::pair<plume::RenderTexture*, plume::RenderTexture*> current_targets_{};
  // MRT : cibles liees (couleurs 0..3, profondeur) ; mrt_bound_ tant que ce jeu est lie (current_targets_.first = couleur 0).
  std::map<std::array<plume::RenderTexture*, 5>, std::unique_ptr<plume::RenderFramebuffer>> mrt_framebuffers_;
  std::array<plume::RenderTexture*, 5> mrt_targets_{};
  bool mrt_bound_ = false;
  std::unique_ptr<plume::RenderBuffer> export_buffer_;
  uint8_t* export_memory_ = nullptr;
  uint64_t export_address_ = 0;
  std::array<uint32_t, kExportWindows> export_bases_{};
  std::vector<ExportLive> export_live_;
  bool export_retry_ = false;
  bool export_uploading_ = false;
  bool ExportOverlaps(uint32_t address, uint64_t size) const;
  uint64_t ExportSource(uint32_t address, uint32_t size);   // adresse GPU dans la fenetre, 0 : pas d'un seul tenant
  // Copie octets remis dans l'ordre de l'hote (export_swap.comp) de `source` ; buffer nul : plus de place.
  struct Swapped {
    const plume::RenderBuffer* buffer = nullptr;
    uint64_t offset = 0, address = 0;
  };
  // ops : conversions par mot d'un sommet de stride octets (voir export_swap.comp).
  Swapped SwapExported(uint64_t source, uint32_t size, uint32_t endian, uint32_t stride = 0, const std::vector<uint32_t>& ops = {});
  struct ExportSwap;
  std::shared_ptr<ExportSwap> export_swap_;
  // Un mot par page de chaque fenetre, a la suite des fenetres dans le tampon : mis a 1 par le shader qui y ecrit.
  uint32_t* ExportWrittenWords(uint32_t window) {
    return reinterpret_cast<uint32_t*>(export_memory_ + size_t(kExportWindowSize) * kExportWindows) + size_t(window) * kExportWindowPages;
  }
  uint32_t export_count_ = 0, export_next_ = 0;
  uint64_t frame_serial_ = 0;   // images soumises (EndFrame)
  bool exports_pending_ = false;
  // The surface that last wrote each EDRAM tile (5120 bytes). Surfaces at
  // overlapping EDRAM ranges share memory on the GPU but not here.
  std::vector<const Texture*> edram_owners_ = std::vector<const Texture*>(2048);
  // Owner of the tiles of a color clear done by depth writes (PM4 path): no
  // surface, the next color target over them starts from zero.
  Texture edram_cleared_;
  // The surface through which each tile was cleared, until the next write, and the word it holds (MarkEdramCleared).
  std::vector<const Texture*> edram_zeroed_ = std::vector<const Texture*>(2048);
  std::vector<uint32_t> edram_words_ = std::vector<uint32_t>(2048);
  void SetEdramOwner(uint32_t tile, const Texture* owner) {
    if (edram_owners_[tile] == owner && !edram_zeroed_[tile]) return;
    edram_owners_[tile] = owner;
    edram_zeroed_[tile] = nullptr;
    ++edram_version_;
  }
  bool main_layout_bound_ = false;
  Stats stats_;
  uint64_t TextureContentHash(const xenos::TextureFetch& t, uint32_t byte_size) const;
  std::vector<uint8_t> convert_buffer_, wide_buffer_;
  std::vector<uint8_t> untile_buffer_;  // dépavage des textures : ne fait que grandir (resize remettait à zéro à chaque texture)
  // Texels convertis avant la copie vers l'envoi, même règle : un tampon neuf par texture passait par mmap (seuil fixé à 1 Mo par
  // dash_title_swap.cpp) = fautes de page sur 4 Mo à chaque envoi.
  std::vector<uint8_t> expand_buffer_;
  uint8_t* ExpandBuffer(uint64_t bytes) {
    if (expand_buffer_.size() < bytes) expand_buffer_.resize(bytes);
    return expand_buffer_.data();
  }
  float requested_wide_ = 1.0f, render_wide_ = 1.0f;
  uint32_t world_draws_ = 0, world_draws_last_frame_ = 0;
  bool interface_cover_ = false;  // a full-screen interface quad this frame
  std::string pipeline_cache_path_;
  std::chrono::steady_clock::time_point pipeline_cache_saved_{};
  uint32_t unsaved_pipelines_ = 0;
  std::atomic<bool> pipeline_cache_saving_{false};
  std::array<uint32_t, 256> gamma_ramp_{};
  bool gamma_ramp_dirty_ = false;
  std::unique_ptr<plume::RenderTexture> gamma_texture_;
  std::unique_ptr<plume::RenderTextureView> gamma_view_;
  uint32_t gamma_index_ = 0;
  void DrawBackdrop(Texture& color, Texture& depth);
  std::vector<uint32_t> backdrop_;
  uint32_t backdrop_width_ = 0, backdrop_height_ = 0, backdrop_texture_width_ = 0, backdrop_texture_height_ = 0;
  bool backdrop_pending_ = false;
  std::unique_ptr<plume::RenderTexture> backdrop_texture_;
  std::unique_ptr<plume::RenderTextureView> backdrop_view_;
  uint32_t backdrop_index_ = 0;
  float requested_scale_ = 1.0f, render_scale_ = 1.0f;
  std::vector<plume::RenderVertexBufferView> vertex_views_;
  Texture* last_color_ = nullptr;
  Texture* last_depth_ = nullptr;
  uint64_t last_color_key_ = 0, last_depth_key_ = 0;
  // Per-draw work done once. Each compares what it depends on with the last draw.
  struct VertexLayout {
    bool valid = false, packed_normals = false, half_normals = false, byte_normals = false;
    std::vector<plume::RenderInputElement> elements;
    std::vector<plume::RenderInputSlot> slots;
    std::vector<uint32_t> slot_fetch;
    std::vector<uint32_t> guest_strides;  // bytes
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> half_swaps, narrowed, packed;
    // Elements without an exact host format (vertex_convert.h, Widen): a slot of their own, 16 bytes each, made from the same guest stream.
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> wide;
    // Float elements per slot (byte offset, components): the 4th vertex of a rectangle list is extrapolated from them.
    std::vector<std::vector<std::pair<uint32_t, uint32_t>>> rect_floats;
    std::vector<uint64_t> slot_layouts;
    // Indexed fetches (XenosRecomp's xeIndexedVertexFetch): the element's rank in the header and
    // the patched fetch (slot, stride, offset, format).
    struct Indexed {
      uint32_t element, fetch_slot, stride, format;
      int32_t offset;
      uint32_t flags;  // signed | integer << 1 | exponent << 2 | component choice << 8
    };
    std::vector<Indexed> indexed;
  };
  std::unordered_map<uint64_t, VertexLayout> vertex_layouts_;
  struct ConstantUpload {
    const void* upload = nullptr;
    uint64_t address = 0;
    uint32_t blocks = 0;  // blocs envoyes (ConstantExtent)
    std::array<uint8_t, 4096> source{};
  };
  ConstantUpload vs_constants_, ps_constants_;
  struct EdramUse {
    const void* color = nullptr;
    const void* depth = nullptr;
    uint32_t surface_info = 0, color_info = 0, depth_info = 0, height = 0;
    uint32_t color_written = 0, depth_written = 0, clears_color = 0;
    uint64_t version = 0;  // edram_version_ after the walk
  };
  // `use` is covered by the walk `done`: same targets and writes, no more rows, and no tile has changed hands since.
  bool SameEdramUse(const EdramUse& use, const EdramUse& done) const {
    return done.version == edram_version_ && use.height <= done.height && use.color == done.color && use.depth == done.depth &&
           use.surface_info == done.surface_info && use.color_info == done.color_info && use.depth_info == done.depth_info &&
           use.color_written == done.color_written && use.depth_written == done.depth_written && use.clears_color == done.clears_color;
  }
  EdramUse last_edram_use_;
  std::array<EdramUse, 4> own_edram_use_;  // OwnEdram, per colour target
  uint64_t edram_version_ = 1;             // bumped each time a tile changes owner or is marked cleared
  struct SlotBinding {
    uint32_t generation = 0;
    uint8_t fetch[24] = {};
    int32_t tile = -1;
    uint16_t filters = 0;
    uint32_t texture_2d = 0, texture_3d = 0, texture_cube = 0, sampler = 0;
  };
  std::array<SlotBinding, 1024> bindings_;
  uint32_t texture_generation_ = 1;
  const void* bound_pipeline_ = nullptr;
  float bound_viewport_[12] = {}, bound_bias_[2] = {};
  bool has_bound_viewport_ = false, has_bound_bias_ = false;
  Timings timings_;
  double texture_frame_ms_ = 0.0, buffer_frame_ms_ = 0.0;
  std::atomic<uint32_t> pipelines_created_{0};
  std::atomic<double> pipeline_ms_{0.0};
  // Frame pacing of presented frames, common to every front (see Pace).
  struct Pacing {
    std::chrono::steady_clock::time_point start{}, last{};
    double worst_ms = 0.0;
    uint32_t frames = 0, over_50 = 0, over_100 = 0, pauses = 0;
  };
  void Pace();
  Pacing pace_;
};

}  // namespace native_gpu
