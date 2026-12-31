"""Flux du GPU lus par la façade générique (games/_generic/native/gpu_stream.h) : paquets PM4, anneau replié, blocs exec d'un microcode.
Programme C++ compilé ici (en-tête seul) ; ignoré sans compilateur."""
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
CXX = next((c for c in (os.environ.get("CXX"), "clang++", "g++") if c and shutil.which(c)), None)

SOURCE = r"""
#include "gpu_stream.h"
#include <cstdio>
#include <string>
using namespace ngpu;

static int errors = 0;
#define CHECK(cond, ...) do { if (!(cond) && ++errors <= 20) { std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static std::vector<uint8_t> Bytes(const std::vector<uint32_t>& words) {
  std::vector<uint8_t> out;
  for (uint32_t w : words) for (int b = 24; b >= 0; b -= 8) out.push_back(uint8_t(w >> b));
  return out;
}
static std::string Trace(const uint8_t* p, uint32_t words, uint64_t* packets = nullptr) {
  std::string t;
  const uint64_t n = WalkPm4(
      p, words, [&](uint32_t reg, uint32_t value) { t += "r" + std::to_string(reg) + "=" + std::to_string(value) + " "; },
      [&](uint32_t op, const uint8_t* a, uint32_t count) {
        t += "op" + std::to_string(op) + "(";
        for (uint32_t k = 0; k < count; ++k) t += std::to_string(xenos::LoadBE32(a + 4 * k)) + (k + 1 < count ? "," : ") ");
      });
  if (packets) *packets = n;
  return t;
}

// Instruction de controle (48 bits) et microcode : deux par triplet, puis les instructions.
static uint64_t Cf(uint32_t op, uint32_t address, uint32_t count, uint32_t sequence = 0) {
  return uint64_t(op) << 44 | uint64_t(sequence) << 16 | count << 12 | address;
}
static std::vector<uint8_t> Ucode(const std::vector<uint64_t>& cfs, const std::vector<uint32_t>& first_words) {
  std::vector<uint32_t> w;
  for (size_t i = 0; i < cfs.size(); i += 2) {
    const uint64_t a = cfs[i], b = i + 1 < cfs.size() ? cfs[i + 1] : 0;
    w.insert(w.end(), {uint32_t(a), uint32_t(a >> 32) | uint32_t(b << 16), uint32_t(b >> 16)});
  }
  for (uint32_t f : first_words) w.insert(w.end(), {f, 0u, 0u});
  return Bytes(w);
}

int main() {
  // Les quatre types de paquets ; type 0 : registres consecutifs, ou le meme repete (bit 15).
  const std::vector<uint32_t> stream = {
      0u << 30 | 2u << 16 | 0x2000, 1, 2, 3,          // r8192..8194
      0u << 30 | 1u << 16 | 0x8000 | 0x57C, 4, 5,     // r1404 deux fois
      1u << 30 | 0x101u << 11 | 0x100, 6, 7,          // r256, r257
      2u << 30,                                       // remplissage
      3u << 30 | 2u << 16 | 0x2Du << 8, 8, 9, 10};    // opcode 45, trois arguments
  const std::string expected = "r8192=1 r8193=2 r8194=3 r1404=4 r1404=5 r256=6 r257=7 op45(8,9,10) ";
  const std::vector<uint8_t> linear = Bytes(stream);
  uint64_t packets = 0;
  const std::string got = Trace(linear.data(), uint32_t(stream.size()), &packets);
  CHECK(got == expected && packets == 5, "paquets : %s(%llu)", got.c_str(), (unsigned long long)packets);
  // Un paquet de type 3 coupe par la fin du tampon n'est pas execute.
  CHECK(Trace(linear.data(), uint32_t(stream.size()) - 1).find("op45") == std::string::npos, "paquet de type 3 incomplet execute");

  // Anneau replie : meme lecture, quel que soit l'endroit ou il se coupe (en-tete, arguments, juste entre deux paquets).
  const uint32_t size = 16, words = uint32_t(stream.size());
  for (uint32_t read = 0; read < size; ++read) {
    std::vector<uint32_t> ring(size, 0xFFFFFFFF);
    for (uint32_t k = 0; k < words; ++k) ring[(read + k) % size] = stream[k];
    const std::vector<uint8_t> bytes = Bytes(ring);
    std::vector<uint8_t> line;
    uint32_t n = 0;
    const uint8_t* span = RingSpan(bytes.data(), size, read, (read + words) % size, line, &n);
    CHECK(n == words && Trace(span, n) == expected, "anneau lu depuis %u : %u mots, %s", read, n, Trace(span, n).c_str());
  }

  // Fin du microcode : seuls les blocs exec portent une adresse d'execution (3 ici) ; ni la boucle (7, 8) ni le saut (11).
  const uint64_t loop = Cf(7, 1, 0), end_loop = Cf(8, 1, 0), jump = Cf(11, 0x900, 0);
  CHECK(MicrocodeEnd(Ucode({loop, Cf(1, 3, 2), end_loop, jump, Cf(2, 5, 1)}, {0, 0, 0}).data(), 18) == 6, "boucle ou saut pris pour un bloc exec");
  for (uint32_t op = 0; op < 16; ++op) {
    const bool exec = (op >= 1 && op <= 6) || op == 13 || op == 14;
    CHECK(MicrocodeEnd(Ucode({Cf(op, 1, 3), 0}, {0, 0, 0}).data(), 12) == (exec ? 4u : 0u), "opcode de controle %u", op);
  }
  // La section de controle s'arrete au premier bloc : une instruction qui ressemble a un bloc exec n'en est pas un.
  const std::vector<uint8_t> lookalike = Bytes({uint32_t(Cf(2, 1, 1)), uint32_t(Cf(2, 1, 1) >> 32), 0, uint32_t(Cf(2, 0xFFF, 7)), uint32_t(Cf(2, 0xFFF, 7) >> 32), 0});
  CHECK(MicrocodeEnd(lookalike.data(), 6) == 2, "instruction lue comme du flux de controle : fin %u", MicrocodeEnd(lookalike.data(), 6));

  // Export memoire : bit 15 (exportData) et eA = 32, vectorielle (bits 0-5) ou scalaire (bits 8-13), instruction ALU seulement.
  const uint32_t export_bit = 1u << 15, vector_ea = export_bit | 32, scalar_ea = export_bit | 32 << 8;
  const auto exports = [](uint32_t op, uint32_t sequence, const std::vector<uint32_t>& alu, uint32_t count) {
    const std::vector<uint8_t> u = Ucode({Cf(op, 1, count, sequence), 0}, alu);
    return MicrocodeExportsMemory(u.data(), uint32_t(u.size() / 4));
  };
  for (uint32_t op : {1u, 2u, 3u, 4u, 5u, 6u, 13u, 14u}) CHECK(exports(op, 0, {0, vector_ea}, 2), "export vectoriel non vu, opcode %u", op);
  CHECK(exports(2, 0, {scalar_ea}, 1), "export scalaire non vu");
  CHECK(!exports(2, 1u << 0, {vector_ea}, 1), "fetch pris pour un export");
  CHECK(!exports(2, 0, {32}, 1), "registre temporaire 32 pris pour eA");
  CHECK(!exports(2, 0, {0, vector_ea}, 1), "instruction hors du bloc prise en compte");
  CHECK(!exports(2, 0, {vector_ea}, 0), "bloc vide : aucune instruction");

  // Shader de sommets charge : le dernier chargement gagne, en ligne ou depuis l'objet ; type, adresse et taille d'un autre shader ignores.
  using Kind = VertexShaderLoad::Kind;
  const uint32_t at = 0x1BB0BD40, im_load = 0xC0012700, inline3 = 0xC0002B00 | 4u << 16;
  const auto load = [&](const std::vector<uint32_t>& w, Kind kind, int microcode, const char* what) {
    const std::vector<uint8_t> b = Bytes(w);
    const VertexShaderLoad l = LastVertexShaderLoad(b.data(), w.size(), at, 3);
    CHECK(l.kind == kind && (microcode < 0 ? !l.microcode : l.microcode == b.data() + 4 * microcode), "chargement de shader : %s", what);
  };
  load({}, Kind::kNone, -1, "flux vide");
  load({inline3, 0, 3, 7, 8, 9}, Kind::kInline, 3, "en ligne");
  load({0, inline3 | 1, 0, 3, 7, 8, 9, 0x80000000}, Kind::kInline, 4, "en ligne a predicat");
  load({im_load, at, 3}, Kind::kObject, -1, "depuis l'objet");
  load({inline3, 0, 3, 7, 8, 9, im_load, at, 3}, Kind::kObject, -1, "l'objet en dernier");
  load({im_load, at, 3, inline3, 0, 3, 7, 8, 9}, Kind::kInline, 6, "en ligne en dernier");
  load({inline3, 0, 3, 7, 8, 9, im_load, at | 1, 3, im_load, at + 64, 3, im_load, at, 6}, Kind::kInline, 3, "autres shaders");
  load({inline3, 1, 3, 7, 8, 9}, Kind::kNone, -1, "pixel shader en ligne");
  load({inline3, 0, 3, 7, 8}, Kind::kNone, -1, "paquet coupe");
  // microcode de l'objet : un shader en ligne de meme taille mais d'un autre flux de controle n'est pas le sien (shader interne du D3D)
  const std::vector<uint8_t> object = Bytes({7, 8, 9}), own = Bytes({inline3, 0, 3, 7, 8, 9, inline3, 0, 3, 1, 8, 9});
  CHECK(LastVertexShaderLoad(own.data(), 12, at, 3, object.data()).microcode == own.data() + 12, "shader d'un autre pris");
  CHECK(LastVertexShaderLoad(own.data(), 12, at, 3).microcode == own.data() + 36, "sans objet : le dernier en ligne");

  // Recopies tardives : ce que le processeur a ecrit depuis la lecture du GPU reste ; nos propres recopies s'enchainent.
  LateStores stores;
  alignas(2) uint8_t cell[2] = {};
  const auto set = [&](uint16_t v) { std::memcpy(cell, &v, 2); };
  const auto get = [&] { uint16_t v; std::memcpy(&v, cell, 2); return v; };
  set(5);
  CHECK(!stores.Store(cell, 64, 0, 0) && get() == 5, "texel recopie tel quel : entree du processeur effacee");
  CHECK(!stores.Store(cell, 64, 0, 7) && get() == 5, "ecriture du processeur ecrasee par une copie plus ancienne");
  CHECK(stores.Store(cell, 64, 5, 7) && get() == 7, "changement du GPU perdu");
  CHECK(!stores.Store(cell, 64, 5, 5) && get() == 7, "recopie telle quelle apres notre changement");
  CHECK(stores.Store(cell, 64, 5, 8) && get() == 8, "deuxieme copie de la meme image");
  stores.NextFrame();
  CHECK(stores.Store(cell, 64, 5, 9) && get() == 9, "copie de l'image suivante, demandee avant notre ecriture");
  stores.NextFrame();
  stores.NextFrame();
  CHECK(!stores.Store(cell, 64, 5, 6) && get() == 9, "notre ecriture d'il y a deux images prise pour celle de l'image");
  CHECK(!stores.Store(cell, 128, 5, 6), "autre adresse");
  // Rangee pavee par plages : memes adresses que bloc par bloc, pour chaque taille de bloc (1 a 16 octets).
  for (uint32_t log2 = 0; log2 <= 4; ++log2)
    for (uint32_t pitch : {32u, 96u, 256u, 1280u})
      for (uint32_t y : {0u, 1u, 7u, 8u, 31u, 33u, 200u}) {
        const uint32_t cols = pitch - 3;
        uint32_t next = 0;
        ngpu::ForTiledRow(cols, y, pitch, log2, [&](uint32_t offset, uint32_t x, uint32_t n) {
          CHECK(x == next && n > 0, "rangee pavee : plages non contigues");
          next = x + n;
          for (uint32_t i = 0; i < n; ++i)
            CHECK(offset + (i << log2) == uint32_t(xenos::TiledOffset2D(int32_t(x + i), int32_t(y), pitch, log2)), "rangee pavee : adresse fausse");
        });
        CHECK(next == cols, "rangee pavee : blocs oublies");
      }
  std::printf("%d erreur(s)\n", errors);
  return errors ? 1 : 0;
}
"""


@unittest.skipUnless(CXX, "aucun compilateur C++")
class GpuStream(unittest.TestCase):
    def test_gpu_stream(self):
        with tempfile.TemporaryDirectory() as t:
            source, exe = os.path.join(t, "stream.cpp"), os.path.join(t, "stream")
            with open(source, "w", encoding="utf-8") as f:
                f.write(SOURCE)
            r = subprocess.run([CXX, "-std=c++20", "-O1", "-Wall", "-Wextra", "-Werror", "-I", os.path.join(ROOT, "games", "_generic", "native"),
                                "-isystem", os.path.join(ROOT, "ngpu_core", "src"), source, "-o", exe], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-3000:])
            r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
