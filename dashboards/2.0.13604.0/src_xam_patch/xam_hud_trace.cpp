// Diagnostic de la boucle d'image du HUD de XAM (Guide invisible, docs/REPRISE.md) : journalise l'entrée de l'initialisation
// et de la boucle du HUD, et le retour du portier sub_818B5028 (ObCreateSymbolicLink). Actif seulement avec
// DASH_HUD_LOOP_TRACE=1 ; ne modifie ni les arguments ni les résultats (chaque fonction appelle son original).
// Même mécanisme que xam_input_patch.cpp : définition forte de sub_<adresse> qui appelle __imp__sub_<adresse>.

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string_view>

#include <rex/ppc/context.h>
#include <rex/ppc/func.h>
#include <rex/system/kernel_state.h>

// Exécutable (common/src/dash_xam_redirect.cpp).
namespace dash::xamredir {
void NoteBootErrorBox();
}

namespace {
bool LoopTraceOn() {
  static const bool on = std::getenv("DASH_HUD_LOOP_TRACE") != nullptr;
  return on;
}

// Champ de garde de la boucle d'image (sub_818A2500 lit 0x81BFCB8C = base 0x81BFCAE8 + 164). Journalise sa valeur.
uint32_t GuardField() {
  auto* p = reinterpret_cast<const uint32_t*>(REX_KERNEL_MEMORY()->virtual_membase() + 0x81BFCB8Cu);
  return __builtin_bswap32(*p);
}
}  // namespace

extern "C" void __imp__sub_81872230(PPCContext& __restrict, uint8_t*);
extern "C" void sub_81872230(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_81872230 lr={:08X} r3={:08X}", (uint32_t)ctx.lr, ctx.r3.u32);
  __imp__sub_81872230(ctx, base);
}

extern "C" void __imp__sub_81872460(PPCContext& __restrict, uint8_t*);
extern "C" void sub_81872460(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_81872460 lr={:08X} r3={:08X}", (uint32_t)ctx.lr, ctx.r3.u32);
  __imp__sub_81872460(ctx, base);
}

extern "C" void __imp__sub_81891BA8(PPCContext& __restrict, uint8_t*);
extern "C" void sub_81891BA8(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_81891BA8 lr={:08X} r3={:08X} r4={:08X}", (uint32_t)ctx.lr, ctx.r3.u32, ctx.r4.u32);
  __imp__sub_81891BA8(ctx, base);
}

extern "C" void __imp__sub_818A2F90(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818A2F90(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_818A2F90 lr={:08X} r3={:08X}", (uint32_t)ctx.lr, ctx.r3.u32);
  __imp__sub_818A2F90(ctx, base);
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] retour sub_818A2F90 garde={:08X}", GuardField());
}

