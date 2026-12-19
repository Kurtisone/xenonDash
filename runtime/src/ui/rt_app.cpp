/**
 * @file        ui/rt_app.cpp
 * @brief       RuntimeApp implementation - compiled as part of the consumer executable
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <runtime/exit_hooks.h>
#include <runtime/rt_app.h>

#include <cstdlib>
#include <functional>
#include <string>

#include <runtime/assert.h>
#include <runtime/chrono/clock.h>
#include <runtime/cvar.h>
#include <runtime/ui/flags.h>
#include <runtime/kernel/crt/heap.h>
#include <runtime/filesystem.h>
#include <runtime/logging/sink.h>
#include <runtime/logging.h>
#include <runtime/platform.h>
#include <runtime/ui/overlay/achievement_toast.h>
#include <runtime/ui/overlay/achievements_overlay.h>
#include <runtime/ui/overlay/console_overlay.h>
#include <runtime/ui/overlay/debug_overlay.h>
#include <runtime/ui/overlay/fps_overlay.h>
#include <runtime/ui/overlay/quit_overlay.h>
#include <runtime/ui/overlay/settings_overlay.h>
#include <runtime/ui/overlay/simple_settings_overlay.h>
#include <runtime/audio/audio_system.h>
#include <runtime/audio/sdl/sdl_audio_system.h>
#include <runtime/input/input_system.h>
#include <runtime/kernel/init.h>
#include <runtime/string/numeric.h>
#include <runtime/system.h>
#include <runtime/system/achievement_manager.h>
#include <runtime/system/gpu_plugin.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>
#include <runtime/ui/graphics_provider.h>
#include <runtime/ui/keybinds.h>
#include <runtime/version.h>

#ifdef __GLIBC__
#include <gnu/libc-version.h>
#endif
#include <sys/stat.h>
#include <sys/utsname.h>

#include <unistd.h>

#include <fmt/format.h>
#include <imgui.h>
#include <toml++/toml.hpp>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

RTCVAR_DEFINE_STRING(gpu_plugin, "", "GPU",
                      "GPU emulation plugin to load at startup (e.g. 'xenos'); empty disables "
                      "GPU emulation")
    .lifecycle(runtime::cvar::Lifecycle::kInitOnly);

namespace runtime {

namespace {

// Changes one line of the config, keeping the player's comments and order
// (SaveConfigValues rewrites the file sorted, without them).
void SetConfigLine(const std::filesystem::path& path, std::string_view key, const std::string& value) {
  if (path.empty()) {
    return;
  }
  const std::string assignment = fmt::format("{} = {}", key, value);
  std::string text, line;
  bool replaced = false;
  {
    std::ifstream in(path);
    while (std::getline(in, line)) {
      const size_t equals = line.find_first_not_of(" \t", key.size());
      if (line.rfind(key, 0) == 0 && equals != std::string::npos && line[equals] == '=') {
        line = assignment;
        replaced = true;
      }
      text += line + '\n';
    }
  }
  if (!replaced) {
    text += assignment + '\n';
  }
  auto temporary = path;
  temporary += ".tmp";
  std::ofstream(temporary, std::ios::binary) << text;
  std::error_code error;
  std::filesystem::rename(temporary, path, error);
}

constexpr bool kBlockShaderStorageStartup =
    false;

std::string Trim(std::string value) {
  const auto first = value.find_first_not_of(" \t\r\n");
  if (first == std::string::npos) {
    return "";
  }
  const auto last = value.find_last_not_of(" \t\r\n");
  return value.substr(first, last - first + 1);
}

std::string UnquoteOsReleaseValue(std::string value) {
  value = Trim(std::move(value));
  if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
    std::string unquoted;
    unquoted.reserve(value.size() - 2);
    bool escaped = false;
    for (size_t i = 1; i + 1 < value.size(); ++i) {
      const char ch = value[i];
      if (escaped) {
        unquoted.push_back(ch);
        escaped = false;
      } else if (ch == '\\') {
        escaped = true;
      } else {
        unquoted.push_back(ch);
      }
    }
    return unquoted;
  }
  return value;
}

std::optional<std::string> ReadOsReleaseValue(std::string_view key) {
  std::ifstream file("/etc/os-release");
  std::string line;
  while (std::getline(file, line)) {
    const auto equals = line.find('=');
    if (equals == std::string::npos) {
      continue;
    }
    if (std::string_view(line.data(), equals) == key) {
      return UnquoteOsReleaseValue(line.substr(equals + 1));
    }
  }
  return std::nullopt;
}

std::string TruncateForLog(std::string value) {
  constexpr size_t kMaxLength = 512;
  if (value.size() <= kMaxLength) {
    return value;
  }
  value.resize(kMaxLength);
  value += "...";
  return value;
}

void LogEnvIfSet(const char* name) {
  const char* value = std::getenv(name);
  if (value && *value) {
    RTLOG_INFO("  {}={}", name, TruncateForLog(value));
  }
}

void LogLinuxRuntimeDiagnostics() {
  RTLOG_INFO("Linux runtime diagnostics:");

  const auto pretty_name = ReadOsReleaseValue("PRETTY_NAME");
  const auto id = ReadOsReleaseValue("ID");
  const auto version_id = ReadOsReleaseValue("VERSION_ID");
  if (pretty_name) {
    RTLOG_INFO("  OS: {}", *pretty_name);
  }
  if (id || version_id) {
    RTLOG_INFO("  OS ID: {} {}", id.value_or("unknown"), version_id.value_or(""));
  }

  utsname uts = {};
  if (uname(&uts) == 0) {
    RTLOG_INFO("  Kernel: {} {} {}", uts.sysname, uts.release, uts.machine);
  }
#ifdef __GLIBC__
  RTLOG_INFO("  glibc: {}", gnu_get_libc_version());
#endif

#if defined(__clang__)
  RTLOG_INFO("  Compiler: clang {}", __clang_version__);
#elif defined(__GNUC__)
  RTLOG_INFO("  Compiler: GCC {}.{}.{}", __GNUC__, __GNUC_MINOR__, __GNUC_PATCHLEVEL__);
#endif

  RTLOG_INFO("Linux session environment:");
  LogEnvIfSet("XDG_SESSION_TYPE");
  LogEnvIfSet("XDG_CURRENT_DESKTOP");
  LogEnvIfSet("DESKTOP_SESSION");
  LogEnvIfSet("DISPLAY");
  LogEnvIfSet("WAYLAND_DISPLAY");
  LogEnvIfSet("GDK_BACKEND");
  LogEnvIfSet("SDL_VIDEODRIVER");
  LogEnvIfSet("LD_LIBRARY_PATH");

  RTLOG_INFO("Steam runtime environment:");
  LogEnvIfSet("SteamAppId");
  LogEnvIfSet("SteamGameId");
  LogEnvIfSet("STEAM_COMPAT_APP_ID");
  LogEnvIfSet("STEAM_COMPAT_CLIENT_INSTALL_PATH");
  LogEnvIfSet("STEAM_COMPAT_DATA_PATH");
  LogEnvIfSet("STEAM_RUNTIME");
  LogEnvIfSet("STEAM_RUNTIME_LIBRARY_PATH");
  LogEnvIfSet("STEAM_RUNTIME_HEAVY");
  LogEnvIfSet("PRESSURE_VESSEL_RUNTIME");
  LogEnvIfSet("PRESSURE_VESSEL_APP_ID");
  LogEnvIfSet("container");

  RTLOG_INFO("Steam Deck / gamescope environment:");
  LogEnvIfSet("SteamDeck");
  LogEnvIfSet("STEAMOS");
  LogEnvIfSet("GAMESCOPE_WAYLAND_DISPLAY");
  LogEnvIfSet("GAMESCOPE_EXTERNAL_OVERLAY");
  LogEnvIfSet("ENABLE_GAMESCOPE_WSI");
  LogEnvIfSet("MESA_VK_WSI_PRESENT_MODE");
  LogEnvIfSet("RADV_PERFTEST");
  LogEnvIfSet("VK_ICD_FILENAMES");
  LogEnvIfSet("VK_DRIVER_FILES");
}


// Once a close is requested the process must terminate even if a teardown
// step deadlocks (a wedged GPU worker or guest thread otherwise leaves a
// not-responding process the user has to kill): give the orderly shutdown a
// grace window, then force the exit.
void StartForcedExitWatchdog(const char* reason) {
  std::thread([reason]() {
    std::this_thread::sleep_for(std::chrono::seconds(10));
    // The teardown this guards can wedge with the process heap lock orphaned
    // (a guest thread suspended or terminated mid-allocation), so the kill
    // path must not allocate or run lock-taking shutdown: logging and
    // std::_Exit are both off-limits on Windows (ExitProcess acquires the
    // heap lock inside RtlExitUserProcess, deadlocking the watchdog itself).
    // TerminateProcess skips user-mode cleanup entirely; on POSIX std::_Exit
    // is a plain exit_group with no lock use. The marker is emitted through
    // heap-free primitives only.
    char msg[160];
    std::snprintf(msg, sizeof(msg), "%s watchdog terminating process after shutdown timeout\n",
                  reason);
    ssize_t written = write(STDERR_FILENO, msg, std::strlen(msg));
    (void)written;
    std::_Exit(EXIT_SUCCESS);
  }).detach();
}

}  // namespace

RTCVAR_DEFINE_BOOL(advanced_settings_overlay_enabled, false, "UI/Advanced",
                    "Enable the developer cvar browser on F4")
    .debug_only();

RTCVAR_DEFINE_STRING(gpu_backend, "auto", "GPU",
                      "Graphics API used for rendering (auto, vulkan). Applied at startup.")
    .allowed({"auto", "vulkan"})
    .lifecycle(runtime::cvar::Lifecycle::kRequiresRestart);

RTCVAR_DEFINE_BOOL(quit_dialog, false, "UI",
                    "Offer a \"Quit the game?\" dialog on Escape and on the menu_chord controller "
                    "chord (RB+Start by default), for games without a quit option of their own")
    .lifecycle(runtime::cvar::Lifecycle::kRequiresRestart);

RTCVAR_DEFINE_BOOL(input_require_window_focus, false, "Input",
                    "Ignore controller input while the game window is not focused (the window "
                    "focus state is unreliable under gamescope and on Android)");
RTCVAR_DEFINE_BOOL(show_fps_counter, false, "UI", "Show the guest FPS counter overlay")
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);

// --- RuntimeApp ---

RuntimeApp::~RuntimeApp() = default;

RuntimeApp::RuntimeApp(ui::WindowedAppContext& ctx, std::string_view name, PPCImageInfo ppc_info,
               std::string_view usage)
    : WindowedApp(ctx, name, usage), ppc_info_(ppc_info) {}

std::string_view RuntimeApp::GetBuildTitle() const {
  return RUNTIME_BUILD_TITLE;
}

std::string_view RuntimeApp::GetBuildStamp() const {
  return RUNTIME_BUILD_STAMP;
}

std::string RuntimeApp::GetWindowTitle() const {
  return std::string(GetName()) + " " + std::string(GetBuildTitle());
}

std::unique_ptr<ui::ImGuiDialog> RuntimeApp::CreateAchievementsOverlay() {
  if (!runtime_ || !runtime_->kernel_state() || !imgui_drawer_ || !immediate_drawer_) {
    return nullptr;
  }
  return std::make_unique<ui::AchievementsOverlayDialog>(
      imgui_drawer_.get(), immediate_drawer_.get(), runtime_.get(), &achievements());
}

std::unique_ptr<ui::AchievementNotificationDialog> RuntimeApp::CreateAchievementNotificationDialog() {
  if (!imgui_drawer_ || !immediate_drawer_ || !runtime_) {
    return nullptr;
  }
  return std::make_unique<ui::AchievementToastDialog>(imgui_drawer_.get(), immediate_drawer_.get(),
                                                      runtime_.get());
}

system::AchievementManager& RuntimeApp::achievements() const {
  assert_not_null(runtime_);
  assert_not_null(runtime_->kernel_state());
  return runtime_->kernel_state()->achievements();
}

bool RuntimeApp::OnInitialize() {
  if (!SetupEnvironment())
    return false;
  if (!SetupPresentation())
    return false;

  auto paths = OnFinalizePaths(resolved_defaults_, MakeResumeCallback());
  if (!paths) {
    // Async: consumer will invoke resume when ready. OnInitialize returns
    // true so the event loop keeps pumping (wizard dialogs render).
    return true;
  }

  if (!ConstructRuntime(*paths))
    return false;
  LaunchModule();
  return true;
}

bool RuntimeApp::SetupEnvironment() {
  // App root, not executable folder: inside a macOS .app bundle the config
  // and logs stay next to the bundle, where users can find them.
  auto exe_dir = runtime::filesystem::GetAppRootFolder();
  auto config_path = exe_dir / (std::string(GetName()) + ".toml");

  // Load config before resolving cvar-backed paths such as game_data_root.
  if (std::filesystem::exists(config_path))
    runtime::cvar::LoadConfig(config_path);

  toml::table config_table;
  bool has_config_table = false;
  if (std::filesystem::exists(config_path)) {
    try {
      config_table = toml::parse_file(config_path.string());
      has_config_table = true;
    } catch (const toml::parse_error&) {
      has_config_table = false;
    }
  }

  auto config_string = [&](std::string_view key) -> std::optional<std::string> {
    if (!has_config_table) {
      return std::nullopt;
    }
    if (auto value = config_table[key].value<std::string>()) {
      return *value;
    }
    return std::nullopt;
  };

  std::filesystem::path game_dir;
  if (auto config_value = config_string("game_data_root")) {
    game_dir = *config_value;
  }
  std::string game_data_cvar = RTCVAR_GET(game_data_root);
  if (!game_data_cvar.empty()) {
    game_dir = game_data_cvar;
  }

  // User data: cvar override, or platform user directory
  std::filesystem::path user_dir;
  if (auto config_value = config_string("user_data_root")) {
    user_dir = *config_value;
  }
  std::string user_data_cvar = RTCVAR_GET(user_data_root);
  if (!user_data_cvar.empty()) {
    user_dir = user_data_cvar;
  }
  if (user_dir.empty()) {
    user_dir = runtime::filesystem::GetUserFolder() / GetName();
  }

  // Update data: cvar override, or empty (opt-in)
  std::filesystem::path update_dir;
  if (auto config_value = config_string("update_data_root")) {
    update_dir = *config_value;
  }
  std::string update_data_cvar = RTCVAR_GET(update_data_root);
  if (!update_data_cvar.empty()) {
    update_dir = update_data_cvar;
  }

  // Cache: cvar override, or user_dir/cache
  std::filesystem::path cache_dir;
  // cache_path is the pre-0.10 name of cache_root, still honored in configs.
  if (auto config_value = config_string("cache_path")) {
    cache_dir = *config_value;
  }
  if (auto config_value = config_string("cache_root")) {
    cache_dir = *config_value;
  }
  std::string cache_root_cvar = RTCVAR_GET(cache_root);
  if (!cache_root_cvar.empty()) {
    cache_dir = cache_root_cvar;
  }
  if (cache_dir.empty()) {
    cache_dir = user_dir / "cache";
  }

  std::filesystem::path metadata_dir;
  if (auto config_value = config_string("metadata_root")) {
    metadata_dir = *config_value;
  }
  std::string metadata_root_cvar = RTCVAR_GET(metadata_root);
  if (!metadata_root_cvar.empty()) {
    metadata_dir = metadata_root_cvar;
  }

  PathConfig path_config{game_dir, user_dir, update_dir, cache_dir, metadata_dir, config_path};
  OnConfigurePaths(path_config);
  game_data_root_ = path_config.game_data_root;
  user_data_root_ = path_config.user_data_root;
  update_data_root_ = path_config.update_data_root;
  cache_root_ = path_config.cache_root;
  metadata_root_ = path_config.metadata_root;
  config_path_ = path_config.config_path;
  resolved_defaults_ = std::move(path_config);

  // OnConfigurePaths may point at another config file; load it as well so log
  // cvars have final values.
  if (config_path_ != config_path && std::filesystem::exists(config_path_))
    runtime::cvar::LoadConfig(config_path_);

  std::string log_level_str = RTCVAR_GET(log_level);
  if (RTCVAR_GET(log_verbose) && log_level_str == "info")
    log_level_str = "trace";

  auto log_config =
      runtime::BuildLogConfig(log_level_str, runtime::ParseCategoryLevelsFromConfig(config_path_));
  log_config.app_name = std::string(GetName());
  log_config.log_dir = exe_dir / "logs";
  OnConfigureLogging(log_config);
  runtime::ApplyLogCvarOverrides(log_config);
  runtime::InitLogging(log_config);
  runtime::RegisterLogLevelCallback();

  log_sink_ = std::make_shared<runtime::LogCaptureSink>();
  runtime::AddSink(log_sink_);

  OnPostInitLogging();

  if (std::filesystem::exists(config_path_))
    RTLOG_DEBUG("Loaded config: {}", config_path_.filename().string());

  // Include the build title so support logs identify the exact build.
  if (auto build_title = GetBuildTitle(); !build_title.empty()) {
    RTLOG_INFO("{} starting {}", GetName(), build_title);
  } else {
    RTLOG_INFO("{} starting", GetName());
  }
  if (!game_data_root_.empty()) {
    RTLOG_DEBUG("  Game directory: {}", game_data_root_.string());
  }
  if (!user_data_root_.empty()) {
    RTLOG_DEBUG("  User data:      {}", user_data_root_.string());
  }
  if (!update_data_root_.empty()) {
    RTLOG_DEBUG("  Update data:    {}", update_data_root_.string());
  }
  RTLOG_DEBUG("  Cache root:     {}", cache_root_.string());
  if (!metadata_root_.empty()) {
    RTLOG_DEBUG("  Metadata root:  {}", metadata_root_.string());
  }
  LogLinuxRuntimeDiagnostics();

  return true;
}

bool RuntimeApp::ConstructRuntime(const PathConfig& paths) {
  if (paths.game_data_root.empty()) {
    auto msg = std::string("--game_data_root was not provided.");
    RTLOG_ERROR("{}", msg);
    runtime::ShowSimpleMessageBox(runtime::SimpleMessageBoxType::Error, msg);
    return false;
  }
  // The error_code form: on Android an inaccessible folder (permissions) makes
  // the throwing form abort the app before anything is shown.
  std::error_code game_dir_error;
  if (!std::filesystem::is_directory(paths.game_data_root, game_dir_error)) {
    auto msg = game_dir_error
                   ? fmt::format("--game_data_root cannot be read: {} ({})",
                                 paths.game_data_root.string(), game_dir_error.message())
                   : fmt::format("--game_data_root does not exist: {}",
                                 paths.game_data_root.string());
    RTLOG_ERROR("{}", msg);
    runtime::ShowSimpleMessageBox(runtime::SimpleMessageBoxType::Error, msg);
    return false;
  }

  game_data_root_ = paths.game_data_root;
  user_data_root_ = paths.user_data_root;
  update_data_root_ = paths.update_data_root;
  cache_root_ = paths.cache_root;
  metadata_root_ = paths.metadata_root;

  runtime_ =
      std::make_unique<runtime::Runtime>(paths.game_data_root, paths.user_data_root,
                                     paths.update_data_root, paths.cache_root, paths.metadata_root);
  runtime_->set_app_context(&app_context());
  config_.config_path = paths.config_path;

  // Recompiled guest code is linked into the host executable, while the kernel
  // imports live in runtime. Keep the exe-side clock state in sync with
  // Runtime::Setup so mftb and KeQueryPerformanceFrequency agree.
  runtime::chrono::Clock::set_guest_tick_frequency(50000000);
  runtime::chrono::Clock::set_guest_system_time_base(runtime::chrono::Clock::QueryHostSystemTime());
  runtime::chrono::Clock::set_guest_time_scalar(1.0);
  auto guest_tick_ratio = runtime::chrono::Clock::guest_tick_ratio();
  RTLOG_INFO("Host guest clock initialized: frequency={} ratio={}/{}",
              runtime::chrono::Clock::guest_tick_frequency(), guest_tick_ratio.first,
              guest_tick_ratio.second);

  // Window and ImGui drawer already exist from SetupPresentation; publish them
  // to the runtime before Setup so hooks and native rendering see them.
  if (window_) {
    runtime_->set_display_window(window_.get());
  }
  if (imgui_drawer_) {
    runtime_->set_imgui_drawer(imgui_drawer_.get());
  }

  auto status = runtime_->Setup(ppc_info_, std::move(config_));
  if (XFAILED(status)) {
    RTLOG_ERROR("Runtime setup failed: {:08X}", status);
    return false;
  }

  if (window_ && runtime_->input_system()) {
    static_cast<runtime::input::InputSystem*>(runtime_->input_system())->AttachWindow(window_.get());
  }

  if (ppc_info_.register_modules) {
    ppc_info_.register_modules(runtime_->kernel_state());
  }

  if (auto* input_sys = static_cast<runtime::input::InputSystem*>(runtime_->input_system())) {
    input_sys->SetActiveCallback([this]() {
      // No guest input while the window is in the background, or while an
      // interactive overlay or the quit dialog takes it. Passive dialogs (FPS
      // counter, achievement toast) stay registered for the whole session, so
      // HasDialogs() alone would gate the game permanently.
      // Opt-in: the SDL window's focus state isn't reliable everywhere (on
      // the Steam Deck and on Android the title screen never took Start).
      if (RTCVAR_GET(input_require_window_focus) && window_ && !window_->HasFocus()) {
        return false;
      }
      if (quit_dialog_open_.load(std::memory_order_acquire)) {
        return false;
      }
      if (!imgui_drawer_ ||
          (!debug_overlay_ && !console_overlay_ && !settings_overlay_ && !achievements_overlay_)) {
        return true;
      }
      const auto& io = imgui_drawer_->GetIO();
      return !io.WantCaptureMouse && !io.WantCaptureKeyboard;
    });
    // The controller chord (menu_chord, RB+Start by default) offers to quit
    // the game. It fires on the guest thread that polls input.
    if (RTCVAR_GET(quit_dialog)) {
      input_sys->SetMenuChordCallback([this]() {
        app_context().CallInUIThread([this]() { ToggleQuitDialog(); });
      });
    }
  }

  std::string xex_image = "game:\\default.xex";
  OnLoadXexImage(xex_image);

  // Mirrors the game:\ / d:\ -> game_data_root mapping in Runtime::SetupVfs.
  {
    constexpr std::string_view kGameDevice = "game:\\";
    constexpr std::string_view kDDevice = "d:\\";
    std::string_view tail = xex_image;
    if (tail.starts_with(kGameDevice)) {
      tail.remove_prefix(kGameDevice.size());
    } else if (tail.starts_with(kDDevice)) {
      tail.remove_prefix(kDDevice.size());
    }
    std::string host_tail{tail};
    std::replace(host_tail.begin(), host_tail.end(), '\\', '/');
    auto xex_host = paths.game_data_root / host_tail;
    if (!std::filesystem::is_regular_file(xex_host)) {
      auto msg = fmt::format("Entrypoint XEX not found: {}", xex_host.string());
      RTLOG_ERROR("{}", msg);
      runtime::ShowSimpleMessageBox(runtime::SimpleMessageBoxType::Error, msg);
      return false;
    }
  }

  status = runtime_->LoadXexImage(xex_image);
  if (XFAILED(status)) {
    auto msg = fmt::format("Failed to load XEX ({}): {:08X}", xex_image, status);
    RTLOG_ERROR("{}", msg);
    runtime::ShowSimpleMessageBox(runtime::SimpleMessageBoxType::Error, msg);
    return false;
  }

  OnPostLoadXexImage();

  if (ppc_info_.rtcrt_heap) {
    if (!runtime::kernel::crt::InitHeap(RTCVAR_GET(rtcrt_heap_size_mb), runtime_->memory())) {
      RTLOG_ERROR("Failed to initialize rtcrt heap");
      return false;
    }
  }

  OnPostSetup();

  return true;
}

bool RuntimeApp::SetupPresentation() {
  config_.gpu_plugin = RTCVAR_GET(gpu_plugin);
  config_.audio_factory = RT_AUDIO_BACKEND(runtime::audio::sdl::SDLAudioSystem);
  config_.input_factory = RT_INPUT_BACKEND(runtime::input::CreateDefaultInputSystem);
  config_.kernel_init = runtime::kernel::InitializeKernel;

  OnPreSetup(config_);

  // Candidate plugin backends: Vulkan only. The gpu_backend cvar is kept for
  // configs that set it ("auto" or "vulkan").
  std::vector<const char*> backends = {"vulkan"};
  const std::string requested = RTCVAR_GET(gpu_backend);

  const bool plugin_graphics = !config_.graphics && !config_.gpu_plugin.empty();
  size_t backend_index = 0;
  if (plugin_graphics) {
    for (; backend_index < backends.size(); ++backend_index) {
      config_.graphics = runtime::system::LoadGpuPlugin(config_.gpu_plugin, backends[backend_index]);
      if (config_.graphics) {
        break;
      }
    }
    if (!config_.graphics) {
      // Fatal by design: no silent headless fallback.
      auto msg =
          fmt::format("Failed to load GPU plugin '{}'. See log for details.", config_.gpu_plugin);
      RTLOG_ERROR("{}", msg);
      runtime::ShowSimpleMessageBox(runtime::SimpleMessageBoxType::Error, msg);
      return false;
    }
  }

  if (config_.graphics) {
    for (;;) {
      X_STATUS status = config_.graphics->SetupPresentation(&app_context());
      if (!XFAILED(status)) {
        if (plugin_graphics) {
          RTLOG_INFO("Graphics backend: {} (gpu_backend={})", backends[backend_index], requested);
        }
        break;
      }
      RTLOG_ERROR("Graphics presentation setup failed: {:08X}", status);
      // A consumer-provided graphics system has no fallback.
      if (!plugin_graphics) {
        return false;
      }
      std::unique_ptr<runtime::system::IGraphicsSystem> next;
      while (!next && ++backend_index < backends.size()) {
        next = runtime::system::LoadGpuPlugin(config_.gpu_plugin, backends[backend_index]);
      }
      if (!next) {
        return false;
      }
      RTLOG_WARN("Trying the {} graphics backend instead", backends[backend_index]);
      config_.graphics = std::move(next);
    }
  }

  // Create window
  window_ = runtime::ui::Window::Create(app_context(), GetName());
  if (!window_) {
    RTLOG_ERROR("Failed to create window");
    return false;
  }

  window_->SetTitle(GetWindowTitle());

  window_->AddListener(this);
  window_->AddInputListener(this, 0);

  if (RTCVAR_GET(fullscreen)) {
    window_->SetFullscreen(true);
  }
  window_->SetMonitor(RTCVAR_GET(monitor));

  auto on_window_cvar = [this](const char* name, std::function<void(std::string_view)> apply) {
    runtime::cvar::RegisterChangeCallback(
        name, [this, apply = std::move(apply)](std::string_view, std::string_view value) {
          app_context().CallInUIThread([this, apply, value = std::string(value)] {
            if (window_) {
              apply(value);
            }
          });
        });
  };

  on_window_cvar("fullscreen", [this](std::string_view value) {
    window_->SetFullscreen(runtime::string::from_string<bool>(value, false));
  });
  on_window_cvar("fullscreen_exclusive",
                 [this](std::string_view) { window_->RefreshFullscreen(); });
  on_window_cvar("monitor", [this](std::string_view value) {
    window_->SetMonitor(runtime::string::from_string<int32_t>(value, 0));
  });
  auto apply_window_size = [this](std::string_view) {
    uint32_t width = 0;
    uint32_t height = 0;
    runtime::ui::Window::ResolveConfiguredLogicalSize(width, height);
    window_->SetDesiredLogicalSize(width, height);
  };
  on_window_cvar("window_width", apply_window_size);
  on_window_cvar("window_height", apply_window_size);
  on_window_cvar("resolution", [this, apply_window_size](std::string_view value) {
    apply_window_size(value);
    window_->RefreshFullscreen();
  });

  window_->Open();

  auto* graphics_system = config_.graphics.get();
  if (graphics_system && graphics_system->presenter()) {
    // SDK mode: the emulated-Xenos presenter drives the overlays.
    auto* presenter = graphics_system->presenter();
    auto* provider = graphics_system->provider();
    if (provider) {
      immediate_drawer_ = provider->CreateImmediateDrawer();
      if (immediate_drawer_) {
        immediate_drawer_->SetPresenter(presenter);
        SetupOverlays(presenter, immediate_drawer_.get());
      }
    }
    window_->SetPresenter(presenter);
  } else if (!graphics_system) {
    // Detached mode: the app brings its own renderer and drives its own paint
    // loop. RuntimeApp owns the returned drawer via immediate_drawer_.
    immediate_drawer_ = OnCreateImmediateDrawer();
    if (immediate_drawer_) {
      SetupOverlays(/*presenter=*/nullptr, immediate_drawer_.get());
      // No window_->SetPresenter, no drawer SetPresenter: the app owns the
      // surface and the present cadence.
    }
  }

  return true;
}

