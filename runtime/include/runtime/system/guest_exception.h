/**
 * @file        system/guest_exception.h
 * @brief       Exceptions de l'invité (SEH, C++) : parcours de pile par `.pdata`, recherche puis déroulement, comme sur la console
 *
 * Les gestionnaires (`__CxxFrameHandler`, filtres, `__finally`, destructeurs) sont du code invité recompilé ; seuls le parcours, les
 * deux passes et `__C_specific_handler` sont ici. Structures invitées lues dans le CRT des jeux (KA 831A7BC0, 831AB24C, 831AB330).
 */
#pragma once

#include <cstdint>
#include <optional>

#include <runtime/ppc/context.h>
#include <runtime/types.h>

namespace runtime::memory {
class Memory;
}

namespace runtime::exec {
class FunctionDispatcher;
}

namespace runtime::system {

/// Trace laissée sur la pile invitée par tout appel hôte → invité, dans les 176 octets que FunctionDispatcher::Execute réserve : le
/// parcours y retrouve l'appelant. Sur la pile invitée et non par fil : juste aussi avec les fibres et longjmp.
struct GuestCallRecord {
  static constexpr uint32_t kMagic = 0x58444347;     // 'XDCG'
  static constexpr uint32_t kReturn = 0xBCBCBCBC;    // lr d'une fonction appelée par l'hôte
  static constexpr uint32_t kGap = 64 + 112;         // ôté de r1 avant l'appel
  static constexpr uint32_t kOffset = kGap - 0x20;   // depuis r1 pendant l'appel

  be<uint32_t> magic;
  be<uint32_t> caller_lr;
  be<uint32_t> caller_r1;
  be<uint32_t> context;      // CONTEXT invité de rechange, 0 = aucun
  be<uint32_t> active;       // 1 : le parcours reprend au cadre `context` (déroulement en cours ou cadres déjà déroulés)
  be<uint32_t> pc;           // avec `active` : adresse dans ce cadre
  be<uint32_t> first_scope;  // avec `active` : premier `__try` de la table encore à traiter
  be<uint32_t> target_ip;    // déroulement : adresse de reprise
};
static_assert(sizeof(GuestCallRecord) == 0x20);

struct GuestFunctionEntry {
  uint32_t entry;   // adresse invitée de l'élément `.pdata`
  uint32_t begin;
  uint32_t length;  // octets
  uint32_t prolog;  // octets
  bool has_handler;
};

/// Cadre décrit par VirtualUnwind.
struct GuestFrame {
  std::optional<GuestFunctionEntry> function;  // absent : fonction feuille
  uint32_t establisher = 0;                    // r1 à l'entrée
  uint32_t return_address = 0;
  PPCContext caller;                           // registres de l'appelant
};

class GuestExceptions {
 public:
  GuestExceptions(memory::Memory* memory, exec::FunctionDispatcher* dispatcher)
      : memory_(memory), dispatcher_(dispatcher) {}

  std::optional<GuestFunctionEntry> LookupFunction(uint32_t pc) const;
  /// `ctx` : registres dans la fonction, arrêtée à `pc`. Faux : pile incohérente.
  bool VirtualUnwind(uint32_t pc, const PPCContext& ctx, GuestFrame& out) const;

  /// Corps des exports noyau de même nom. `ctx` : registres à l'entrée de l'export (lr = retour dans l'invité).
  void RaiseException(PPCContext& ctx, uint32_t record);
  void Unwind(PPCContext& ctx, uint32_t target_frame, uint32_t target_ip, uint32_t record, uint64_t return_value);
  uint32_t CSpecificHandler(PPCContext& ctx, uint32_t record, uint32_t frame, uint32_t context, uint32_t dispatcher_context);

  /// CONTEXT invité (0xA40 octets) ↔ registres.
  void StoreContext(uint32_t address, const PPCContext& ctx, uint32_t iar) const;
  uint32_t LoadContext(uint32_t address, PPCContext& ctx) const;
  static constexpr uint32_t kContextSize = 0xA40;

  /// Tests : remplace l'arrêt du processus (doit lever une exception hôte).
  static void (*stop_hook)(const char* reason);

 private:
  struct Walker;
  template <typename T>
  T Load(uint32_t address) const;
  template <typename T>
  void Store(uint32_t address, T value) const;
  bool Readable(uint32_t address, uint32_t size) const;
  uint32_t Call(PPCContext& ctx, uint32_t function, uint32_t r3, uint32_t r4, uint32_t r5, uint32_t r6, uint32_t r12, uint32_t stack);
  [[noreturn]] void Stop(const PPCContext& ctx, uint32_t record, const char* reason) const;

  memory::Memory* memory_;
  exec::FunctionDispatcher* dispatcher_;
};

}  // namespace runtime::system
