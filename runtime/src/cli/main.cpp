/**
 * @file        runtime/main.cpp
 * @brief       Runtime CLI tool entry point
 *
 * @copyright   Copyright (c) 2026 Tom Clay
 * @license     BSD 3-Clause License
 */

#include "cli_utils.h"
#include "commands/codegen_command.h"
#include "commands/init_command.h"
#include "commands/test_recompiler.h"
#include "ui/ui.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <string>

#include <CLI/CLI.hpp>
#include <fmt/format.h>

#include <runtime/cvar.h>
#include <runtime/kernel/init.h>
#include <runtime/cvar_cli.h>
#include <runtime/logging.h>
#include <runtime/platform/console.h>
#include <runtime/platform/env.h>
#include <runtime/result.h>
#include <runtime/runtime.h>
#include <runtime/version.h>

namespace {

std::string TitleString() {
  return fmt::format("Runtime v{} - Xbox 360 Recompilation Toolkit", RUNTIME_VERSION_STRING);
}

bool IsStderrTty() {
  return runtime::platform::console::is_tty(stderr);
}

bool ColorEnabled(bool tty) {
  auto nc = runtime::platform::env::get("NO_COLOR");
  if (nc.has_value() && !nc->empty()) {
    return false;
  }
  return tty;
}

void ConfigureLogging(const std::string& level, const std::string& log_file, bool verbose) {
  auto config = runtime::BuildLogConfig(verbose ? "trace" : level, {});
  config.log_file = log_file;
  config.log_to_console = true;
  runtime::ApplyLogCvarOverrides(config);
  runtime::InitLogging(config);
  runtime::RegisterLogLevelCallback();
}

}  // namespace

int main(int argc, char** argv) {
  CLI::App app{TitleString(), "runtime"};
  app.set_version_flag("--version", RUNTIME_VERSION_STRING);
  app.require_subcommand(1);
  // Lets cvar overrides be spelled after the subcommand name.
  app.fallthrough();

  runtime::cli::CliContext ctx;
  std::string log_level = "info";
  std::string log_file;
  bool verbose = false;
  bool force = false;

  app.add_option("--log-level", log_level, "Log level (trace, debug, info, warn, error)")
      ->type_name("LEVEL");
  app.add_option("--log-file", log_file, "Append diagnostics to file")->type_name("PATH");
  app.add_flag("-v,--verbose", verbose, "Equivalent to --log-level=trace");
  app.add_flag("-f,--force", force, "Skip confirmations and proceed");

  runtime::InitLoggingEarly();
  runtime::cvar::ApplyEnvironment();

  runtime::cli::DeferredAction pending;
  runtime::cli::RegisterCodegen(app, ctx, pending);
  runtime::cli::RegisterInit(app, ctx, pending);
  runtime::cli::RegisterRecompileTests(app, ctx, pending);

  std::string dump_xex_path;
  std::string dump_output_dir;
  auto* dump_xex =
      app.add_subcommand("dump-xex", "Load, decrypt/decompress and dump a XEX image");
  dump_xex->add_option("xex", dump_xex_path, "Path to the XEX file")->required();
  dump_xex->add_option("output", dump_output_dir, "Directory for decoded image dumps")->required();
  dump_xex->callback([&] {
    pending = [&]() -> runtime::Result<void> {
      namespace fs = std::filesystem;
      std::error_code ec;
      fs::path xex_path = fs::weakly_canonical(fs::absolute(dump_xex_path), ec);
      if (ec || !fs::is_regular_file(xex_path)) {
        return runtime::Err<void>(runtime::ErrorCategory::IO,
                              fmt::format("XEX file not found: {}", dump_xex_path));
      }
      fs::path output_dir = fs::weakly_canonical(fs::absolute(dump_output_dir), ec);
      if (ec) {
        output_dir = fs::absolute(dump_output_dir);
      }

#ifdef _WIN32
      _putenv_s("RUNTIME_DUMP_XEX_IMAGE_DIR", output_dir.string().c_str());
#else
      setenv("RUNTIME_DUMP_XEX_IMAGE_DIR", output_dir.string().c_str(), 1);
#endif

      runtime::Runtime runtime(xex_path.parent_path(), {}, {}, output_dir);
      runtime::X_STATUS status = runtime.Setup(runtime::RuntimeConfig{
          .kernel_init = runtime::kernel::InitializeKernel,
          .tool_mode = true,
      });
      if (status != 0) {
        return runtime::Err<void>(runtime::ErrorCategory::IO,
                              fmt::format("Failed to initialize runtime: {:#x}", status));
      }

      const std::string guest_path = "game:\\" + xex_path.filename().string();
      status = runtime.LoadXexImage(guest_path);
      runtime.Shutdown();
      if (status != 0) {
        return runtime::Err<void>(runtime::ErrorCategory::IO,
                              fmt::format("Failed to load XEX image: {:#x}", status));
      }
      return runtime::Ok();
    };
  });

  runtime::cvar::RegisterCliOptions(app);

  CLI11_PARSE(app, argc, argv);

  // The registry also exposes log_level, so honor that spelling.
  if (runtime::cvar::GetFlagSource("log_level") == runtime::cvar::Source::kCommandLine) {
    log_level = runtime::cvar::GetFlagByName("log_level");
  }

  ConfigureLogging(log_level, log_file, verbose);
  ctx.verbose = verbose;
  ctx.overwrite_existing = force;
  ctx.generate_despite_errors = force;

  bool tty = IsStderrTty();
  runtime::ui::Init({.tty = tty, .color = ColorEnabled(tty)});
  runtime::ui::Banner(TitleString());

  auto start = std::chrono::steady_clock::now();
  runtime::Result<void> result = pending ? pending() : runtime::Ok();
  auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - start);

  int exit_code = 0;
  if (!result) {
    runtime::ui::FailureSummary(result.error().what(), elapsed);
    exit_code = result.error().category == runtime::ErrorCategory::UserAbort ? 2 : 1;
  } else {
    runtime::ui::DoneSummary(elapsed);
  }
  runtime::ui::Shutdown();
  return exit_code;
}