void RuntimeApp::SetupOverlays(runtime::ui::Presenter* presenter, runtime::ui::ImmediateDrawer* drawer) {
  imgui_drawer_ = std::make_unique<runtime::ui::ImGuiDrawer>(
      window_.get(), 64, [this](ImFontAtlas* atlas) { OnConfigureFonts(atlas); },
      [this](ImGuiStyle& imgui_style, runtime::ui::Style& ui_style) {
        OnConfigureStyle(imgui_style, ui_style);
      });
  // presenter is nullptr in detached mode; ImGuiDrawer tolerates that and the
  // gated eager font upload in SetImmediateDrawer is skipped (font uploads
  // lazily on the first Draw instead).
  imgui_drawer_->SetPresenterAndImmediateDrawer(presenter, drawer);
  // Guest frame statistics come from the emulated-Xenos presenter; detached
  // mode has none, so the FPS counter stays off there.
  auto update_guest_frame_stats_enabled = [this, presenter]() {
    if (presenter) {
      presenter->SetGuestFrameStatsEnabled(fps_overlay_ != nullptr || debug_overlay_ != nullptr);
    }
  };
  if (presenter) {
    if (!frame_stats_provider_) {
      frame_stats_provider_ = [presenter]() {
        ui::Presenter::GuestFrameStats stats = presenter->GetGuestFrameStats();
        return ui::FrameStats{stats.frame_time_ms, stats.fps, stats.frame_count};
      };
    }
    runtime::ui::RegisterBind("bind_fps_counter", "F2", "Toggle FPS counter",
                          [this, presenter, update_guest_frame_stats_enabled] {
                            if (fps_overlay_) {
                              fps_overlay_.reset();
                            } else {
                              fps_overlay_ = std::make_unique<ui::FpsOverlayDialog>(
                                  imgui_drawer_.get(), presenter);
                            }
                            RTCVAR_SET(show_fps_counter, fps_overlay_ != nullptr);
                            update_guest_frame_stats_enabled();
                            if (!config_path_.empty()) {
                              runtime::cvar::SaveConfigValues(config_path_, {"show_fps_counter"});
                            }
                          });
    if (RTCVAR_GET(show_fps_counter)) {
      fps_overlay_ = std::make_unique<ui::FpsOverlayDialog>(imgui_drawer_.get(), presenter);
    }
    // The settings menu (and console/config reload) write show_fps_counter
    // through cvar::SetFlagByName - without a change callback the value
    // only stuck on disk and the overlay object never followed (the menu
    // toggle looked dead). Add/RemoveDialog are safe mid-draw: the drawer
    // iterates by index and adjusts it on removal. The F2 bind above
    // already syncs the overlay itself before setting the cvar, so this
    // callback no-ops for that path.
    runtime::cvar::RegisterChangeCallback(
        "show_fps_counter",
        [this, presenter, update_guest_frame_stats_enabled](std::string_view, std::string_view) {
          const bool want = RTCVAR_GET(show_fps_counter);
          if (want == (fps_overlay_ != nullptr)) {
            return;
          }
          if (want) {
            fps_overlay_ = std::make_unique<ui::FpsOverlayDialog>(imgui_drawer_.get(), presenter);
          } else {
            fps_overlay_.reset();
          }
          update_guest_frame_stats_enabled();
        });
  }
  runtime::ui::RegisterBind("bind_debug_overlay", "F3", "Toggle debug overlay",
                        [this, update_guest_frame_stats_enabled] {
                          if (debug_overlay_) {
                            debug_overlay_.reset();
                          } else {
                            debug_overlay_ = std::make_unique<ui::DebugOverlayDialog>(
                                imgui_drawer_.get(), frame_stats_provider_, GetBuildStamp());
                          }
                          update_guest_frame_stats_enabled();
                        });
  update_guest_frame_stats_enabled();
  runtime::ui::RegisterBind("bind_console", "Backtick", "Toggle console overlay", [this] {
    if (console_overlay_) {
      console_overlay_.reset();
    } else {
      console_overlay_ = std::make_unique<ui::ConsoleDialog>(imgui_drawer_.get(), log_sink_);
    }
  });
  runtime::ui::RegisterBind("bind_settings", "F4", "Toggle settings overlay", [this] {
    if (!RTCVAR_GET(advanced_settings_overlay_enabled)) {
      return;
    }
    if (settings_overlay_) {
      settings_overlay_.reset();
    } else {
      settings_overlay_ = std::make_unique<ui::SettingsDialog>(imgui_drawer_.get(), config_path_);
    }
  });
  // F11 : fenêtré -> sans bordures -> plein écran exclusif -> fenêtré ; appliqué à chaud (cvars `fullscreen*`) et persisté.
  runtime::ui::RegisterBind("bind_window_mode", "F11", "Cycle window mode (windowed, borderless, fullscreen)", [this] {
    const bool full = RTCVAR_GET(fullscreen);
    const bool exclusive = RTCVAR_GET(fullscreen_exclusive);
    const int next = !full ? 1 : (!exclusive ? 2 : 0);
    runtime::cvar::SetFlagByName("fullscreen_exclusive", next == 2 ? "true" : "false");
    runtime::cvar::SetFlagByName("fullscreen", next != 0 ? "true" : "false");
    RTLOG_INFO("[fenetre] mode de fenêtre : {}", next == 0 ? "fenêtré" : (next == 1 ? "sans bordures" : "plein écran exclusif"));
    ui::SaveSimpleSettingsConfig(config_path_);
  });
  runtime::ui::RegisterBind("bind_display", "F10", "Display menu (window mode, aspect ratio)",
                            [this] { ToggleDisplayDialog(); });
  // Only when enabled: a bound key is consumed, and apps may use Escape.
  if (RTCVAR_GET(quit_dialog)) {
    runtime::ui::RegisterBind("bind_quit", "Escape", "Open the quit dialog",
                          [this] { ToggleQuitDialog(); });
  }
  runtime::ui::RegisterBind("bind_achievements", "F7", "Toggle achievements overlay", [this] {
    if (achievements_overlay_) {
      achievements_overlay_.reset();
    } else {
      achievements_overlay_ = CreateAchievementsOverlay();
    }
  });

  OnCreateDialogs(imgui_drawer_.get());
}