extern "C" void __imp__sub_818A2500(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818A2500(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_818A2500 lr={:08X} r3={:08X} garde={:08X}", (uint32_t)ctx.lr, ctx.r3.u32, GuardField());
  __imp__sub_818A2500(ctx, base);
}

extern "C" void __imp__sub_818A5A08(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818A5A08(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_818A5A08 lr={:08X} r3={:08X}", (uint32_t)ctx.lr, ctx.r3.u32);
  __imp__sub_818A5A08(ctx, base);
}

extern "C" void __imp__sub_818B5028(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818B5028(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree sub_818B5028 (portier) lr={:08X} r3={:08X}", (uint32_t)ctx.lr, ctx.r3.u32);
  __imp__sub_818B5028(ctx, base);
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] retour sub_818B5028 (portier) r3={:08X}", ctx.r3.u32);
}

// Boîte de démarrage « Game Error » : XAM envoie au boot le message 0x00020023 à l'application 254 (sub_818C1188 -> sub_8187BA98)
// dès que le bit 0x8 de XeKeysGetStatus est absent. Ce bit commande aussi la boucle d'image du HUD (sub_81872230, r28), qui doit
// donc rester ABSENT. On ne court-circuite que l'envoi du message : sub_818B58E8 (lecture du bit) n'est pas touché.
// MESURE (2026-11-21) : ce wrapper supprime bien le message, mais la boîte reste affichée : elle vient d'un autre appel
// (XamShowMessageBox, ordinal 745). Désactivé par défaut ; DASH_XAM_NO_BOOTBOX=1 l'active pour diagnostic.
extern "C" void __imp__sub_818C1188(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818C1188(PPCContext& __restrict ctx, uint8_t* base) {
  static const bool skip = [] {
    const char* e = std::getenv("DASH_XAM_NO_BOOTBOX");
    return e && e[0] == '1';
  }();
  if (skip) {
    if (LoopTraceOn()) REXLOG_INFO("[hudloop] message 0x00020023 (boîte de démarrage) non envoyé lr={:08X}", (uint32_t)ctx.lr);
    ctx.r3.u64 = 0;
    return;
  }
  __imp__sub_818C1188(ctx, base);
}

// Boîte de démarrage « Disque non reconnu » / « Unrecognized Disc » (parfois « Game Error »), sans rapport avec le lecteur.
// DumpGetRawDumpInfo (stub du runtime : r3 = adresse du tampon, donc non nul) annonce à XAM un vidage de plantage ; au
// démarrage son chargeur veut ProcessDump.Xex (sub_81877898, demande en r5 : chemin +1108, statut +44), sous \SystemRoot
// ou sous \Device\CdRom0\ProcessDump selon les démarrages. Il n'est nulle part, et sub_818765F8 le signale par cette
// boîte, que l'hôte masque et referme (NoteBootErrorBox). La supprimer à la source ne convient pas (mesures du 14/12) :
// répondre « aucun vidage » fait charger systemupdate.xex et dash.firstuse n'est plus lancé ; sans boîte, le premier Guide
// peut rester invisible (pile de scènes restée à 1).
namespace {
std::atomic<bool> g_dump_tool_missing{false};
}  // namespace

extern "C" void __imp__sub_81877898(PPCContext& __restrict, uint8_t*);
extern "C" void sub_81877898(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t req = ctx.r5.u32;
  const char* path = reinterpret_cast<const char*>(base + req + 1108);
  const bool dump_tool = std::string_view(path, strnlen(path, 256)).ends_with("\\ProcessDump.Xex");
  __imp__sub_81877898(ctx, base);
  if (dump_tool && static_cast<int32_t>(__builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + req + 44))) < 0)
    g_dump_tool_missing.store(true);
}

extern "C" void __imp__sub_818765F8(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818765F8(PPCContext& __restrict ctx, uint8_t* base) {
  if (g_dump_tool_missing.exchange(false)) dash::xamredir::NoteBootErrorBox();
  __imp__sub_818765F8(ctx, base);
}

// Corps de la boucle d'image du HUD (sub_818A2500) : une entree sans retour dans le journal pointe l'appel qui bloque.
#define HUDLOOP_TRACE_FN(NAME)                                                                             \
  extern "C" void __imp__##NAME(PPCContext& __restrict, uint8_t*);                                         \
  extern "C" void NAME(PPCContext& __restrict ctx, uint8_t* base) {                                        \
    if (LoopTraceOn()) REXLOG_INFO("[hudloop] entree " #NAME " lr={:08X} r3={:08X}", (uint32_t)ctx.lr, ctx.r3.u32); \
    __imp__##NAME(ctx, base);                                                                              \
    if (LoopTraceOn()) REXLOG_INFO("[hudloop] retour " #NAME " r3={:08X}", ctx.r3.u32);                     \
  }
HUDLOOP_TRACE_FN(sub_8186B940)
HUDLOOP_TRACE_FN(sub_8186F2F8)
HUDLOOP_TRACE_FN(sub_81894628)
HUDLOOP_TRACE_FN(sub_8189DAC8)
HUDLOOP_TRACE_FN(sub_81895170)


// Écrivain du champ de garde (+164 := 1) : sub_818A1DF8, sans appelant direct (appel indirect). Journalise ses prérequis.
extern "C" void __imp__sub_818A1DF8(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818A1DF8(PPCContext& __restrict ctx, uint8_t* base) {
  if (LoopTraceOn()) {
    auto rd = [](uint32_t off) {
      return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(REX_KERNEL_MEMORY()->virtual_membase() + 0x81BFCAE8u + off));
    };
    REXLOG_INFO("[hudloop] entree sub_818A1DF8 lr={:08X} +32={:08X} +20={:08X} +68={:08X}", (uint32_t)ctx.lr, rd(32), rd(20), rd(68));
  }
  __imp__sub_818A1DF8(ctx, base);
  if (LoopTraceOn()) REXLOG_INFO("[hudloop] retour sub_818A1DF8 garde={:08X}", GuardField());
}

// Garde de planification du module huduiskin (sub_818A2F90) : si l'un de ces deux appels renvoie un negatif, le fil
// sub_818A2C98 (chargement de huduiskin.xex) n'est jamais planifie. Trace de l'entree et du retour (r3).
HUDLOOP_TRACE_FN(sub_81891CA8)

// Planification du module huduiskin : sub_81891CF0 (planification du fil, cible 0x818A2C98) et le fil lui-meme sub_818A2C98
// (chargement de huduiskin.xex). Si sub_818A2C98 n'entre jamais, la planification ne l'a pas lancee.
HUDLOOP_TRACE_FN(sub_81891CF0)
HUDLOOP_TRACE_FN(sub_818A2C98)

// Garde du chargement de huduiskin (sub_818A2C98) : si sub_8189EBE0 renvoie un negatif, sub_8189CA48 (chargement) est sautee.
HUDLOOP_TRACE_FN(sub_8189EBE0)
HUDLOOP_TRACE_FN(sub_8189CA48)

// Gardes de sub_8189CA48 (chargement huduiskin, graphique) : sub_8194E200 puis sub_81949DE0 ; un negatif fait sortir la fonction.
HUDLOOP_TRACE_FN(sub_8194E200)
HUDLOOP_TRACE_FN(sub_81949DE0)

// Chaine du chargement de huduiskin (sub_818A2C98) : allocation sub_818BB140, puis sub_8186E020, puis sub_8187F8D8 (XexLoadImage suit).
HUDLOOP_TRACE_FN(sub_818BB140)
HUDLOOP_TRACE_FN(sub_8186E020)
HUDLOOP_TRACE_FN(sub_8187F8D8)

// Signal de fin de boot du systeme UI (hypothese) : message 0x80000012/0x80000011 traite par sub_81894D50, pose/retrait du bit
// +176 par sub_8189F050(1/0), ouverture de scene par sub_818A21B0. Journalise masque (+0), +164, +172, +176, +216 a chaque passage.
namespace {
void UiState(const char* tag, uint32_t r3) {
  auto rd = [](uint32_t off) {
    return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(REX_KERNEL_MEMORY()->virtual_membase() + 0x81BFCAE8u + off));
  };
  REXLOG_INFO("[hudloop] {} r3={:08X} masque={:08X} +164={:08X} +172={:08X} +176={:08X} +216={:08X}", tag, r3, rd(0), rd(164), rd(172), rd(176), rd(216));
}
}  // namespace
#define HUDLOOP_STATE_FN(NAME)                                                       \
  extern "C" void __imp__##NAME(PPCContext& __restrict, uint8_t*);                   \
  extern "C" void NAME(PPCContext& __restrict ctx, uint8_t* base) {                  \
    if (LoopTraceOn()) UiState("entree " #NAME, ctx.r3.u32);                         \
    __imp__##NAME(ctx, base);                                                        \
    if (LoopTraceOn()) UiState("retour " #NAME, ctx.r3.u32);                         \
  }
HUDLOOP_STATE_FN(sub_81894D50)
HUDLOOP_STATE_FN(sub_8189F050)
HUDLOOP_STATE_FN(sub_818A21B0)

// ---- Connexion des utilisateurs (DASH_LOGON_TRACE=1) : tâche de XamUserLogonEx et ses étapes, sans rien modifier ----
namespace {
bool LogonTraceOn() {
  static const bool on = std::getenv("DASH_LOGON_TRACE") != nullptr;
  return on;
}
uint32_t Rd32(uint8_t* base, uint32_t a) { return __builtin_bswap32(*reinterpret_cast<const uint32_t*>(base + a)); }
uint64_t Rd64(uint8_t* base, uint32_t a) { return __builtin_bswap64(*reinterpret_cast<const uint64_t*>(base + a)); }
}  // namespace

// Tâche de connexion (r3 = bloc de 0x868 octets : XUID demandés à +8, drapeaux à +0x848 ; par emplacement (pas 0x1A0) : compte
// fourni à +0x1B8, état à +0x1BC). Table des utilisateurs de XAM : 0x81BFD2B0 + 0x1A0 * index (état +0, XUID +0x3C).
extern "C" void __imp__sub_818B2BF8(PPCContext& __restrict, uint8_t*);
extern "C" void sub_818B2BF8(PPCContext& __restrict ctx, uint8_t* base) {
  const uint32_t blk = ctx.r3.u32;
  if (LogonTraceOn() && blk) {
    REXLOG_INFO("[logon] tâche : drapeaux {:08X} {:08X}", Rd32(base, blk + 0x848), Rd32(base, blk + 0x84C));
    for (uint32_t i = 0; i < 4; ++i)
      REXLOG_INFO("[logon]   demandé {} : XUID {:016X} compte fourni {} état {:08X} ; table : état {:08X} XUID {:016X}", i,
                  Rd64(base, blk + 8 + 8 * i), Rd32(base, blk + 0x1B8 + 0x1A0 * i), Rd32(base, blk + 0x1BC + 0x1A0 * i),
                  Rd32(base, 0x81BFD2B0u + 0x1A0 * i), Rd64(base, 0x81BFD2ECu + 0x1A0 * i));
  }
  __imp__sub_818B2BF8(ctx, base);
  if (LogonTraceOn()) REXLOG_INFO("[logon] tâche : retour {:08X}", ctx.r3.u32);
}

#define XD_LOGON_STEP(A, WHAT)                                                                                              \
  extern "C" void __imp__sub_##A(PPCContext& __restrict, uint8_t*);                                                       \
  extern "C" void sub_##A(PPCContext& __restrict ctx, uint8_t* base) {                                                    \
    const uint64_t a3 = ctx.r3.u64, a4 = ctx.r4.u64, a5 = ctx.r5.u64, a6 = ctx.r6.u64;                                     \
    const uint32_t lr = static_cast<uint32_t>(ctx.lr);                                                                     \
    __imp__sub_##A(ctx, base);                                                                                             \
    if (LogonTraceOn())                                                                                                    \
      REXLOG_INFO("[logon] " WHAT " sub_" #A "(r3={:X} r4={:X} r5={:X} r6={:X}) lr={:08X} -> {:08X}", a3, a4, a5, a6, lr, \
                  ctx.r3.u32);                                                                                             \
  }
XD_LOGON_STEP(818AF6E8, "XamProfileFindAccount")
XD_LOGON_STEP(818B2A98, "chargement du compte")
XD_LOGON_STEP(818AF360, "changement d'utilisateur")
XD_LOGON_STEP(818B0200, "application")
XD_LOGON_STEP(818B0590, "notification")
XD_LOGON_STEP(81A281E0, "étape réseau")
#undef XD_LOGON_STEP
