// xenondash common - objets du noyau définis par XAM (ObCreateObject, ObInsertObject) pour XAM recompilé.
//
// XAM déclare ses propres types d'objets (descripteur OBJECT_TYPE dans ses données, étiquette 'Nfto') et crée ses
// ordonnanceurs de tâches avec ObCreateObject / ObInsertObject (sub_8187D9A8, sub_818C3CD0, sub_818924D8, sub_81A56A38).
// Le runtime les laisse en stubs (r3 inchangé) : *objet n'est jamais écrit, la fonction de XAM renvoie un objet nul, et
// l'initialisation du sous-système d'audio de XAM échoue (E_FAIL de l'application 0xFD).
// Ici : ObCreateObject alloue le corps de l'objet (mémoire invitée du tas système, remise à zéro, précédée d'un
// en-tête de 16 octets : compte de pointeurs, compte de handles, type) ; ObInsertObject lui attribue un handle propre
// à ce fichier ; ObReferenceObjectByHandle et NtClose reconnaissent ces handles et passent les autres au runtime.
// Le compte de pointeurs de l'en-tête suit ObReferenceObject(ByHandle) / ObDereferenceObject, qui ne passent jamais au runtime
// pour ces corps. NtClose appelle la procédure de fermeture du type (OBJECT_TYPE +8), avec le compte de handles d'avant.
// Limites : le corps n'est jamais libéré et le destructeur du type n'est pas appelé.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <runtime/hook.h>
#include <runtime/logging.h>
#include <runtime/string/utf8.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/util/string_utils.h>
#include <runtime/system/xobject.h>
#include <runtime/system/xthread.h>
#include <runtime/thread.h>
#include <runtime/types.h>

#include "kernel_runtime_fn.h"

namespace {

constexpr uint32_t kHandleBase = 0xF9000000u;  // le runtime utilise 0xF8000000 + n
constexpr uint32_t kHeader = 16;

std::mutex g_mutex;
std::unordered_map<uint32_t, uint32_t> g_handle_to_body;  // handle -> adresse invitée du corps
std::unordered_set<uint32_t> g_bodies;                    // corps créés par ObCreateObject
std::atomic<uint32_t> g_next_handle{kHandleBase + 4};

uint32_t* Word(uint8_t* base, uint32_t guest) { return reinterpret_cast<uint32_t*>(base + guest); }

bool IsOurBody(uint32_t body) {
  std::lock_guard lock(g_mutex);
  return g_bodies.count(body) != 0;
}

// Compte de pointeurs de l'en-tête (corps - 16), comme celui du noyau de la console : +1 par référence, -1 par déréférence.
void AdjustPointerCount(uint8_t* base, uint32_t body, int delta) {
  std::lock_guard lock(g_mutex);
  uint32_t* w = Word(base, body - kHeader);
  const int32_t n = static_cast<int32_t>(__builtin_bswap32(*w)) + delta;
  *w = __builtin_bswap32(static_cast<uint32_t>(n < 0 ? 0 : n));
}

// Nouveau handle de ce fichier vers un corps ; le compte de handles de l'en-tête (corps - 12) suit, comme sur la console.
uint32_t NewHandle(uint8_t* base, uint32_t body) {
  const uint32_t handle = g_next_handle.fetch_add(4);
  std::lock_guard lock(g_mutex);
  g_handle_to_body[handle] = body;
  uint32_t* count = Word(base, body - kHeader + 4);
  *count = __builtin_bswap32(__builtin_bswap32(*count) + 1);
  return handle;
}

}  // namespace

// Corps d'objet invité sans type (compte de pointeurs 1), reconnu par ObDereferenceObject : \Device\MassN (kernel_usbmass.cpp).
uint32_t DashObNewBody(uint8_t* base, uint32_t size) {
  const uint32_t raw = RT_KERNEL_MEMORY()->SystemHeapAlloc(size + kHeader);
  if (!raw) return 0;
  std::memset(base + raw, 0, size + kHeader);
  *Word(base, raw) = __builtin_bswap32(1);
  const uint32_t body = raw + kHeader;
  std::lock_guard lock(g_mutex);
  g_bodies.insert(body);
  return body;
}