RuntimeApp::VideoSettings RuntimeApp::MakeVideoSettings() {
  // Offered when the app has a frame_rate_cap setting (a live one).
  VideoSettings video;
  ui::QuitDialog::FrameRate& frame_rate = video.frame_rate;
  const std::string cap = runtime::cvar::GetFlagByName("frame_rate_cap");
  if (!cap.empty()) {
    frame_rate.rates = {30, 40, 60};
    frame_rate.format = ui::QuitDialog::Text("Frame rate: %d FPS", "Images par seconde : %d");
    frame_rate.current = std::atoi(cap.c_str());
    frame_rate.set = [this](int rate) {
      runtime::cvar::SetFlagByName("frame_rate_cap", std::to_string(rate));
      SetConfigLine(config_path_, "frame_rate_cap", std::to_string(rate));
    };
  }
  // Offered when the app renders natively: how much larger than the console.
  ui::QuitDialog::FrameRate& resolution = video.resolution;
  const std::string scale = runtime::cvar::GetFlagByName("native_gpu_render_scale");
  if (!scale.empty()) {
    resolution.rates = {720, 1080, 1440};
    resolution.current = std::atoi(scale.c_str()) * 720 / 100;
    resolution.format = ui::QuitDialog::Text("Resolution: %dp", "Résolution : %dp");
    resolution.set = [this](int lines) {
      const std::string percent = std::to_string(lines * 100 / 720);
      runtime::cvar::SetFlagByName("native_gpu_render_scale", percent);
      SetConfigLine(config_path_, "native_gpu_render_scale", percent);
    };
  }
  // And its shape.
  ui::QuitDialog::FrameRate& aspect = video.aspect;
  const std::string width = runtime::cvar::GetFlagByName("native_gpu_aspect");
  if (!width.empty()) {
    aspect.rates = {16, 21, 32};
    aspect.current = std::atoi(width.c_str());
    aspect.format = ui::QuitDialog::Text("Format: %d:9", "Format : %d:9");
    aspect.set = [this](int value) {
      runtime::cvar::SetFlagByName("native_gpu_aspect", std::to_string(value));
      SetConfigLine(config_path_, "native_gpu_aspect", std::to_string(value));
    };
  }
  // Vsync is the swapchain's present mode, on the Vulkan presenter.
  ui::QuitDialog::Vsync& vsync = video.vsync;
  const std::string immediate = runtime::cvar::GetFlagByName("vulkan_allow_present_mode_immediate");
  auto* graphics_system = runtime_ ? runtime_->graphics_system() : nullptr;
  if (!immediate.empty() && graphics_system && graphics_system->presenter()) {
    vsync.enabled = immediate == "false";
    vsync.set = [this, presenter = graphics_system->presenter()](bool enabled) {
      const std::string value = enabled ? "false" : "true";
      for (const char* name : {"vulkan_allow_present_mode_immediate", "vulkan_allow_present_mode_mailbox"}) {
        runtime::cvar::SetFlagByName(name, value);
        SetConfigLine(config_path_, name, value);
      }
      // A new swapchain, outside the UI drawers.
      app_context().CallInUIThreadDeferred([presenter] { presenter->OnSurfaceResizeFromUIThread(); });
    };
  }
  return video;
}

