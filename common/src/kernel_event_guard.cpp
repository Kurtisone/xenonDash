// xenondash common - garde de KeResetEvent pour XAM recompilé (voir docs/xam_recompile.md, palier H).
//
// Le runtime associe à un KEVENT invité son objet natif par une signature écrite dans l'en-tête (wait_list_flink = 'REX\0',
// wait_list_blink = handle) ; XObject::GetNativeObject fait confiance à ce couple. XAM recompilé réutilise la mémoire
// de ses objets (tâches du fil de répartition, sub_81890650) sans passer par le noyau : l'en-tête peut contenir la
// signature d'un ancien objet dont le handle a été recyclé pour un objet d'un autre type ; le runtime convertit alors
// l'objet en XEvent et XEvent::Reset() déréférence un pointeur invalide (SIGSEGV, 1 démarrage sur 6).
// Ici : avant l'appel du runtime, un en-tête signé dont le handle ne désigne pas un événement est effacé (le runtime recrée alors
// l'objet natif depuis le type de l'en-tête), sous le verrou global du runtime pour ne pas courir avec GetNativeObject.

#include <atomic>
#include <cstdint>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/ppc/context.h>
#include <runtime/ppc/function.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xobject.h>
#include <runtime/thread.h>

#include "dash_xam_runtime.h"
#include "kernel_runtime_fn.h"

namespace {

void GuardEvent(const char* api, uint32_t ea, uint8_t* base) {
  if (!ea) return;
  auto* header = reinterpret_cast<runtime::system::X_DISPATCH_HEADER*>(base + ea);
  auto lock = runtime::thread::global_critical_region::AcquireDirect();
  if (static_cast<uint32_t>(header->wait_list_flink) != runtime::system::kXObjSignature) return;
  const uint32_t handle = header->wait_list_blink;
  auto object = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XObject>(handle);
  const bool is_event = object && object->type() == runtime::system::XObject::Type::Event;
  if (is_event) return;
  static std::atomic<int> n{0};
  if (n.fetch_add(1) < 10) {
    RTLOG_WARN("[kernel] {} : en-tête signé périmé en 0x{:08X} (handle 0x{:08X} {}), signature effacée", api, ea, handle,
                object ? "d'un autre type" : "absent de la table");
  }
  header->wait_list_flink = 0;
  header->wait_list_blink = 0;
}

}  // namespace

RT_HOOK_RAW(__imp__KeResetEvent) {
  static PPCFunc* fn = dash::RuntimeFunction("__imp__KeResetEvent");
  if (dash::xamrt::InXamImage(static_cast<uint32_t>(ctx.lr))) GuardEvent("KeResetEvent", ctx.r3.u32, base);
  fn(ctx, base);
}