// ObCreateObject(type, attributs, tailleCorps, &objet)
RT_HOOK_RAW(__imp__ObCreateObject) {
  const uint32_t type = ctx.r3.u32, size = ctx.r5.u32, out = ctx.r6.u32;
  const uint32_t raw = RT_KERNEL_MEMORY()->SystemHeapAlloc(size + kHeader);
  if (!raw) {
    if (out) *Word(base, out) = 0;
    ctx.r3.u64 = 0xC0000017u;  // STATUS_NO_MEMORY
    return;
  }
  uint8_t* p = base + raw;
  for (uint32_t i = 0; i < size + kHeader; ++i) p[i] = 0;
  *Word(base, raw) = __builtin_bswap32(1);      // compte de pointeurs
  *Word(base, raw + 8) = __builtin_bswap32(type);
  const uint32_t body = raw + kHeader;
  {
    std::lock_guard lock(g_mutex);
    g_bodies.insert(body);
  }
  if (out) *Word(base, out) = __builtin_bswap32(body);
  ctx.r3.u64 = 0;
}

// ObInsertObject(objet, attributs, biaisPointeurs, &handle)
RT_HOOK_RAW(__imp__ObInsertObject) {
  const uint32_t body = ctx.r3.u32, out = ctx.r6.u32;
  const uint32_t handle = NewHandle(base, body);
  if (out) *Word(base, out) = __builtin_bswap32(handle);
  ctx.r3.u64 = 0;
}

// ObOpenObjectByPointer(objet, &handle) : dashnui (NuiImageStreamOpen, sub_9E6AB748) ouvre ses flux d'images ainsi, apres ObCreateObject.
// Le runtime ne connait pas ces corps : il rendait un handle (0xF80003FC) que son ObReferenceObjectByHandle refusait (0x80070006) et
// NuiImageStreamGetNextFrame echouait toujours. Un corps cree par ObCreateObject recoit ici un handle propre a ce fichier.
RT_HOOK_RAW(__imp__ObOpenObjectByPointer) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__ObOpenObjectByPointer");
  const uint32_t body = ctx.r3.u32, out = ctx.r4.u32;
  bool ours = false;
  {
    std::lock_guard lock(g_mutex);
    ours = g_bodies.count(body) != 0;
  }
  if (ours && out) {
    *Word(base, out) = __builtin_bswap32(NewHandle(base, body));
    ctx.r3.u64 = 0;
    return;
  }
  if (rt) rt(ctx, base);
}

// ObReferenceObjectByHandle(handle, type, &objet)
RT_HOOK_RAW(__imp__ObReferenceObjectByHandle) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__ObReferenceObjectByHandle");
  const uint32_t handle = ctx.r3.u32, out = ctx.r5.u32;
  if (handle >= kHandleBase + 4 && handle < kHandleBase + 0x01000000u) {
    uint32_t body = 0;
    {
      std::lock_guard lock(g_mutex);
      auto it = g_handle_to_body.find(handle);
      if (it != g_handle_to_body.end()) body = it->second;
    }
    if (body) {
      AdjustPointerCount(base, body, +1);  // libérée par l'ObDereferenceObject de l'appelant
      if (out) *Word(base, out) = __builtin_bswap32(body);
      ctx.r3.u64 = 0;
      return;
    }
  }
  rt(ctx, base);
}

