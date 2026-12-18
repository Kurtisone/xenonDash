/**
 * @file        image_info.h
 * @brief       Image layout descriptor for recompiled binaries
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <runtime/types.h>

struct PPCFuncMapping;

namespace runtime::system {
class KernelState;
}

namespace runtime {

/**
 * Callback for registering recompiled modules with KernelState (multi-binary projects).
 */
using RegisterModulesFunc = void (*)(system::KernelState*);

struct PPCCodegenFlags {
  bool skip_lr = false;
  bool ctr_as_local = false;
  bool xer_as_local = false;
  bool reserved_as_local = false;
  bool skip_msr = false;
  bool cr_as_local = false;
  bool non_argument_as_local = false;
  bool non_volatile_as_local = false;
};

/// PPC image layout passed from the generated config header into RuntimeApp.
struct PPCImageInfo {
  u32 code_base;
  u32 code_size;
  u32 image_base;
  u32 image_size;
  const PPCFuncMapping* func_mappings;
  bool rtcrt_heap = false;  ///< Set by codegen when [rtcrt] has heap functions
  RegisterModulesFunc register_modules = nullptr;  ///< Set by codegen for multi-binary projects
  PPCCodegenFlags codegen_flags{};                 ///< Set by codegen from the config flags
  /// Base guest de la table de dispatch (0 = fin de l'image). Réglé par codegen (function_table_base).
  /// Ajouté en fin de structure pour ne pas décaler les champs existants.
  u32 table_base = 0;
};

}  // namespace runtime
