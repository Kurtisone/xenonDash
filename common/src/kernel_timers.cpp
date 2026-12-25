// xenondash common - minuteries du noyau (KeInitializeTimerEx, KeSetTimerEx, KeCancelTimer) pour XAM recompilé.
//
// Le runtime implémente les minuteries par handle (NtCreateTimer, NtSetTimerEx), mais :
// - KeSetTimerEx et KeCancelTimer sont des stubs (r3 inchangé) ;
// - KeInitializeTimerEx ne crée pas l'objet hôte, et XObject::GetNativeObject refuse les objets de type 8/9
//   (minuterie dans la mémoire invitée) : KeWaitForMultipleObjects renvoie alors STATUS_INVALID_PARAMETER.
// Le fil de répartition des tâches de XAM (sub_81890DE8) attend une minuterie et un sémaphore avec
// KeWaitForMultipleObjects : il recevait 0xC000000D en boucle (100 % d'un cœur) et ne distribuait aucune tâche.
// Ici : l'objet hôte (XTimer) est créé à l'initialisation et rattaché à l'en-tête invité, comme le fait
// XObject::StashHandle (signature « REX\0 » dans wait_list_flink, handle dans wait_list_blink).
// DPC (KeSetTimerEx/KeSetTimer, 4e/3e argument) : à chaque échéance le DPC est mis en file (KeInsertQueueDpc du runtime : routine
// exécutée par le fil de répartition du noyau, avec la date système en arguments 1 et 2), comme le fait le noyau de la console.
// XTimer::SetTimer du runtime ne connaît que la routine APC de NtSetTimerEx : lui passer l'adresse du KDPC mettait une APC vers une
// structure de données sur le fil appelant, jamais exécutée. La minuterie périodique de 200 ms de la pile réseau de XAM
// (sub_819246F8 : KeSetTimerEx(xnet+0x28, -200 ms, 200, xnet+8)) ne battait donc pas : XNet restait dans son état 6 et
// XNetGetTitleXnAddr rendait « en attente » pour toujours (Kinect Adventures! boucle dessus avant son intro).

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>

#include <runtime/chrono/chrono.h>
#include <runtime/chrono/clock.h>
#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xtimer.h>
#include <runtime/thread.h>
#include <runtime/types.h>

#include <cstring>

#include "dash_title_swap.h"

extern "C" RT_FUNC(__imp__KeInsertQueueDpc);

namespace {

using runtime::system::X_DISPATCH_HEADER;
using runtime::system::X_KTIMER;
using runtime::system::XTimer;

X_KTIMER* TimerAt(uint8_t* base, uint32_t guest) { return reinterpret_cast<X_KTIMER*>(base + guest); }

// Minuteries hôtes des DPC, par KTIMER invité.
std::mutex g_dpc_mutex;
struct DpcTimer {
  std::unique_ptr<runtime::thread::Timer> timer;
  uint32_t dpc = 0;
};
std::map<uint32_t, DpcTimer> g_dpc_timers;

void QueueTimerDpc(uint8_t* base, uint32_t dpc) {
  const uint64_t now = runtime::chrono::Clock::QueryGuestSystemTime();
  auto c = std::make_unique<PPCContext>();
  c->r3.u64 = dpc;
  c->r4.u64 = static_cast<uint32_t>(now);
  c->r5.u64 = static_cast<uint32_t>(now >> 32);
  __imp__KeInsertQueueDpc(*c, base);
}

void CancelTimerDpc(uint32_t ktimer) {
  std::lock_guard<std::mutex> lock(g_dpc_mutex);
  auto it = g_dpc_timers.find(ktimer);
  if (it != g_dpc_timers.end()) it->second.timer->Cancel();
}

void ArmTimerDpc(uint8_t* base, uint32_t ktimer, int64_t due_time, uint32_t period_ms, uint32_t dpc) {
  using runtime::chrono::WinSystemClock;
  using runtime::chrono::XSystemClock;
  std::lock_guard<std::mutex> lock(g_dpc_mutex);
  auto& entry = g_dpc_timers[ktimer];
  entry.dpc = dpc;
  auto& timer = entry.timer;
  if (!timer) timer = runtime::thread::Timer::CreateSynchronizationTimer();
  timer->Cancel();
  WinSystemClock::time_point due_tp;
  if (due_time < 0)
    due_tp = std::chrono::clock_cast<WinSystemClock>(XSystemClock::now() + runtime::chrono::hundrednanoseconds(-due_time));
  else
    due_tp = std::chrono::clock_cast<WinSystemClock>(XSystemClock::from_file_time(due_time));
  auto fire = [base, dpc]() { QueueTimerDpc(base, dpc); };
  period_ms = runtime::chrono::Clock::ScaleGuestDurationMillis(period_ms);
  if (period_ms)
    timer->SetRepeatingAt(due_tp, std::chrono::milliseconds(period_ms), fire);
  else
    timer->SetOnceAt(due_tp, fire);
  static std::atomic<int> logged{0};
  if (logged.fetch_add(1) < 8)
    RTLOG_INFO("[timer] KTIMER 0x{:08X} : DPC 0x{:08X} (échéance {}, période {} ms)", ktimer, dpc, due_time, period_ms);
}

}  // namespace

