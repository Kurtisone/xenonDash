/**
 * @file        codegen/register_liveness.h
 * @brief       Which condition/count/carry registers never cross a function boundary
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstddef>
#include <span>
#include <string>

#include <runtime/codegen/function_types.h>

namespace runtime::codegen {

class FunctionNode;

/// Registers that may live in C++ locals, and why the others may not.
struct RegisterLiveness {
  LocalizableRegisters localizable;
  /// One line per register kept in ctx (first function found), for the log.
  std::string kept;
};

/// cr0-cr7, ctr, xer and the lwarx reservation are volatile in the Xbox 360 ABI, but a
/// link-time-optimised caller may still read one a callee left, and a function cut in two at a tail
/// branch hands its own over. A register is localizable only when no emitted function reads it before
/// writing it, either from its entry or from the return of a call (unless the callee is a leaf that
/// never writes it: the value is then the caller's own). mfcr is not a read: it saves the whole CR
/// or extracts bits its own function has just set.
RegisterLiveness AnalyzeRegisterLiveness(const EmitContext& ctx,
                                         std::span<const FunctionNode* const> functions,
                                         size_t threads);

}  // namespace runtime::codegen
