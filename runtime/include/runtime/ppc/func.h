/**
 * @file        ppc/func.h
 * @brief       Recompiled PPC function signature, mapping table, and definition macros
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Split out of runtime/ppc/context.h so callers that only need the
 *              PPCFunc type do not pull in PPCContext and its SIMD headers.
 */

#pragma once

#include <cstddef>
#include <cstdint>

//=============================================================================
// PPCFunc Type Definition
//=============================================================================
// Function signature for recompiled PPC functions.
// All recompiled functions take a context reference and memory base pointer.

// Forward declaration of the PPC execution context
struct PPCContext;

// Function signature for recompiled PPC functions
using PPCFunc = void(PPCContext& ctx, uint8_t* base);

namespace runtime::exec {
PPCFunc* ResolveIndirectFunction(uint32_t guest_address);
}  // namespace runtime::exec

/// Attente active (`db16cyc`) d'une boucle qui relit un état : `pause`, puis sommeils courts quand elle dure (> 0,1 ms) pour
/// rendre le cœur aux autres fils. Placée par le générateur (codegen/spin_loop.h) ; XD_SPIN_WAIT=0 : `pause` seul.
void rt_spin_wait() noexcept;

//=============================================================================
// PPC Function Macros
//=============================================================================

#define RT_JOIN(x, y) x##y
#define RT_XSTRINGIFY(x) #x
#define RT_STRINGIFY(x) RT_XSTRINGIFY(x)
// RT_FUNC is the bare signature; the declaring site supplies linkage, either
// by writing extern "C" itself or by using RT_EXTERN.
#define RT_FUNC(x) void x([[maybe_unused]] PPCContext& __restrict ctx, uint8_t* base)
#define RT_EXTERN(x) extern "C" RT_FUNC(x)

//=============================================================================
// Function Mapping
//=============================================================================

struct PPCFuncMapping {
  size_t guest;
  PPCFunc* host;
};

extern PPCFuncMapping PPCFuncMappings[];
