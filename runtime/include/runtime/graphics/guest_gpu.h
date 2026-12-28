// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - guest side of the GPU (Vd* exports, ring buffer, MMIO registers, interrupts, vertical blank), in the runtime core next
// to the kernel HLE. The command processor reads the ring; a subclass of CommandProcessor decides what drawing means (native
// renderer in games/_generic/native, Xenos emulation in the rtgpu-xenos plugin used as oracle).
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>

#include <runtime/graphics/register_file.h>
#include <runtime/memory.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/interfaces/graphics.h>
#include <runtime/system/xthread.h>

namespace runtime::stream {
class ByteStream;
}

namespace runtime::graphics {

class CommandProcessor;

class GuestGpu : public system::IGraphicsSystem {
 public:
  ~GuestGpu() override;

  memory::Memory* memory() const { return memory_; }
  exec::FunctionDispatcher* function_dispatcher() const { return function_dispatcher_; }
  system::KernelState* kernel_state() const { return kernel_state_; }
  RegisterFile* register_file() { return &register_file_; }
  CommandProcessor* command_processor() const { return command_processor_.get(); }

  // No host presentation: the renderer behind the command processor owns the window.
  X_STATUS SetupPresentation(::runtime::ui::WindowedAppContext* app_context) override;
  X_STATUS SetupGuestGpu(exec::FunctionDispatcher* function_dispatcher,
                         system::KernelState* kernel_state) override;
  bool has_presentation() const override { return false; }
  void Shutdown() override;

  void InitializeRingBuffer(uint32_t ptr, uint32_t size_log2) override;
  void EnableReadPointerWriteBack(uint32_t ptr, uint32_t block_size_log2) override;

  void SetInterruptCallback(uint32_t callback, uint32_t user_data) override;
  void DispatchInterruptCallback(uint32_t source, uint32_t cpu);

  // Paced like the console (vertical blank at the video mode's refresh rate, command waits sleep) or as fast as possible.
  virtual bool VsyncEnabled() const { return true; }
  virtual void OnHostGpuLossFromAnyThread(bool is_responsible) { (void)is_responsible; }

  bool is_paused() const { return paused_; }
  void Pause();
  void Resume();

  bool Save(::runtime::stream::ByteStream* stream);
  bool Restore(::runtime::stream::ByteStream* stream);

 protected:
  GuestGpu();

  virtual std::unique_ptr<CommandProcessor> CreateCommandProcessor() = 0;

  static uint32_t ReadRegisterThunk(void* ppc_context, GuestGpu* gs, uint32_t addr);
  static void WriteRegisterThunk(void* ppc_context, GuestGpu* gs, uint32_t addr, uint32_t value);

  uint32_t ReadRegister(uint32_t addr);
  void WriteRegister(uint32_t addr, uint32_t value);

  void MarkVblank();

  memory::Memory* memory_ = nullptr;
  exec::FunctionDispatcher* function_dispatcher_ = nullptr;
  system::KernelState* kernel_state_ = nullptr;

  uint32_t interrupt_callback_ = 0;
  uint32_t interrupt_callback_data_ = 0;

  std::atomic<bool> shutting_down_{false};
  std::atomic<bool> vsync_worker_running_;
  system::object_ref<system::XHostThread> vsync_worker_thread_;

  RegisterFile register_file_;
  std::unique_ptr<CommandProcessor> command_processor_;

  bool paused_ = false;
};

}  // namespace runtime::graphics
