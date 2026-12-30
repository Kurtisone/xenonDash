// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - GPU de la console en HLE, comme le noyau et XAM : a la frontiere materielle (exports Vd*, anneau de commandes,
// registres MMIO, interruptions, vblank), pour les jeux dont les fonctions D3D ne sont pas reconnues. Rien n'est emule du GPU
// lui-meme : le processeur de commandes du runtime (guest_gpu.cpp, command_processor.cpp : PM4, fences, attentes, rappels) execute
// le flux, et ce fichier n'en tire que les dessins, copies, shaders et images, rendus par ngpu_core.

#include <chrono>
#include <cstdlib>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include <fmt/format.h>

#include <runtime/graphics/command_processor.h>
#include <runtime/graphics/guest_gpu.h>
#include <runtime/logging.h>
#include <runtime/memory.h>

#include "gpu_stream.h"
#include "ngpu.h"
#include "pm4_gpu.h"
#include "xd_front.h"

namespace ngpu {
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

namespace {
namespace rg = runtime::graphics;

class NativeCommandProcessor final : public rg::CommandProcessor {
 public:
  using rg::CommandProcessor::CommandProcessor;

 protected:
  bool SetupContext() override { return true; }
  void ShutdownContext() override {}

  // Le jeu ne doit apprendre l'avancement du GPU qu'une fois ses dessins lus en memoire.
  void OnGuestSignal() override { XdFrontPm4Signal(); }
  void WriteFence(uint32_t address, uint32_t value) override { XdFrontPm4Fence(memory_->TranslatePhysical<uint32_t*>(address), value); }

  // Aucun objet shader : le rendu retrouve le sien par la cle du microcode.
  rg::Shader* LoadShader(rg::xenos::ShaderType shader_type, uint32_t guest_address, const uint32_t* host_address, uint32_t dwords) override {
    const uint32_t type = uint32_t(shader_type);
    if (type > 1) return nullptr;
    const bool immediate = loading_immediate_shader_;
    Microcode& sh = shader_[type];
    immediate ? ++im_immediate_ : ++im_loads_;
    if (!host_address || !dwords || dwords > 8192) {
      sh = Microcode{};
      return nullptr;
    }
    const uint8_t* ucode = reinterpret_cast<const uint8_t*>(host_address);
    sh.ucode.assign(ucode, ucode + size_t(dwords) * 4);
    sh.immediate = immediate;
    sh.key = XdFrontShaderKey(sh.ucode.data(), dwords, type == 0, &sh.known);
    sh.exports = MicrocodeExportsMemory(sh.ucode.data(), dwords);
    const uint32_t cf_end = MicrocodeEnd(sh.ucode.data(), dwords);
    const bool coherent = cf_end * 3 <= dwords;
    if (static const bool fetch_ops = std::getenv("XD_FETCHOPS") != nullptr; fetch_ops) LogFetchOps(sh, type, dwords);
    if (!coherent && truncated_.size() < 60 && truncated_.insert(sh.key ^ (uint64_t(immediate) << 63)).second)   // le flux de controle sort du microcode charge
      RTLOG_INFO("pm4: microcode tronque {} {} adresse {:08X} : {} mots ({} instr) pour un flux de controle jusqu'a l'instruction {} ; cle {:016X} connue {}",
                 type ? "ps" : "vs", immediate ? "en ligne" : "par adresse", immediate ? 0 : guest_address, dwords, dwords / 3, cf_end, sh.key, sh.known);
    // Les shaders en ligne n'ont pas de conteneur du jeu : celui du microcode, a son nom. (Un shader du jeu recharge en ligne garde le sien.)
    // Idem par adresse quand OnShaderCreate ne l'a jamais vu (PS BCFF66D9, VS 6E11F29E de Fusion) : microcode coherent seulement
    // (flux de controle dans la taille chargee), un microcode pas encore ecrit ne produit ni cle ni dump.
    if ((immediate || coherent) && !sh.known) XdFrontRegisterSyntheticShader(sh.key, type == 0, BuildContainer(type == 0, sh.ucode.data(), dwords));
    return nullptr;
  }

  // Tampons de la NUI (Kinect) : deja executes, resultats en memoire invitee, par nui_front.cpp au retour de RunCommandBufferAsync (la NUI les lit
  // au rappel suivant, avant tout rendu differe de ce chemin) : ni dessins ni copies ici.
  void ExecuteIndirectBuffer(uint32_t ptr, uint32_t length) override {
    const bool nui = XdFrontNuiSegment(ptr);
    nui_depth_ += nui;
    rg::CommandProcessor::ExecuteIndirectBuffer(ptr, length);
    nui_depth_ -= nui;
  }

