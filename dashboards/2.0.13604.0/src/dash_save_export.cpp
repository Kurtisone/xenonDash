// 13604 : l'explorateur de stockage ouvre le même sélecteur de périphérique pour Copy et pour Move (sub_922E00D8,
// opération en [objet+112] : 1 = Copy, 2 = Move, mesuré). Seule la copie propose les destinations d'exportation
// (common/src/dash_export.cpp).
//
// La copie cherche ensuite la destination dans la liste de l'explorateur ([gestionnaire+780], sub_922D37A0), qui ne
// connaît pas ces identifiants : sans fiche, elle échoue avant XamContentCopyInternal (état 7 du travail, mesuré). La fiche
// (496 octets, XCONTENT_DEVICE_DATA en +256, nom affiché en +336) est faite d'après celle du disque dur.

#include <cstdint>
#include <cstring>

#include <runtime/ppc/context.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xmemory.h>

#include "dash_export.h"

extern "C" void __imp__sub_922E00D8(PPCContext& __restrict, uint8_t*);
extern "C" void sub_922E00D8(PPCContext& __restrict ctx, uint8_t* base) {
  uint32_t operation;
  std::memcpy(&operation, base + ctx.r3.u32 + 112, 4);
  if (__builtin_bswap32(operation) != 1) return __imp__sub_922E00D8(ctx, base);
  const dash::exportsave::CopyScope copy;
  __imp__sub_922E00D8(ctx, base);
}

extern "C" void __imp__sub_922D37A0(PPCContext& __restrict, uint8_t*);
extern "C" void sub_922D37A0(PPCContext& __restrict ctx, uint8_t* base) {
  constexpr uint32_t kRecord = 496, kHdd = 1;
  const uint32_t manager = ctx.r3.u32, id = ctx.r4.u32;
  __imp__sub_922D37A0(ctx, base);
  if (ctx.r3.u32 || !dash::exportsave::IsDestination(id)) return;
  ctx.r3.u64 = manager;
  ctx.r4.u64 = kHdd;
  __imp__sub_922D37A0(ctx, base);
  const uint32_t hdd = ctx.r3.u32;
  if (!hdd) return;
  static const uint32_t record = RT_KERNEL_MEMORY()->SystemHeapAlloc(kRecord);
  std::memcpy(base + record, base + hdd, kRecord);
  ctx.r3.u64 = 0;
  if (!dash::exportsave::Describe(id, base, record + 256)) return;
  std::memset(base + record, 0, 256);
  std::memset(base + record + 336, 0, 128);
  std::memcpy(base + record + 336, base + record + 280, 56);
  ctx.r3.u64 = record;
}