// --- Attente sur un handle de ce fichier (NtWaitForSingleObjectEx, NtWaitForMultipleObjectsEx) -------------------------------
//
// Le noyau de la console attend l'objet « attendable » d'un corps : le champ DefaultObject du descripteur OBJECT_TYPE (+0x14)
// est soit un décalage dans le corps (valeur positive : l'objet de répartition est en corps + décalage), soit l'adresse d'un objet
// global (valeur négative, adresse noyau). Le runtime ne connaît pas ces handles : il rendait STATUS_INVALID_PARAMETER sans attendre.
// Constaté (gdb, 30/11) : Kinect Adventures! en mode titre attend son écouteur de notifications de XAM (XamNotifyCreateListener,
// sub_8187D9A8 : type 0x81BE1014 « Notf », DefaultObject = 0xC, événement dans le corps) et deux événements par
// NtWaitForMultipleObjectsEx(WaitAny) : 0xC000000D environ 2 700 fois par seconde, aucune notification lue.
namespace {

constexpr uint32_t kStatusInvalidHandle = 0xC0000008u;

// Adresse invitée de l'objet de répartition d'un handle de ce fichier ; 0 si le handle n'est pas d'ici.
uint32_t WaitableOf(uint8_t* base, uint32_t handle) {
  if (handle < kHandleBase + 4 || handle >= kHandleBase + 0x01000000u) return 0;
  uint32_t body = 0;
  {
    std::lock_guard lock(g_mutex);
    auto it = g_handle_to_body.find(handle);
    if (it != g_handle_to_body.end()) body = it->second;
  }
  if (!body) return 0;
  const uint32_t type = __builtin_bswap32(*Word(base, body - kHeader + 8));
  if (!type) return body;
  const uint32_t def = __builtin_bswap32(*Word(base, type + 0x14));
  return (def & 0x80000000u) ? def : body + def;
}

bool IsOurHandle(uint32_t handle) { return handle >= kHandleBase + 4 && handle < kHandleBase + 0x01000000u; }

runtime::system::object_ref<runtime::system::XObject> ObjectOf(uint8_t* base, uint32_t handle) {
  if (IsOurHandle(handle)) {
    const uint32_t ea = WaitableOf(base, handle);
    if (!ea) return nullptr;
    return runtime::system::XObject::GetNativeObject<runtime::system::XObject>(RT_KERNEL_STATE(), base + ea);
  }
  return RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XObject>(handle);
}

}  // namespace

// NtWaitForSingleObjectEx(handle, mode, alertable, délai*)
RT_HOOK_RAW(__imp__NtWaitForSingleObjectEx) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__NtWaitForSingleObjectEx");
  const uint32_t handle = ctx.r3.u32;
  if (!IsOurHandle(handle)) return rt(ctx, base);
  auto object = ObjectOf(base, handle);
  if (!object) {
    ctx.r3.u64 = kStatusInvalidHandle;
    return;
  }
  const uint32_t mode = ctx.r4.u32, alertable = ctx.r5.u32, tp = ctx.r6.u32;
  uint64_t timeout = tp ? __builtin_bswap64(*reinterpret_cast<uint64_t*>(base + tp)) : 0;
  const uint32_t r = object->Wait(3, mode, alertable, tp ? &timeout : nullptr);
  if (alertable && r == 0xC0u /* STATUS_USER_APC */) runtime::system::XThread::GetCurrentThread()->DeliverAPCs();
  ctx.r3.u64 = r;
}

// NtWaitForMultipleObjectsEx(nombre, handles*, type, mode, alertable, délai*)
RT_HOOK_RAW(__imp__NtWaitForMultipleObjectsEx) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__NtWaitForMultipleObjectsEx");
  const uint32_t count = ctx.r3.u32, handles = ctx.r4.u32;
  bool ours = false;
  for (uint32_t i = 0; i < count && i < 64 && handles; ++i) ours |= IsOurHandle(__builtin_bswap32(*Word(base, handles + 4 * i)));
  if (!ours) return rt(ctx, base);
  std::vector<runtime::system::object_ref<runtime::system::XObject>> objects;
  for (uint32_t i = 0; i < count; ++i) {
    auto o = ObjectOf(base, __builtin_bswap32(*Word(base, handles + 4 * i)));
    if (!o) {
      ctx.r3.u64 = 0xC000000Du;  // STATUS_INVALID_PARAMETER, comme le runtime
      return;
    }
    objects.push_back(std::move(o));
  }
  const uint32_t wait_type = ctx.r5.u32, mode = ctx.r6.u32, alertable = ctx.r7.u32, tp = ctx.r8.u32;
  uint64_t timeout = tp ? __builtin_bswap64(*reinterpret_cast<uint64_t*>(base + tp)) : 0;
  const uint32_t r = runtime::system::XObject::WaitMultiple(count, reinterpret_cast<runtime::system::XObject**>(objects.data()), wait_type, 6,
                                                        mode, alertable, tp ? &timeout : nullptr);
  if (alertable && r == 0xC0u) runtime::system::XThread::GetCurrentThread()->DeliverAPCs();
  ctx.r3.u64 = r;
}