namespace dash::timers {

// KeSetTimerEx / KeSetTimer : arme la minuterie invitée (objet attendable du runtime) et, si `dpc` est non nul, son DPC. Renvoie
// TRUE si la minuterie était déjà armée, FALSE sinon (ou si l'objet est inconnu).
uint32_t SetTimer(uint8_t* base, uint32_t ktimer, int64_t due_time, uint32_t period_ms, uint32_t dpc) {
  X_KTIMER* t = TimerAt(base, ktimer);
  auto timer = runtime::system::XObject::GetNativeObject<XTimer>(RT_KERNEL_STATE(), t, t->header.type);
  if (!timer) return 0;
  const uint8_t was_set = t->header.inserted;
  timer->Cancel();
  CancelTimerDpc(ktimer);
  timer->SetTimer(due_time, period_ms, 0, 0, false);
  t->dpc = dpc;
  t->period = period_ms;
  if (dpc) ArmTimerDpc(base, ktimer, due_time, period_ms, dpc);
  t->header.inserted = 1;
  return was_set ? 1 : 0;
}

// Bascule de titre : un DPC dont la routine (+0xC du KDPC) est dans le titre lirait et exécuterait une mémoire rendue.
void ReleaseTitleTimers(uint8_t* base, const dash::titleswap::Owned& owned) {
  std::lock_guard<std::mutex> lock(g_dpc_mutex);
  const size_t armed = g_dpc_timers.size();
  const size_t n = std::erase_if(g_dpc_timers, [&](auto& e) {
    uint32_t routine;
    std::memcpy(&routine, base + e.second.dpc + 0xC, 4);
    if (!owned(__builtin_bswap32(routine))) return false;
    e.second.timer->Cancel();
    return true;
  });
  RTLOG_INFO("[titre] minuteries à DPC du titre annulées : {} sur {}", n, armed);
}

}  // namespace dash::timers

// KeInitializeTimerEx(timer, type, processType) : type 0 = notification, 1 = synchronisation (en-tête type 8 ou 9).
RT_HOOK_RAW(__imp__KeInitializeTimerEx) {
  X_KTIMER* t = TimerAt(base, ctx.r3.u32);
  const uint32_t type = ctx.r4.u32 & 1;
  t->header.process_type = static_cast<uint8_t>(ctx.r5.u32 & 0xFF);
  t->header.inserted = 0;
  t->header.type = static_cast<uint8_t>(type + 8);
  t->header.signal_state = 0;
  t->due_time = 0;
  t->period = 0;
  auto timer = runtime::system::object_ref<XTimer>(new XTimer(RT_KERNEL_STATE()));
  timer->Initialize(type);
  t->header.wait_list_flink = runtime::system::kXObjSignature;
  t->header.wait_list_blink = timer->handle();
}

// KeSetTimerEx(timer, dueTime, period, dpc) : renvoie TRUE si la minuterie était déjà armée.
RT_HOOK_RAW(__imp__KeSetTimerEx) {
  ctx.r3.u64 = dash::timers::SetTimer(base, ctx.r3.u32, static_cast<int64_t>(ctx.r4.s64), ctx.r5.u32, ctx.r6.u32);
}

// KeCancelTimer(timer) : renvoie TRUE si la minuterie était armée.
RT_HOOK_RAW(__imp__KeCancelTimer) {
  X_KTIMER* t = TimerAt(base, ctx.r3.u32);
  auto timer = runtime::system::XObject::GetNativeObject<XTimer>(RT_KERNEL_STATE(), t, t->header.type);
  if (!timer) {
    ctx.r3.u64 = 0;
    return;
  }
  const uint8_t was_set = t->header.inserted;
  timer->Cancel();
  CancelTimerDpc(ctx.r3.u32);
  t->header.inserted = 0;
  ctx.r3.u64 = was_set ? 1 : 0;
}