// F10 : menu « Affichage » de l'hôte (mode de fenêtre, format d'image, vsync), utilisable au clavier et à la manette.
void RuntimeApp::ToggleDisplayDialog() {
  if (quit_dialog_) {
    quit_dialog_.reset();
    quit_dialog_open_.store(false, std::memory_order_release);
    return;
  }
  if (!imgui_drawer_ || shutting_down_.load(std::memory_order_acquire)) {
    return;
  }
  auto poll_gamepad = [this]() {
    ui::QuitDialog::Gamepad pad;
    auto* input_sys =
        runtime_ ? static_cast<runtime::input::InputSystem*>(runtime_->input_system()) : nullptr;
    runtime::input::X_INPUT_GAMEPAD gamepad = {};
    if (input_sys && input_sys->GetUiGamepadState(&gamepad)) {
      pad.connected = true;
      pad.buttons = static_cast<uint16_t>(gamepad.buttons);
      pad.thumb_ly = static_cast<int16_t>(gamepad.thumb_ly);
    }
    return pad;
  };
  auto close = [this]() {
    app_context().CallInUIThreadDeferred([this]() {
      quit_dialog_.reset();
      quit_dialog_open_.store(false, std::memory_order_release);
    });
  };
  RTLOG_INFO("[fenetre] menu Affichage ouvert (F10)");
  ui::QuitDialog::FrameRate window_mode;
  window_mode.title = ui::QuitDialog::Text("Window mode", "Mode de fenêtre");
  window_mode.rates = {0, 1, 2};
  window_mode.labels = {ui::QuitDialog::Text("Windowed", "Fenêtré"), ui::QuitDialog::Text("Borderless", "Sans bordures"),
                        ui::QuitDialog::Text("Fullscreen", "Plein écran exclusif")};
  window_mode.current = !RTCVAR_GET(fullscreen) ? 0 : (RTCVAR_GET(fullscreen_exclusive) ? 2 : 1);
  window_mode.set = [this](int mode) {
    runtime::cvar::SetFlagByName("fullscreen_exclusive", mode == 2 ? "true" : "false");
    runtime::cvar::SetFlagByName("fullscreen", mode != 0 ? "true" : "false");
    ui::SaveSimpleSettingsConfig(config_path_);
  };
  static const char* const kShapes[] = {"auto", "4:3", "5:4", "16:10", "16:9", "21:9", "32:9"};
  ui::QuitDialog::FrameRate shape;
  shape.title = ui::QuitDialog::Text("Aspect ratio", "Format d'image");
  const std::string forced = runtime::cvar::GetFlagByName("present_aspect");
  for (int i = 0; i < 7; ++i) {
    shape.rates.push_back(i);
    shape.labels.push_back(i == 0 ? ui::QuitDialog::Text("Auto", "Auto") : kShapes[i]);
    if (forced == kShapes[i]) shape.current = i;
  }
  shape.set = [this](int i) {
    runtime::cvar::SetFlagByName("present_aspect", kShapes[i]);
    SetConfigLine(config_path_, "present_aspect", kShapes[i]);
  };
  VideoSettings video = MakeVideoSettings();
  video.frame_rate = {};
  video.resolution = {};
  video.aspect = {};
  quit_dialog_ = std::make_unique<ui::QuitDialog>(imgui_drawer_.get(), std::move(poll_gamepad), close, close,
                                                  std::move(video.frame_rate), std::move(video.vsync),
                                                  std::move(video.resolution), std::move(video.aspect));
  quit_dialog_->SetDisplayRows(std::move(window_mode), std::move(shape), true);
  quit_dialog_open_.store(true, std::memory_order_release);
}