// NtClose(handle). Un handle de ce fichier : la procédure de fermeture du type reçoit (corps, compte de handles avant la fermeture),
// 1 = dernier handle. Sans elle, le flux d'images de la NUI (type 'Nuio') restait « déjà ouvert » (0x83010003) après une première
// fermeture : Kinect Adventures! ferme puis rouvre les siens à chaque écran à boutons, et son curseur de main restait en (0,0).
RT_HOOK_RAW(__imp__NtClose) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__NtClose");
  const uint32_t handle = ctx.r3.u32;
  if (handle >= kHandleBase + 4 && handle < kHandleBase + 0x01000000u) {
    uint32_t body = 0, count = 0, close = 0;
    {
      std::lock_guard lock(g_mutex);
      if (auto it = g_handle_to_body.find(handle); it != g_handle_to_body.end()) {
        body = it->second;
        g_handle_to_body.erase(it);
        uint32_t* c = Word(base, body - kHeader + 4);
        count = __builtin_bswap32(*c);
        if (count) *c = __builtin_bswap32(count - 1);
        if (const uint32_t type = __builtin_bswap32(*Word(base, body - kHeader + 8))) close = __builtin_bswap32(*Word(base, type + 8));
      }
    }
    if (body) {
      if (PPCFunc* fn = close ? RT_KERNEL_STATE()->function_dispatcher()->GetFunction(close) : nullptr) {
        static std::atomic<uint32_t> last{0};
        if (last.exchange(close) != close)
          RTLOG_INFO("[kernel] NtClose(0x{:08X}) : fermeture de l'objet 0x{:08X} (procédure 0x{:08X}, {} handle(s))", handle, body, close, count);
        PPCContext call = ctx;
        call.r1.u64 = static_cast<uint32_t>(call.r1.u64) - 0x100;
        call.r3.u64 = body;
        call.r4.u64 = count;
        fn(call, base);
      }
      ctx.r3.u64 = 0;
      return;
    }
  }
  rt(ctx, base);
}

// ObReferenceObject(objet) : le runtime en fait un stub, alors que ObDereferenceObject libère bien un handle (ReleaseHandle).
// XAM recompilé appelle ObReferenceObject sur des objets qu'il garde (fils, événements) puis ObDereferenceObject à la fin :
// sans le +1, le compte de handles tombe à zéro trop tôt, l'objet natif est détruit et un fil encore en cours de démarrage
// lit son XThread libéré (SIGSEGV dans XThread::Create()::$_0 sur `thread_->set_name`, 1 démarrage sur 6, gdb).
// Ici : un objet déjà associé à un objet natif (en-tête signé par le runtime) reçoit RetainHandle ; les corps de ce fichier
// et les mémoires sans objet natif sont laissés tels quels.
RT_HOOK_RAW(__imp__ObReferenceObject) {
  const uint32_t ea = ctx.r3.u32;
  if (!ea) return;
  if (IsOurBody(ea)) {
    AdjustPointerCount(base, ea, +1);
    return;
  }
  auto* header = reinterpret_cast<runtime::system::X_DISPATCH_HEADER*>(base + ea);
  auto lock = runtime::thread::global_critical_region::AcquireDirect();
  if (static_cast<uint32_t>(header->wait_list_flink) != runtime::system::kXObjSignature) return;
  auto object = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XObject>(header->wait_list_blink);
  if (object && object->guest_object() == ea) object->RetainHandle();  // en-tête périmé : voir ObDereferenceObject
}

