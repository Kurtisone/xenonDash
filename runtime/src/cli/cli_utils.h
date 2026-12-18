/**
 * @file        runtime/cli_utils.h
 * @brief       Shared types for runtime CLI subcommands
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#pragma once

#include <functional>

#include <runtime/result.h>

namespace runtime::cli {

struct CliContext {
  bool verbose = false;
  bool overwrite_existing = false;
  bool generate_despite_errors = false;
};

using DeferredAction = std::function<runtime::Result<void>()>;

}  // namespace runtime::cli
