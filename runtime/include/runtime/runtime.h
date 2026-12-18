/**
 * @file        runtime.h
 * @brief       Runtime subsystem entry point
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 * @remarks     Based on Xenia emulator.h/cc
 */

#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include <runtime/cvar.h>
#include <runtime/embedded_metadata.h>
#include <runtime/filesystem/vfs.h>
#include <runtime/memory.h>
#include <runtime/system/export_resolver.h>
#include <runtime/system/interfaces/audio.h>
#include <runtime/system/interfaces/graphics.h>
#include <runtime/system/interfaces/input.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xobject.h>  // object_ref

// Forward declaration for function mapping (defined in runtime/ppc/context.h)
struct PPCFuncMapping;

#include <runtime/image_info.h>

RTCVAR_DECLARE(std::string, game_data_root);
RTCVAR_DECLARE(std::string, user_data_root);
RTCVAR_DECLARE(std::string, update_data_root);
RTCVAR_DECLARE(std::string, cache_root);
RTCVAR_DECLARE(std::string, metadata_root);

namespace runtime {

// Forward declarations
namespace exec {
class FunctionDispatcher;
class ExportResolver;
}  // namespace exec
namespace system {
class KernelState;
class XThread;
}  // namespace system
namespace ui {
class WindowedAppContext;
class Window;
class ImGuiDrawer;
}  // namespace ui

/// Configuration for Runtime subsystem injection.
/// Graphics and audio backends are provided by the caller, keeping the runtime
/// library decoupled from concrete backend implementations.
/// Audio uses a factory because AudioSystem requires a FunctionDispatcher* at
/// construction time, which is only available during Setup().
struct RuntimeConfig {
  std::unique_ptr<system::IGraphicsSystem> graphics;
  // GPU emulation plugin loaded by RuntimeApp when `graphics` is empty
  // (e.g. "xenos"); empty means no GPU emulation.
  std::string gpu_plugin;
  std::function<std::unique_ptr<system::IAudioSystem>(exec::FunctionDispatcher*)> audio_factory;
  std::function<std::unique_ptr<system::IInputSystem>(bool tool_mode)> input_factory;
  std::function<void(Runtime*, system::KernelState*)> kernel_init;
  std::filesystem::path config_path;
  bool tool_mode = false;
};

/// Helper macros for populating RuntimeConfig with concrete backends.
/// Usage:
///   runtime::RuntimeConfig config;
///   config.graphics      = RT_GRAPHICS_BACKEND(MyCustomGraphicsSystem);
///   config.audio_factory = RT_AUDIO_BACKEND(runtime::audio::sdl::SDLAudioSystem);
#define RT_GRAPHICS_BACKEND(Type) std::make_unique<Type>()
#define RT_AUDIO_BACKEND(Type)                                                                 \
  [](::runtime::exec::FunctionDispatcher* _fd) -> std::unique_ptr<::runtime::system::IAudioSystem> { \
    return Type::Create(_fd);                                                                   \
  }
#define RT_INPUT_BACKEND(SetupFunc)                                    \
  [](bool _tool_mode) -> std::unique_ptr<::runtime::system::IInputSystem> { \
    return SetupFunc(_tool_mode);                                       \
  }

/**
 * Runtime class - the main entry point for recompiled applications.
 *
 * Owns all subsystems:
 * - Memory: Virtual address space for guest code
 * - VFS: Virtual file system
 * - KernelState: Kernel objects, threading, etc.
 */
class Runtime {
 public:
  explicit Runtime(const std::filesystem::path& game_data_root,
                   const std::filesystem::path& user_data_root = {},
                   const std::filesystem::path& update_data_root = {},
                   const std::filesystem::path& cache_root = {},
                   const std::filesystem::path& metadata_root = {});
  ~Runtime();

  // Non-copyable
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  // Global instance accessor - set after Setup() is called
  static Runtime* instance();

  // Subsystem accessors
  memory::Memory* memory() const { return memory_.get(); }
  runtime::filesystem::VirtualFileSystem* file_system() const { return file_system_.get(); }
  system::KernelState* kernel_state() const { return kernel_state_.get(); }
  system::IGraphicsSystem* graphics_system() const { return graphics_system_.get(); }
  system::IAudioSystem* audio_system() const { return audio_system_.get(); }
  system::IInputSystem* input_system() const { return input_system_.get(); }