// ExCreateThread avec le drapeau 0x80 : la console rend le POINTEUR de l'objet fil (et non un handle) avec une référence
// que l'appelant libère par ObDereferenceObject. Le runtime ne prend pas cette référence : l'ObDereferenceObject de XAM
// libère alors l'auto-référence du fil (RetainHandle dans XThread::Create), l'XThread est détruit pendant que son fil hôte
// démarre ou se termine (SIGSEGV dans XThread::Create()::$_0 sur `thread_` nul, ou dans Thread::Exit ; 1 démarrage sur 6).
// Ici : après l'appel du runtime, une référence de handle supplémentaire est prise pour ce cas.
namespace {
// La référence en plus d'un fil est rendue une fois son fil hôte terminé et joint (plus rien ne s'exécute dessus) : sans
// cela chaque fil gardait à vie son XThread, ses pages invitées (TLS, PCR, KTHREAD) et sa pile hôte de 16 Mio. Les
// derniers créés sont gardés, pour le code invité qui tient encore le pointeur d'un fil tout juste fini.
void ReapThreads(runtime::system::XThread* created) {
  constexpr size_t kKept = 32;
  static std::mutex mutex;
  static std::deque<runtime::system::XThread*> threads;
  std::vector<runtime::system::XThread*> finished;
  {
    std::lock_guard<std::mutex> lock(mutex);
    threads.push_back(created);
    // Deux candidats par création : la file décroît même après une rafale.
    for (int i = 0; i < 2 && threads.size() > kKept; ++i) {
      auto* thread = threads.front();
      threads.pop_front();
      auto* host = thread->thread();
      if (host && runtime::thread::Wait(host, false, std::chrono::milliseconds(0)) == runtime::thread::WaitResult::kSuccess)
        finished.push_back(thread);
      else
        threads.push_back(thread);  // vit encore : revu plus tard
    }
  }
  for (auto* thread : finished) thread->Release();
}
}  // namespace

RT_HOOK_RAW(__imp__ExCreateThread) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__ExCreateThread");
  const uint32_t handle_ptr = ctx.r3.u32, flags = ctx.r9.u32;  // 7e argument : r9
  rt(ctx, base);
  if (ctx.r3.u32 != 0 || !handle_ptr) return;
  const uint32_t out = __builtin_bswap32(*reinterpret_cast<uint32_t*>(base + handle_ptr));
  runtime::system::object_ref<runtime::system::XObject> object;
  if (flags & 0x80) {
    object = runtime::system::XObject::GetNativeObject<runtime::system::XObject>(RT_KERNEL_STATE(), base + out);
  } else {
    object = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XObject>(out);
  }
  if (!object) return;
  if (flags & 0x80) object->RetainHandle();
  // XThread::Exit du runtime libère le dernier handle puis appelle Thread::Exit sur le PosixThread que ~XThread vient de
  // supprimer (use-after-free constaté par gdb : ~XThread dans XThread::Exit), et un NtClose du créateur avant le
  // démarrage du fil hôte le prive de son XThread. Un compte de pointeurs en plus évite les deux.
  object->Retain();
  ReapThreads(static_cast<runtime::system::XThread*>(object.get()));
}

