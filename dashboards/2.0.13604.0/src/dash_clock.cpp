// Horloge de la console, page « Date and Time » (System Settings > Console Settings > Clock) du Dashboard 13604.
// - Annees : la page borne la liste par deux dates {jour, mois, annee} u16 de dash.xex (min 92953BE8 = 01/01/2005,
//   max 92953BF0 = 31/12/2025, limite d'origine) : annee maximale portee a 2099 a l'ouverture de la page.
// - Validation : NtSetSystemTime reste refuse (runtime) SAUF pendant le bouton de cette page (922607B8). L'ecart choisi
//   decale la seule horloge invitee et est range dans <DataRoot>/horloge.txt. Les pages fuseau et heure d'ete
//   (92260938, 92260B28) reecrivent aussi l'heure locale : refusees, l'UTC de l'hote reste juste et le fuseau choisi
//   decale l'affichage.
#include "dash_clock.h"

#include <cstdint>
#include <filesystem>
#include <fstream>

#include <runtime/chrono/clock.h>
#include <runtime/hook.h>
#include <runtime/logging.h>

#include "dash_xam_runtime.h"
#include "generated/dash/dash_init.h"

namespace dash::clock {
namespace {
constexpr uint32_t kMaxYearAddress = 0x92953BF4;
constexpr uint16_t kOriginalMaxYear = 2025, kMaxYear = 2099;
thread_local bool t_user_sets_clock = false;

std::filesystem::path OffsetPath() { return dash::xamrt::DataRoot() / "horloge.txt"; }

void Shift(int64_t offset) {
  using runtime::chrono::Clock;
  Clock::SetGuestSystemTime(Clock::QueryHostSystemTime() + offset);
}

void Save(int64_t offset) {
  std::error_code ec;
  const auto path = OffsetPath();
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream f(path, std::ios::trunc);
  if (f) f << offset << "\n";
  RTLOG_INFO("[horloge] ecart {} s range dans {} ({})", offset / 10000000, path.string(), f ? "ok" : "echec");
}
}  // namespace

void Restore() {
  std::ifstream f(OffsetPath());
  int64_t offset = 0;
  if (f >> offset && offset != 0) {
    Shift(offset);
    RTLOG_INFO("[horloge] ecart {} s relu depuis {}", offset / 10000000, OffsetPath().string());
  }
}
}  // namespace dash::clock

RT_HOOK_RAW(__imp__NtSetSystemTime) {
  using runtime::chrono::Clock;
  if (ctx.r4.u32) RT_STORE_U64(ctx.r4.u32, Clock::QueryGuestSystemTime());
  if (!dash::clock::t_user_sets_clock || !ctx.r3.u32) {
    ctx.r3.u64 = 0xC0000061;  // STATUS_PRIVILEGE_NOT_HELD, comme le runtime
    return;
  }
  const int64_t offset = int64_t(RT_LOAD_U64(ctx.r3.u32) - Clock::QueryHostSystemTime());
  dash::clock::Shift(offset);
  dash::clock::Save(offset);
  ctx.r3.u64 = 0;
}

extern "C" void __imp__sub_92260648(PPCContext& __restrict, uint8_t*);
RT_HOOK_RAW(sub_92260648) {
  using namespace dash::clock;
  if (RT_LOAD_U16(kMaxYearAddress) == kOriginalMaxYear) RT_STORE_U16(kMaxYearAddress, kMaxYear);
  __imp__sub_92260648(ctx, base);
}

extern "C" void __imp__sub_922607B8(PPCContext& __restrict, uint8_t*);
RT_HOOK_RAW(sub_922607B8) {
  dash::clock::t_user_sets_clock = true;
  __imp__sub_922607B8(ctx, base);
  dash::clock::t_user_sets_clock = false;
}