  bool IssueDraw(rg::xenos::PrimitiveType, uint32_t, IndexBufferInfo* index_buffer, bool) override {
    if (nui_depth_) return true;
    const uint32_t* regs = register_file_->values;
    const uint32_t mode = regs[rg::XE_GPU_REG_RB_MODECONTROL] & 7;
    if (mode == 6) return IssueCopy();
    const Microcode& vs = shader_[0];
    const Microcode& ps = shader_[1];
    Pm4Draw d;
    d.regs = regs;
    d.initiator = regs[rg::XE_GPU_REG_VGT_DRAW_INITIATOR];
    d.dma = index_buffer != nullptr;
    if (d.dma) {   // memoire d'indices : VGT_DMA_BASE / SIZE, ou le paquet lui-meme (indices immediats)
      d.index_address = index_buffer->guest_base;
      d.index_bytes = uint32_t(index_buffer->length);
      d.index_endian = uint32_t(index_buffer->endianness);
    }
    d.vs_key = vs.key;
    d.ps_key = ps.key;
    d.vs_ucode = vs.ucode.data();
    d.vs_dwords = uint32_t(vs.ucode.size() / 4);
    d.exports_memory = vs.exports || ps.exports;
    XdFrontPm4Draw(d);
    ++draws_;
    if (vs.known && (mode != 4 || ps.known)) ++draws_complete_;
    for (const Microcode* sh : {&vs, &ps}) {
      if (sh->known || !sh->key || unknown_.size() >= 60 || (sh == &ps && mode != 4)) continue;
      if (unknown_.insert(sh->key).second)
        RTLOG_INFO("pm4: cle inconnue {:016X} : {} {} mots {}", sh->key, sh == &vs ? "vs" : "ps", sh->ucode.size() / 4, sh->immediate ? "en ligne" : "par adresse");
    }
    return true;
  }

  // Requete d'occlusion : comptee par le moteur au lieu du nombre fixe du runtime.
  bool ExecutePacketType3_EVENT_WRITE_ZPD(runtime::memory::RingBuffer* reader, uint32_t packet, uint32_t count) override {
    if (!XdFrontPm4Query(register_file_->values[rg::XE_GPU_REG_RB_SAMPLE_COUNT_ADDR]))
      return rg::CommandProcessor::ExecutePacketType3_EVENT_WRITE_ZPD(reader, packet, count);
    WriteRegister(rg::XE_GPU_REG_VGT_EVENT_INITIATOR, reader->ReadAndSwap<uint32_t>() & 0x3F);
    return true;
  }

  bool IssueCopy() override {
    if (nui_depth_) return true;
    ++copies_;
    XdFrontPm4Copy(register_file_->values);
    return true;
  }

  std::vector<uint32_t> LoadedMicrocode(rg::xenos::ShaderType shader_type) const override {
    const uint32_t type = uint32_t(shader_type);
    if (type > 1) return {};
    std::vector<uint32_t> words(shader_[type].ucode.size() / 4);
    std::memcpy(words.data(), shader_[type].ucode.data(), words.size() * 4);
    return words;
  }

  void IssueSwap(uint32_t front_buffer, uint32_t width, uint32_t height) override {
    ++swaps_;
    XdFrontPm4Swap(register_file_->values, front_buffer, width, height);
    const auto now = std::chrono::steady_clock::now();
    if (now - last_log_ > std::chrono::seconds(5)) {
      last_log_ = now;
      RTLOG_INFO("pm4: {} dessins dont {} complets au cache, {} copies, {} swaps, {} IM_LOAD, {} IM_LOAD_IMMEDIATE, {} cles inconnues",
                 draws_, draws_complete_, copies_, swaps_, im_loads_, im_immediate_, unknown_.size());
    }
  }

 private:
  // Microcode courant par type (0 sommets, 1 pixels) : octets invites copies, cle, connu du cache
  struct Microcode {
    std::vector<uint8_t> ucode;
    uint64_t key = 0;
    bool known = false, immediate = false, exports = false;
  };

  // Diagnostic XD_FETCHOPS : opcodes de fetch (VS et PS) au dela de TextureFetch / VertexFetch.
  void LogFetchOps(const Microcode& sh, uint32_t type, uint32_t dwords) {
    if (!fetch_seen_.insert(sh.key ^ type).second) return;
    uint32_t ops[32] = {};
    ForEachExecBlock(sh.ucode.data(), dwords, [&](uint32_t address, uint32_t count, uint32_t sequence) {
      for (uint32_t i = 0; i < count && (address + i + 1) * 3 <= dwords; ++i)
        if ((sequence >> (2 * i)) & 1) ++ops[Be32(sh.ucode.data() + 12 * size_t(address + i)) & 0x1F];
      return true;
    });
    std::string line;
    for (uint32_t o = 0; o < 32; ++o)
      if (ops[o]) line += fmt::format(" op{}x{}", o, ops[o]);
    RTLOG_INFO("[fetchops] {} {:016X} connu {} :{}", type ? "ps" : "vs", sh.key, sh.known, line);
  }

  Microcode shader_[2];   // fil du processeur de commandes seul, comme tout ce qui suit
  uint64_t draws_ = 0, draws_complete_ = 0, copies_ = 0, swaps_ = 0, im_loads_ = 0, im_immediate_ = 0;
  uint32_t nui_depth_ = 0;   // dans un segment de la NUI (nui_front.cpp)
  std::set<uint64_t> unknown_, truncated_, fetch_seen_;
  std::chrono::steady_clock::time_point last_log_ = std::chrono::steady_clock::now();
};

class NativeGuestGpu final : public rg::GuestGpu {
 protected:
  std::unique_ptr<rg::CommandProcessor> CreateCommandProcessor() override {
    RTLOG_INFO("pm4: processeur de commandes natif demarre (rendu ngpu_core)");
    return std::make_unique<NativeCommandProcessor>(this, kernel_state_);
  }
};
}  // namespace

std::unique_ptr<runtime::system::IGraphicsSystem> CreateNativeGuestGpu() { return std::make_unique<NativeGuestGpu>(); }
}  // namespace ngpu