// ObDereferenceObject(objet) : un fil qui se libère lui-même (code de démarrage/sortie de fil du Dashboard et de XAM, appelé
// juste avant ExTerminateThread) libérerait une seconde fois l'auto-référence que XThread::Exit du runtime libère déjà :
// l'XThread est détruit pendant que son fil hôte démarre ou sort (SIGSEGV sporadique, 1 démarrage sur 6, constaté par gdb :
// `thread_` nul dans XThread::Create()::$_0, ou Thread::Exit). Un fil qui déréférence son propre objet est ignoré.
RT_HOOK_RAW(__imp__ObDereferenceObject) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__ObDereferenceObject");
  const uint32_t ea = ctx.r3.u32;
  // Corps créé par ObCreateObject (objets de XAM et de dashnui : pools d'images à événement intégré) : inconnu du runtime, qui
  // détruisait à chaque appel l'événement du pool et libérait son handle (repris ensuite par un fichier : KeSetEvent ->
  // XEvent::Set sur un HostPathFile, SIGSEGV mesuré 5 sur 5 en premier usage Kinect ; dash.xex déréférence ces corps ~200 fois
  // par seconde, chaque fois après ObReferenceObjectByHandle). Ici seul le compte de pointeurs de l'en-tête est décrémenté.
  if (ea && IsOurBody(ea)) {
    AdjustPointerCount(base, ea, -1);
    ctx.r3.u64 = 0;
    return;
  }
  if (ea && ea != 0xDEADF00D) {
    if (auto* self = runtime::system::XThread::GetCurrentThread(); self && self->guest_object() == ea) {
      static std::atomic<int> n{0};
      if (n.fetch_add(1) < 3)
        RTLOG_INFO("[kernel] ObDereferenceObject(0x{:08X}) par le fil lui-même (lr=0x{:08X}) : ignoré", ea,
                    static_cast<uint32_t>(ctx.lr));
      ctx.r3.u64 = 0;
      return;
    }
    // En-tête périmé : la mémoire invitée d'un objet natif libéré garde la signature du runtime (kXObjSignature) et son
    // ancien handle ; XAM la réutilise pour un objet initialisé sans appel au noyau (KeInitialize* en ligne). Le handle,
    // lui, a pu être réattribué entre-temps : le runtime libérait alors le handle d'un AUTRE objet. Constaté le 2026-11-22 :
    // ObDereferenceObject(0x30199010) depuis lr=0x818C3F2C libérait le handle du module hud.xex (son LDR garde le handle),
    // repris aussitôt par un événement : XexGetModuleSection(hud) -> STATUS_INVALID_HANDLE, toute ressource
    // section://@0,hud# en E_FAIL (table de chaînes, GuideMain.xur) et le Guide se refermait (2 démarrages sur 5).
    // Un objet atteint par l'en-tête doit avoir CE pointeur natif ; sinon l'en-tête est périmé et rien n'est libéré.
    auto* hd = reinterpret_cast<runtime::system::X_DISPATCH_HEADER*>(base + ea);
    if (static_cast<uint32_t>(hd->wait_list_flink) == runtime::system::kXObjSignature) {
      const uint32_t handle = hd->wait_list_blink;
      auto o = RT_KERNEL_OBJECTS()->LookupObject<runtime::system::XObject>(handle);
      if (o && o->guest_object() != ea) {
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 8)
          RTLOG_WARN("[kernel] ObDereferenceObject(0x{:08X}) : en-tête périmé (handle 0x{:08X} = objet de type {} "
                      "en 0x{:08X}) depuis lr=0x{:08X} : ignoré",
                      ea, handle, static_cast<uint32_t>(o->type()), o->guest_object(), static_cast<uint32_t>(ctx.lr));
        ctx.r3.u64 = 0;
        return;
      }
    }
  }
  rt(ctx, base);
}

// --- Liens symboliques de XAM (\System??\__tmp0000000B: -> \Device\Harddisk0\Partition1\) ------------------------------------
//
// XAM monte ses périphériques de contenu sous un nom temporaire `\System??\__tmpXXXXXXXX:` (espace de noms DOS du processus
// système) puis ouvre `__tmpXXXXXXXX:\Content\...` sans préfixe. Le runtime retire seulement `\??\` : le lien était enregistré
// sous `\System??\__tmp...:`, jamais retrouvé (« VFS: '__tmp0000000B:\' -> [no device] »), et la création d'un profil
// échouait en ERROR_FILE_NOT_FOUND (palier N4). Ici : `\System??\` et `\??\` sont retirés à la création et à la suppression.
namespace {

std::string SymlinkName(uint8_t* base, uint32_t ansi_ptr, bool strip_prefix) {
  std::string s(runtime::system::util::TranslateAnsiStringAddress(RT_KERNEL_MEMORY(), ansi_ptr));
  s = runtime::string::trim_string(s);
  if (strip_prefix) {
    for (const char* prefix : {"\\System??\\", "\\??\\"}) {
      const size_t n = std::strlen(prefix);
      if (s.size() >= n && runtime::string::utf8_starts_with_case(s, prefix)) {
        s.erase(0, n);
        break;
      }
    }
  }
  (void)base;
  return runtime::string::utf8_canonicalize_guest_path(s);
}

}  // namespace

RT_HOOK_RAW(__imp__ObCreateSymbolicLink) {
  const std::string path = SymlinkName(base, ctx.r3.u32, true), target = SymlinkName(base, ctx.r4.u32, false);
  ctx.r3.u64 = RT_KERNEL_FS()->RegisterSymbolicLink(path, target) ? 0u : 0xC0000001u;  // STATUS_UNSUCCESSFUL
}

RT_HOOK_RAW(__imp__ObDeleteSymbolicLink) {
  const std::string path = SymlinkName(base, ctx.r3.u32, true);
  ctx.r3.u64 = RT_KERNEL_FS()->UnregisterSymbolicLink(path) ? 0u : 0xC0000001u;
}