void RuntimeApp::ToggleQuitDialog() {
  if (quit_dialog_) {
    quit_dialog_.reset();
    quit_dialog_open_.store(false, std::memory_order_release);
    return;
  }
  if (!imgui_drawer_ || shutting_down_.load(std::memory_order_acquire)) {
    return;
  }
  auto poll_gamepad = [this]() {
    ui::QuitDialog::Gamepad pad;
    auto* input_sys =
        runtime_ ? static_cast<runtime::input::InputSystem*>(runtime_->input_system()) : nullptr;
    runtime::input::X_INPUT_GAMEPAD gamepad = {};
    if (input_sys && input_sys->GetUiGamepadState(&gamepad)) {
      pad.connected = true;
      pad.buttons = static_cast<uint16_t>(gamepad.buttons);
      pad.thumb_ly = static_cast<int16_t>(gamepad.thumb_ly);
    }
    return pad;
  };
  // Both actions run inside the dialog's own draw, so tear it down afterwards.
  auto on_quit = [this]() {
    app_context().CallInUIThreadDeferred([this]() {
      quit_dialog_.reset();
      quit_dialog_open_.store(false, std::memory_order_release);
      if (window_) {
        window_->RequestClose();
      }
    });
  };
  auto on_cancel = [this]() {
    app_context().CallInUIThreadDeferred([this]() {
      quit_dialog_.reset();
      quit_dialog_open_.store(false, std::memory_order_release);
    });
  };
  VideoSettings video = MakeVideoSettings();
  quit_dialog_ = std::make_unique<ui::QuitDialog>(imgui_drawer_.get(), std::move(poll_gamepad),
                                                  std::move(on_quit), std::move(on_cancel),
                                                  std::move(video.frame_rate), std::move(video.vsync),
                                                  std::move(video.resolution), std::move(video.aspect));
  quit_dialog_open_.store(true, std::memory_order_release);
}

