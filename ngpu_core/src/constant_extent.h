// Blocs de constantes qu'un shader traduit peut lire (SPIR-V de XenosRecomp / DXC).
//
// Le shader recoit l'adresse de ses 256 float4 par constante de poussee (membre 0 : sommets, membre 1 : pixels) et lit a
// « adresse + decalage constant », sauf en adressage relatif (a0 / aL) ou le decalage est calcule. Le rendu ne compare et ne
// copie alors que les blocs de 256 octets lus (2 sur 16 en moyenne sur Crackdown : c0.. et les litteraux c2xx) au lieu de 4 Ko
// par dessin. Toute forme non reconnue rend kAll : jamais moins que ce qui est lu.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace native_gpu {

struct ConstantExtent {
  static constexpr uint32_t kBlock = 256;    // octets par bit du masque
  static constexpr uint16_t kAll = 0xFFFF;   // les 4 Ko
  uint16_t blocks[2] = {kAll, kAll};         // [0] sommets, [1] pixels ; 0 = rien de lu
};

inline ConstantExtent ReadConstantExtent(const uint32_t* w, size_t n) {
  enum : uint32_t {
    kTypeInt = 21, kTypeFloat = 22, kTypeVector = 23, kTypePointer = 32, kConstant = 43, kFunction = 54, kVariable = 59,
    kLoad = 61, kStore = 62, kAccessChain = 65, kInBoundsAccessChain = 66, kShuffle = 79, kExtract = 81, kInsert = 82,
    kExtInst = 12, kConvertUToPtr = 120, kSwitch = 251, kBitcast = 124, kIAdd = 128, kLoopMerge = 246, kSelectionMerge = 247,
  };
  enum Kind { kMember, kBase, kAddress, kPointer };  // P -> OpLoad -> base -> +constante -> pointeur lu
  struct Value { Kind kind; uint32_t member; uint64_t offset; };
  struct Constant { uint64_t value; };

  const ConstantExtent whole;
  if (n < 5 || w[0] != 0x07230203u) return whole;

  std::unordered_map<uint32_t, uint32_t> sizes;      // type scalaire ou vecteur -> octets
  std::unordered_map<uint32_t, uint32_t> pointees;   // type pointeur -> type pointe
  std::unordered_map<uint32_t, Constant> constants;
  std::unordered_map<uint32_t, Value> values;
  uint32_t push = 0;
  size_t code = n;  // premiere OpFunction : avant, rien n'utilise une valeur

  for (size_t i = 5; i < n;) {
    const uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
    if (!count || i + count > n) return whole;
    const uint32_t* a = w + i;
    if (op == kFunction) code = std::min(code, i);
    else if ((op == kTypeInt || op == kTypeFloat) && count >= 3) sizes[a[1]] = a[2] / 8;
    else if (op == kTypeVector && count >= 4) { if (auto s = sizes.find(a[2]); s != sizes.end()) sizes[a[1]] = s->second * a[3]; }
    else if (op == kTypePointer && count >= 4) pointees[a[1]] = a[3];
    else if (op == kConstant && count >= 4) constants[a[2]] = {a[3] | (count >= 5 ? uint64_t(a[4]) << 32 : 0)};
    else if (op == kVariable && count >= 4 && a[3] == 9) push = a[2];  // StorageClass PushConstant
    else if ((op == kAccessChain || op == kInBoundsAccessChain) && count == 5 && a[3] == push && push) {
      auto c = constants.find(a[4]);
      if (c != constants.end() && c->second.value < 2) values[a[2]] = {kMember, uint32_t(c->second.value), 0};
    } else if (op == kLoad && count >= 4) {
      if (auto v = values.find(a[3]); v != values.end() && v->second.kind == kMember) values[a[2]] = {kBase, v->second.member, 0};
    } else if (op == kIAdd && count == 5) {
      for (int side = 0; side < 2; ++side) {
        auto v = values.find(a[3 + side]);
        auto c = constants.find(a[4 - side]);
        if (v != values.end() && v->second.kind == kBase && c != constants.end() && c->second.value < 16 * ConstantExtent::kBlock) {
          values[a[2]] = {kAddress, v->second.member, c->second.value};
          break;
        }
      }
    } else if ((op == kBitcast || op == kConvertUToPtr) && count == 4) {
      auto v = values.find(a[3]);
      if (v != values.end() && (v->second.kind == kBase || v->second.kind == kAddress)) {
        auto p = pointees.find(a[1]);
        if (p != pointees.end()) {
          auto s = sizes.find(p->second);
          if (s != sizes.end() && s->second <= 16) values[a[2]] = {kPointer, v->second.member, v->second.offset + s->second};
        }
      }
    }
    i += count;
  }
  if (!push) return whole;

  // Second passage : toute autre utilisation d'une valeur suivie (calcul, phi, appel...) rend son banc entier.
  ConstantExtent out;
  out.blocks[0] = out.blocks[1] = 0;
  bool unknown[2] = {false, false};
  for (size_t i = code; i < n;) {
    const uint32_t count = w[i] >> 16, op = w[i] & 0xFFFF;
    const uint32_t* a = w + i;
    // Mots qui sont des operandes (les litteraux ecartes).
    uint32_t first = 1, last = count;
    if (op == kLoad) first = 3, last = std::min(count, 4u);
    else if (op == kStore) last = std::min(count, 3u);
    else if (op == kVariable) first = 4;  // mot 3 : classe de stockage (Function = 7)
    else if (op == kFunction) first = 4;
    else if (op == kSwitch) last = 2;     // valeurs des cas, puis etiquettes
    else if (op == kExtract) first = 3, last = std::min(count, 4u);
    else if (op == kInsert || op == kShuffle) first = 3, last = std::min(count, 5u);
    else if (op == kSelectionMerge) last = 2;
    else if (op == kLoopMerge) last = std::min(count, 3u);
    for (uint32_t k = first; k < last; ++k) {
      if (op == kExtInst && k == 4) continue;  // numero d'instruction
      if (a[k] == push) {
        const bool chain = (op == kAccessChain || op == kInBoundsAccessChain) && k == 3 && count == 5 && constants.count(a[4]) &&
                           constants.at(a[4]).value <= 2;
        if (!chain) unknown[0] = unknown[1] = true;
        continue;
      }
      auto v = values.find(a[k]);
      if (v == values.end()) continue;
      const Value& value = v->second;
      const bool definition = count > 2 && k == 2 && a[2] == v->first &&
                              (op == kAccessChain || op == kInBoundsAccessChain || op == kLoad || op == kIAdd || op == kBitcast ||
                               op == kConvertUToPtr);
      if (definition) continue;
      bool expected = false;
      if (value.kind == kMember) expected = op == kLoad && k == 3;
      else if (value.kind == kBase || value.kind == kAddress) {
        auto result = count > 2 ? values.find(a[2]) : values.end();
        expected = result != values.end() && ((value.kind == kBase && op == kIAdd && result->second.kind == kAddress) ||
                                              ((op == kBitcast || op == kConvertUToPtr) && result->second.kind == kPointer));
      } else {
        expected = op == kLoad && k == 3;
        if (expected) {  // offset = fin de la lecture, 16 octets au plus
          const uint64_t end = value.offset, start = end > 16 ? end - 16 : 0;
          if (end > 16 * ConstantExtent::kBlock) unknown[value.member] = true;
          else
            for (uint64_t b = start / ConstantExtent::kBlock; b <= (end - 1) / ConstantExtent::kBlock; ++b)
              out.blocks[value.member] |= uint16_t(1u << b);
        }
      }
      if (!expected) unknown[value.member] = true;
    }
    i += count;
  }
  for (int m = 0; m < 2; ++m)
    if (unknown[m]) out.blocks[m] = ConstantExtent::kAll;
  return out;
}

}  // namespace native_gpu
