// Reprise d'une fonction invitée après une exception (SEH, C++) : une seule exception hôte, levée quand le déroulement invité est
// fini (system/guest_exception.cpp), attrapée par la fonction recompilée propriétaire du cadre visé, qui saute à `ip`.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

struct PPCContext;

namespace runtime::ppc {

struct GuestUnwind {
  uint32_t frame;                             ///< r1 à l'entrée de la fonction visée (cadre « establisher »)
  uint32_t ip;                                ///< adresse invitée où reprendre
  std::shared_ptr<const PPCContext> context;  ///< registres à la reprise (alloué à part : PPCContext est aligné sur 64)

  /// Vrai si ce cadre est visé et si `ip` est un de ses points de reprise (un appel terminal partage le r1 d'entrée de son appelant).
  bool Targets(uint32_t entry_sp, const uint32_t* resume_points, size_t count) const noexcept;
  void Restore(PPCContext& ctx) const noexcept;
};

}  // namespace runtime::ppc

/// `blr` final de `_JumpToContinuation` (CRT) : r1 et les registres sont ceux du cadre visé, lr = adresse de reprise.
[[noreturn]] void rt_guest_resume(PPCContext& ctx, uint8_t* base);