void RuntimeApp::LaunchModule() {
  app_context().CallInUIThreadDeferred([this]() {
    // Register the achievement notification callback now that the runtime and
    // KernelState are guaranteed to exist. Done here (not OnCreateDialogs)
    // because KernelState is null during SetupPresentation.
    if (!achievement_notification_) {
      achievement_notification_ =
          std::shared_ptr<ui::AchievementNotificationDialog>(CreateAchievementNotificationDialog());
    }
    if (achievement_notification_ && achievement_notification_listener_ == 0 && runtime_ &&
        runtime_->kernel_state()) {
      std::weak_ptr<ui::AchievementNotificationDialog> notification = achievement_notification_;
      achievement_notification_listener_ = achievements().RegisterNotificationCallback(
          [notification](const runtime::system::AchievementEvent& event) {
            if (auto dialog = notification.lock()) {
              dialog->Push(event);
            }
          });
    }

    OnPreLaunchModule();

    auto main_thread = runtime_->PrepareModuleLaunch();
    if (!main_thread) {
      RTLOG_ERROR("Failed to launch module");
      app_context().QuitFromUIThread();
      return;
    }

    auto* graphics_system = runtime_->graphics_system();
    if (graphics_system && !runtime_->cache_root().empty()) {
      uint32_t title_id = runtime_->kernel_state()->title_id();
      if (title_id != 0) {
        RTLOG_INFO("Initializing shader storage for title {:08X}...", title_id);
        graphics_system->InitializeShaderStorage(runtime_->cache_root(), title_id,
                                                 kBlockShaderStorageStartup);
      }
    }

    OnPostLaunchModule(main_thread.get());
    main_thread->Resume();

    module_thread_ = std::thread([this, main_thread = std::move(main_thread)]() mutable {
      main_thread->Wait(0, 0, 0, nullptr);
      OnGuestThreadExit(main_thread.get());
      RTLOG_INFO("Execution complete");
      // Titres remplaçables : la fin du fil principal ne ferme pas le processus, XAM reste.
      if (!shutting_down_.load(std::memory_order_acquire) && !(runtime_ && runtime_->kernel_state()->keep_alive_after_title())) {
        app_context().CallInUIThread([this]() { app_context().QuitFromUIThread(); });
      }
    });
  });
}