// ObTranslateSymbolicLink(OBJECT_ATTRIBUTES* nom, ANSI_STRING* résultat) : nom d'un lien (ou d'un chemin qui commence par un lien)
// -> chemin réel. Le runtime en fait un stub : XAM (sub_8185DD80) obtenait un chemin vide et ouvrait '' pour créer son paquet.
RT_HOOK_RAW(__imp__ObTranslateSymbolicLink) {
  constexpr uint32_t kStatusNameNotFound = 0xC0000034u, kStatusBufferTooSmall = 0xC0000023u;
  const uint32_t attrs = ctx.r3.u32, out = ctx.r4.u32;
  if (!attrs || !out) {
    ctx.r3.u64 = 0xC000000Du;  // STATUS_INVALID_PARAMETER
    return;
  }
  const std::string path = SymlinkName(base, __builtin_bswap32(*Word(base, attrs + 4)), true);
  // Le lien est le préfixe « <nom>: » (les noms de montage de XAM : __tmp0000000B:, _rand...:, ...) ; le reste est conservé.
  // Un chemin absolu (« \Device\... ») sans lien est déjà réel : renvoyé tel quel.
  std::string resolved, target;
  const size_t colon = path.find(':');
  if (colon != std::string::npos && path.find('\\') > colon) {
    if (!RT_KERNEL_FS()->FindSymbolicLink(path.substr(0, colon + 1), target)) {
      ctx.r3.u64 = kStatusNameNotFound;
      return;
    }
    resolved = target + path.substr(colon + 1);
  } else if (!path.empty() && path[0] == '\\') {
    resolved = path;
  } else {
    ctx.r3.u64 = kStatusNameNotFound;
    return;
  }
  const uint16_t max = __builtin_bswap16(*reinterpret_cast<uint16_t*>(base + out + 2));
  const uint32_t buf = __builtin_bswap32(*Word(base, out + 4));
  if (resolved.size() > max) {
    ctx.r3.u64 = kStatusBufferTooSmall;
    return;
  }
  std::memcpy(base + buf, resolved.data(), resolved.size());
  *reinterpret_cast<uint16_t*>(base + out) = __builtin_bswap16(static_cast<uint16_t>(resolved.size()));
  ctx.r3.u64 = 0;
}

// NtOpenSymbolicLinkObject(&handle, OBJECT_ATTRIBUTES*) : XAM interroge ses liens sous la forme `\System??\<nom>:` ; le runtime ne
// retire que `\??\` après avoir refusé tout chemin qui contient un `?` (« objet invalide », 0xC0000033 : XAM ne retrouvait pas le
// périphérique de son conteneur et ne le fermait jamais : l'en-tête du paquet n'était ni écrit ni signé). Le nom est réécrit sans
// préfixe (`<nom>:`, comme l'enregistre ObCreateSymbolicLink ci-dessus ; copie sous le pointeur de pile de l'appelant) avant le
// traitement du runtime.
RT_HOOK_RAW(__imp__NtOpenSymbolicLinkObject) {
  static PPCFunc* rt = dash::RuntimeFunction("__imp__NtOpenSymbolicLinkObject");
  const uint32_t attrs = ctx.r4.u32;
  if (attrs) {
    const uint32_t name_ptr = __builtin_bswap32(*Word(base, attrs + 4));
    const std::string name(runtime::system::util::TranslateAnsiStringAddress(RT_KERNEL_MEMORY(), name_ptr));
    constexpr char kPrefix[] = "\\System??\\";
    if (name.size() > sizeof(kPrefix) - 1 && runtime::string::utf8_starts_with_case(name, kPrefix)) {
      const std::string fixed = name.substr(sizeof(kPrefix) - 1);
      const uint32_t tmp = (ctx.r1.u32 - 0x400u) & ~0xFu;
      uint8_t* t = base + tmp;
      *reinterpret_cast<uint16_t*>(t) = __builtin_bswap16(static_cast<uint16_t>(fixed.size()));
      *reinterpret_cast<uint16_t*>(t + 2) = __builtin_bswap16(static_cast<uint16_t>(fixed.size() + 1));
      *Word(base, tmp + 4) = __builtin_bswap32(tmp + 16);
      std::memcpy(t + 16, fixed.c_str(), fixed.size() + 1);
      *Word(base, attrs + 4) = __builtin_bswap32(tmp);
    }
  }
  rt(ctx, base);
}
