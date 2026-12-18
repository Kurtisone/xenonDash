/**
 * @file        ui/windowed_app_main_sdl.cpp
 * @brief       Entry point for windowed applications (SDL3 windowing)
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <runtime/exit_hooks.h>
#include <algorithm>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <vector>

#include <runtime/cvar.h>
#include <runtime/logging.h>
#include <runtime/platform.h>
#include <runtime/ui/windowed_app.h>
#include <runtime/ui/windowed_app_context_sdl.h>


#include <SDL3/SDL_hints.h>



namespace {


int RunWindowedApp(int argc, char** argv) {
  auto remaining = runtime::cvar::Init(argc, argv);
  runtime::cvar::ApplyEnvironment();
  runtime::InitLoggingEarly();


  int result;
  {
    runtime::ui::SDLWindowedAppContext app_context;
    if (!app_context.Initialize()) {
      return EXIT_FAILURE;
    }


    std::unique_ptr<runtime::ui::WindowedApp> app = runtime::ui::GetWindowedAppCreator()(app_context);

    // Match remaining positional args to the app's expected options.
    const auto& option_names = app->GetPositionalOptions();
    std::map<std::string, std::string> parsed;
    size_t count = std::min(remaining.size(), option_names.size());
    for (size_t i = 0; i < count; ++i) {
      parsed[option_names[i]] = remaining[i];
    }
    app->SetParsedArguments(std::move(parsed));

    result = app->OnInitialize() ? app_context.RunMainMessageLoop() : EXIT_FAILURE;

    app->InvokeOnDestroy();
  }


  return result;
}


}  // namespace


int main(int argc, char* argv[]) {
  int result = RunWindowedApp(argc, argv);
  runtime::RunExitHooks();  // une seule fois (deja faites si la fenetre a ete fermee)
  // Guest threads that could not be stopped may still be running; global
  // static destruction under them can turn a clean quit into an abort or a
  // nonzero exit status. Flush the logs and end the process here.
  runtime::FlushLogging();
  std::_Exit(result);
}