std::function<void(PathConfig)> RuntimeApp::MakeResumeCallback() {
  return [this](PathConfig paths) {
    if (shutting_down_.load(std::memory_order_acquire))
      return;
    if (!ConstructRuntime(std::move(paths))) {
      app_context().QuitFromUIThread();
      return;
    }
    LaunchModule();
  };
}

void RuntimeApp::OnKeyDown(ui::KeyEvent& e) {
  runtime::ui::ProcessKeyEvent(e);
}

void RuntimeApp::OnClosing(ui::UIEvent& e) {
  (void)e;
  RTLOG_INFO("Window closing, shutting down...");
  StartForcedExitWatchdog("Window close");
  shutting_down_.store(true, std::memory_order_release);
  // Peripheriques hote (Kinect) arretes avant TerminateTitle, qui peut rester bloque (chien de garde, sans crochets).
  runtime::RunExitHooks();
  if (runtime_ && runtime_->kernel_state()) {
    runtime_->kernel_state()->TerminateTitle();
  }
  // Hard-exit rather than run subsystem teardown, which can deadlock on a host
  // lock still held by a straggler TerminateTitle left running. Flush (not
  // ShutdownLogging, which frees loggers a straggler may still use); the OS
  // reclaims the rest.
  RTLOG_INFO("Title terminated; hard-exiting process.");
  runtime::FlushLogging();
  std::_Exit(0);
}