  // FunctionDispatcher for guest function dispatch and interrupt execution
  exec::FunctionDispatcher* function_dispatcher() const { return function_dispatcher_.get(); }
  // Export resolver - used for variable import resolution in guest memory
  exec::ExportResolver* export_resolver() const { return export_resolver_.get(); }

  // Path accessors
  const std::filesystem::path& game_data_root() const { return game_data_root_; }
  const std::filesystem::path& user_data_root() const { return user_data_root_; }
  const std::filesystem::path& update_data_root() const { return update_data_root_; }
  const std::filesystem::path& cache_root() const { return cache_root_; }
  const std::filesystem::path& metadata_root() const { return metadata_root_; }

  // Finds a metadata file or directory. An explicit metadata_root disables
  // legacy discovery; otherwise existing project layouts remain supported.
  std::optional<std::filesystem::path> FindMetadataPath(
      const std::filesystem::path& relative_path) const;
  std::optional<EmbeddedMetadataAsset> FindEmbeddedMetadata(
      const std::filesystem::path& relative_path) const;

  // Set the app context for presentation (call before Setup)
  void set_app_context(ui::WindowedAppContext* context) { app_context_ = context; }
  ui::WindowedAppContext* app_context() const { return app_context_; }

  // UI accessors for dialog system
  void set_display_window(ui::Window* window) { display_window_ = window; }
  ui::Window* display_window() const { return display_window_; }
  void set_imgui_drawer(ui::ImGuiDrawer* drawer) { imgui_drawer_ = drawer; }
  ui::ImGuiDrawer* imgui_drawer() const { return imgui_drawer_; }

  // Setup the runtime environment
  // config.tool_mode: If true, skips GPU initialization (for analysis tools)
  X_STATUS Setup(RuntimeConfig config = {});

  // runtime - initializes per-module function dispatch table
  X_STATUS Setup(const PPCImageInfo& image_info, RuntimeConfig config = {});

  const PPCCodegenFlags& codegen_flags() const { return codegen_flags_; }

  // Check if running in tool mode (no GPU)
  bool is_tool_mode() const { return tool_mode_; }

  void Shutdown();

  // Load XEX image into guest memory
  X_STATUS LoadXexImage(const std::string_view module_path);

  // Swap de titre : démonte la table de fonctions de l'image d'entrée (le Dashboard) / la rétablit. Le titre déchargé ne doit plus
  // s'exécuter ; un titre de même base peut alors être chargé (LoadRecompiledTitle).
  bool DetachEntryImage();
  bool AttachEntryImage();

  // Charge, comme titre principal, un XEX dont le code recompilé est une bibliothèque (KernelState::RegisterRecompiledModule).
  X_STATUS LoadRecompiledTitle(const std::string_view module_path);

  // Launch XEX module and return main thread
  // Call after LoadXexImage to start execution
  system::object_ref<system::XThread> LaunchModule();

  // Prepare module launch: creates suspended main thread without resuming.
  // Call thread->Resume() after any pre-launch hooks.
  system::object_ref<system::XThread> PrepareModuleLaunch();

  // Access the memory base pointer for recompiled code
  uint8_t* virtual_membase() const;

 private:
  // Set up VFS: mounts game_data_root as game:/d:, update_data_root as update:
  bool SetupVfs();

  std::filesystem::path game_data_root_;
  std::filesystem::path user_data_root_;
  std::filesystem::path update_data_root_;
  std::filesystem::path cache_root_;
  std::filesystem::path metadata_root_;

  ui::WindowedAppContext* app_context_ = nullptr;
  ui::Window* display_window_ = nullptr;
  ui::ImGuiDrawer* imgui_drawer_ = nullptr;
  bool tool_mode_ = false;
  PPCCodegenFlags codegen_flags_{};
  const runtime::PPCImageInfo* entry_image_info_ = nullptr;  // image d'entrée de Setup (vit tout le processus)
  bool RegisterEntryImage(const runtime::PPCImageInfo& image_info);
  bool setup_complete_ = false;

  std::unique_ptr<memory::Memory> memory_;
  std::unique_ptr<exec::FunctionDispatcher> function_dispatcher_;
  std::unique_ptr<runtime::filesystem::VirtualFileSystem> file_system_;
  std::unique_ptr<system::KernelState> kernel_state_;
  std::unique_ptr<system::IGraphicsSystem> graphics_system_;
  std::unique_ptr<system::IAudioSystem> audio_system_;
  std::unique_ptr<system::IInputSystem> input_system_;
  std::unique_ptr<exec::ExportResolver> export_resolver_;

  static Runtime* instance_;
};

}  // namespace runtime
