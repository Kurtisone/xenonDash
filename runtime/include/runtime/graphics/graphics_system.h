/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2022 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include "runtime/system/function_dispatcher.h"

#include <runtime/graphics/guest_gpu.h>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <runtime/graphics/register_file.h>
#include <runtime/kernel.h>
#include <runtime/memory.h>
#include <runtime/system/interfaces/graphics.h>
#include <runtime/system/xthread.h>
#include <runtime/thread/mutex.h>
#include <runtime/ui/graphics_provider.h>
#include <runtime/ui/presenter.h>

// Forward declarations
namespace runtime {
class Memory;
namespace stream {
class ByteStream;
}  // namespace stream
}  // namespace runtime

namespace runtime::ui {
class WindowedAppContext;
}  // namespace runtime::ui

namespace runtime::graphics {

class GraphicsSystem : public GuestGpu {
 public:
  ~GraphicsSystem() override;

  virtual std::string name() const = 0;

  ::runtime::ui::GraphicsProvider* provider() const override { return provider_.get(); }
  ::runtime::ui::Presenter* presenter() const override { return presenter_.get(); }

  X_STATUS SetupPresentation(::runtime::ui::WindowedAppContext* app_context) override;
  X_STATUS SetupGuestGpu(exec::FunctionDispatcher* function_dispatcher,
                         system::KernelState* kernel_state) override;
  bool has_presentation() const override { return presenter_ != nullptr; }
  void Shutdown() override;

  // May be called from any thread any number of times, even during recovery
  // from a device loss.
  void OnHostGpuLossFromAnyThread(bool is_responsible) override;

  bool VsyncEnabled() const override;

  virtual void ClearCaches();
  virtual void InvalidateGpuMemory();

  void InitializeShaderStorage(const std::filesystem::path& cache_root, uint32_t title_id,
                               bool blocking) override;

 protected:
  GraphicsSystem();

  // Backends build their provider here. Called lazily from either setup
  // entry point; with_presentation is false only on headless guest-GPU paths.
  virtual void CreateProvider(bool with_presentation) = 0;

  ::runtime::ui::WindowedAppContext* app_context_ = nullptr;
  std::unique_ptr<::runtime::ui::GraphicsProvider> provider_;
  bool provider_supports_presentation_ = false;

 private:
  std::unique_ptr<::runtime::ui::Presenter> presenter_;

  std::atomic_flag host_gpu_loss_reported_;
};

}  // namespace runtime::graphics