bool RuntimeApp::OnCloseRequested(ui::UIEvent& e) {
  (void)e;
  return OnWindowCloseRequested();
}

void RuntimeApp::OnResize(ui::UISetupEvent& e) {
  (void)e;
  if (!window_) {
    return;
  }
  OnWindowPixelSizeChanged(window_->GetActualPhysicalWidth(), window_->GetActualPhysicalHeight());
  OnWindowResized(window_->GetActualLogicalWidth(), window_->GetActualLogicalHeight());
}

void RuntimeApp::OnDpiChanged(ui::UISetupEvent& e) {
  (void)e;
  if (!window_) {
    return;
  }
  OnDpiScaleChanged(float(window_->GetDpi()) / float(window_->GetMediumDpi()));
}

void RuntimeApp::OnGotFocus(ui::UISetupEvent& e) {
  (void)e;
  OnWindowFocusChanged(true);
}

void RuntimeApp::OnLostFocus(ui::UISetupEvent& e) {
  (void)e;
  OnWindowFocusChanged(false);
}

void RuntimeApp::OnMinimized(ui::UIEvent& e) {
  (void)e;
  OnWindowMinimized();
}

void RuntimeApp::OnRestored(ui::UIEvent& e) {
  (void)e;
  OnWindowRestored();
}

void RuntimeApp::OnDestroy() {
  // Notify subclass before cleanup
  OnShutdown();


  // Unregister overlay keybinds before destroying dialogs
  runtime::ui::UnregisterBind("bind_fps_counter");
  runtime::ui::UnregisterBind("bind_debug_overlay");
  runtime::ui::UnregisterBind("bind_console");
  runtime::ui::UnregisterBind("bind_settings");
  runtime::ui::UnregisterBind("bind_achievements");
  runtime::ui::UnregisterBind("bind_quit");
  // The show_fps_counter callback captures `this` - drop it before teardown.
  runtime::cvar::UnregisterChangeCallbacks("show_fps_counter");

  // ImGui cleanup (reverse of setup)
  fps_overlay_.reset();
  quit_dialog_.reset();
  if (achievement_notification_listener_ != 0) {
    if (runtime_ && runtime_->kernel_state()) {
      achievements().UnregisterCallback(achievement_notification_listener_);
    }
    achievement_notification_listener_ = 0;
  }
  achievement_notification_.reset();
  achievements_overlay_.reset();
  settings_overlay_.reset();
  console_overlay_.reset();
  debug_overlay_.reset();
  if (imgui_drawer_) {
    imgui_drawer_->SetPresenterAndImmediateDrawer(nullptr, nullptr);
    imgui_drawer_.reset();
  }
  // immediate_drawer_ was already unlinked from imgui_drawer_ above. Detach it
  // from its presenter so SDK mode runs OnLeavePresenter() before disposal; in
  // detached mode the drawer never had a presenter, so SetPresenter(nullptr) is
  // a no-op.
  if (immediate_drawer_) {
    immediate_drawer_->SetPresenter(nullptr);
    immediate_drawer_.reset();
  }
  if (runtime_) {
    runtime_->set_display_window(nullptr);
    runtime_->set_imgui_drawer(nullptr);
  }
  // Window/runtime cleanup
  if (window_) {
    window_->SetPresenter(nullptr);
  }
  if (module_thread_.joinable()) {
    module_thread_.join();
  }
  // Input drivers may still be registered as window listeners. Detach them
  // before destroying the SDL window so their backend state is released in
  // listener order.
  if (runtime_ && runtime_->input_system()) {
    static_cast<runtime::input::InputSystem*>(runtime_->input_system())->Shutdown();
  }
  if (window_) {
    window_->RemoveInputListener(this);
    window_->RemoveListener(this);
  }
  window_.reset();
  runtime_.reset();
}

void RuntimeApp::SetGuestFrameStats(ui::DebugOverlayDialog::FrameStatsProvider provider) {
  frame_stats_provider_ = provider;
  if (debug_overlay_) {
    debug_overlay_->SetStatsProvider(provider);
  }
}

}  // namespace runtime
