#include "dash_parental.h"

#include <cstring>
#include <optional>

#include <runtime/logging.h>
#include <runtime/runtime.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/thread_state.h>
#include <runtime/types.h>

#include "dash_xam_redirect.h"

namespace dash::parental {

namespace {

void Store32(uint8_t* p, uint32_t v) {
  v = __builtin_bswap32(v);
  std::memcpy(p, &v, 4);
}

uint32_t Load32(const uint8_t* p) {
  uint32_t v;
  std::memcpy(&v, p, 4);
  return __builtin_bswap32(v);
}

// Mémoire invitée d'un appel, gardée : les lancements passent un par un.
uint32_t Scratch() {
  static const uint32_t mem = RT_KERNEL_MEMORY()->SystemHeapAlloc(0x100);
  return mem;
}

std::optional<uint32_t> Call(const char* name, uint32_t a, uint32_t b = 0) {
  auto* ts = runtime::exec::ThreadState::Get();
  if (!ts) return std::nullopt;
  PPCContext ctx = *ts->context();
  ctx.r1.u64 = static_cast<uint32_t>(ctx.r1.u64) - 0x200;
  ctx.r3.u64 = a;
  ctx.r4.u64 = b;
  if (!dash::xamredir::CallXamExport(name, ctx, RT_KERNEL_MEMORY()->virtual_membase())) return std::nullopt;
  return ctx.r3.u32;
}

}  // namespace

bool Restricted(uint32_t title_id, const std::string& ratings) {
  const uint32_t mem = ratings.size() == 128 ? Scratch() : 0;
  if (!mem) return false;
  // En-tête de XEX réduit aux deux champs lus par XAM : exécution (0x40006, le titre à +12) et classification (0x40310).
  uint8_t* h = RT_KERNEL_MEMORY()->virtual_membase() + mem;
  std::memset(h, 0, 0x100);
  std::memcpy(h, "XEX2", 4);
  Store32(h + 0x08, 0x100);
  Store32(h + 0x14, 2);
  Store32(h + 0x18, 0x40006);
  Store32(h + 0x1C, 0x40);
  Store32(h + 0x20, 0x40310);
  Store32(h + 0x24, 0x60);
  Store32(h + 0x4C, title_id);
  for (size_t i = 0; i < 64; ++i) h[0x60 + i] = static_cast<uint8_t>(std::stoul(ratings.substr(2 * i, 2), nullptr, 16));
  const bool restricted = Call("XamFamilyIsParentalValidationRequired", mem).value_or(0) != 0;
  if (restricted) RTLOG_INFO("[parental] {:08X} : interdit par les réglages de la console sans le code", title_id);
  return restricted;
}

bool AskPassCode(uint32_t title_id) {
  const uint32_t mem = Scratch();
  if (!mem) return false;
  const uint8_t* always = RT_KERNEL_MEMORY()->virtual_membase() + mem;
  if (Call("XamVerifyPasscode", 0, mem).value_or(0) == 0) {
    RTLOG_INFO("[parental] {:08X} : code non donné, lancement abandonné", title_id);
    return false;
  }
  const bool keep = Load32(always) != 0;
  if (keep) Call("XamFamilyAddParentalExemptionToList", title_id);
  RTLOG_INFO("[parental] {:08X} : code accepté{}", title_id, keep ? ", jeu autorisé pour toujours" : "");
  return true;
}

}  // namespace dash::parental
