// SPDX-License-Identifier: GPL-3.0-or-later
// XenonDash - guest side of the GPU at the console's boundary (Vd* exports, ring buffer, MMIO registers, interrupts, vertical
// blank): HLE like the kernel's. Split out of graphics_system.cpp (Xenia Project, BSD licence, adapted by Tom Clay).

#include <runtime/graphics/guest_gpu.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>

#include <runtime/chrono/clock.h>
#include <runtime/cvar.h>
#include <runtime/graphics/command_processor.h>
#include <runtime/kernel/xboxkrnl/video.h>
#include <runtime/logging.h>
#include <runtime/stream.h>
#include <runtime/system/function_dispatcher.h>
#include <runtime/system/kernel_state.h>
#include <runtime/system/xthread.h>
#include <runtime/thread.h>

RTCVAR_DEFINE_BOOL(vblank_host_clock_pacing, false, "GPU",
                    "Pace guest vblank from an absolute host-clock schedule instead of repeatedly "
                    "polling the guest clock")
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);

RTCVAR_DEFINE_INT32(vblank_precise_sleep_margin_us, 1000, "GPU",
                     "How early the vblank worker should wake before the target for precise wait")
    .range(0, 5000)
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);

RTCVAR_DEFINE_INT32(vblank_precise_spin_us, 150, "GPU",
                     "Final vblank wait window that should busy-spin for tighter pacing")
    .range(0, 1000)
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);

RTCVAR_DEFINE_BOOL(vblank_no_vsync_use_present_limiter, false, "GPU",
                    "Use the host present limiter FPS as the guest no-vsync vblank cadence")
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);

namespace runtime::graphics {

namespace {

uint64_t TicksToUsInteger(uint64_t ticks, uint64_t frequency) {
  return frequency ? ticks * 1000000ull / frequency : 0;
}

uint64_t UsToTicksInteger(uint64_t us, uint64_t frequency) {
  return us * frequency / 1000000ull;
}

void PreciseWaitUntilHostTick(uint64_t target_host_tick, uint64_t host_frequency) {
  const uint64_t sleep_margin_ticks = UsToTicksInteger(
      uint64_t(std::max(0, RTCVAR_GET(vblank_precise_sleep_margin_us))), host_frequency);
  const uint64_t spin_ticks = UsToTicksInteger(
      uint64_t(std::max(0, RTCVAR_GET(vblank_precise_spin_us))), host_frequency);

  while (true) {
    uint64_t now = chrono::Clock::QueryHostTickCount();
    if (now >= target_host_tick) {
      return;
    }
    uint64_t remaining_ticks = target_host_tick - now;
    if (remaining_ticks > sleep_margin_ticks && sleep_margin_ticks) {
      uint64_t sleep_ticks = remaining_ticks - sleep_margin_ticks;
      uint64_t sleep_us = TicksToUsInteger(sleep_ticks, host_frequency);
      if (sleep_us >= 1000) {
        runtime::thread::Sleep(std::chrono::microseconds(sleep_us));
      } else {
        runtime::thread::MaybeYield();
      }
    } else if (remaining_ticks > spin_ticks && spin_ticks) {
      runtime::thread::MaybeYield();
    } else {
      std::atomic_signal_fence(std::memory_order_seq_cst);
    }
  }
}

}  // namespace

GuestGpu::GuestGpu() : vsync_worker_running_(false) {}

GuestGpu::~GuestGpu() = default;

X_STATUS GuestGpu::SetupPresentation(::runtime::ui::WindowedAppContext*) { return X_STATUS_SUCCESS; }

X_STATUS GuestGpu::SetupGuestGpu(exec::FunctionDispatcher* function_dispatcher,
                                 system::KernelState* kernel_state) {
  memory_ = function_dispatcher->memory();
  function_dispatcher_ = function_dispatcher;
  kernel_state_ = kernel_state;

  // Create command processor. This will spin up a thread to process all
  // incoming ringbuffer packets.
  command_processor_ = CreateCommandProcessor();
  if (!command_processor_->Initialize()) {
    RTGPU_ERROR("Unable to initialize command processor");
    return X_STATUS_UNSUCCESSFUL;
  }

  // Register GPU MMIO handlers
  // GPU registers are at 0x7FC80000-0x7FCFFFFF
  memory_->AddVirtualMappedRange(0x7FC80000,  // base address
                                 0xFFFF0000,  // mask
                                 0x0000FFFF,  // size (64KB)
                                 this,        // context (GuestGpu*)
                                 reinterpret_cast<exec::MMIOReadCallback>(ReadRegisterThunk),
                                 reinterpret_cast<exec::MMIOWriteCallback>(WriteRegisterThunk));

  // Guest vblank timer based on the configured guest video mode.
  vsync_worker_running_ = true;
  vsync_worker_thread_ = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state_, 128 * 1024, 0, [this]() {
        system::X_VIDEO_MODE video_mode;
        kernel::xboxkrnl::VdQueryVideoMode(&video_mode);
        double refresh_rate_hz = std::max(1.0, double(float(video_mode.refresh_rate)));
        uint64_t guest_tick_frequency = chrono::Clock::guest_tick_frequency();
        uint64_t vsync_interval_ticks =
            std::max(uint64_t(1), uint64_t(double(guest_tick_frequency) / refresh_rate_hz));
        uint64_t host_tick_frequency = chrono::Clock::QueryHostTickFrequency();
        uint64_t vsync_interval_host_ticks =
            std::max(uint64_t(1), uint64_t(double(host_tick_frequency) / refresh_rate_hz));
        auto get_no_vsync_interval_ticks = [](uint64_t frequency) {
          double no_vsync_rate_hz = 1000.0;
          if (RTCVAR_GET(vblank_no_vsync_use_present_limiter) &&
              runtime::cvar::Query<bool>("d3d12_present_frame_limiter")) {
            no_vsync_rate_hz =
                std::clamp(runtime::cvar::Query<double>("d3d12_present_frame_limiter_fps"), 1.0,
                           1000.0);
          }
          return std::max(uint64_t(1), uint64_t(double(frequency) / no_vsync_rate_hz));
        };
        uint64_t no_vsync_interval_ticks = get_no_vsync_interval_ticks(guest_tick_frequency);
        uint64_t no_vsync_interval_host_ticks = get_no_vsync_interval_ticks(host_tick_frequency);
        uint64_t initial_interval_ticks =
            VsyncEnabled() ? vsync_interval_ticks : no_vsync_interval_ticks;
        uint64_t next_frame_time = chrono::Clock::QueryGuestTickCount() + initial_interval_ticks;
        uint64_t next_frame_host_tick =
            chrono::Clock::QueryHostTickCount() +
            (VsyncEnabled() ? vsync_interval_host_ticks : no_vsync_interval_host_ticks);
        while (vsync_worker_running_) {
          if (RTCVAR_GET(vblank_host_clock_pacing)) {
            bool vsync_enabled = VsyncEnabled();
            no_vsync_interval_ticks = get_no_vsync_interval_ticks(guest_tick_frequency);
            no_vsync_interval_host_ticks = get_no_vsync_interval_ticks(host_tick_frequency);
            uint64_t interval_ticks =
                vsync_enabled ? vsync_interval_ticks : no_vsync_interval_ticks;
            uint64_t interval_host_ticks =
                vsync_enabled ? vsync_interval_host_ticks : no_vsync_interval_host_ticks;

            if (vsync_enabled) {
              PreciseWaitUntilHostTick(next_frame_host_tick, host_tick_frequency);
            } else {
              runtime::thread::Sleep(std::chrono::milliseconds(1));
            }

            uint64_t current_host_tick = chrono::Clock::QueryHostTickCount();
            if (current_host_tick >= next_frame_host_tick) {
              constexpr uint32_t kMaxVblanksPerWake = 3;
              uint32_t vblanks_sent = 0;
              uint64_t current_guest_tick = chrono::Clock::QueryGuestTickCount();
              do {
                MarkVblank();
                next_frame_time += interval_ticks;
                next_frame_host_tick += interval_host_ticks;
                ++vblanks_sent;
              } while (vsync_worker_running_ && vblanks_sent < kMaxVblanksPerWake &&
                       current_host_tick >= next_frame_host_tick);

              if (current_host_tick >= next_frame_host_tick) {
                next_frame_time = current_guest_tick + interval_ticks;
                next_frame_host_tick = current_host_tick + interval_host_ticks;
              }
            }
            continue;
          }

          uint64_t current_time = chrono::Clock::QueryGuestTickCount();
          bool vsync_enabled = VsyncEnabled();
          no_vsync_interval_ticks = get_no_vsync_interval_ticks(guest_tick_frequency);
          uint64_t interval_ticks = vsync_enabled ? vsync_interval_ticks : no_vsync_interval_ticks;

          if (current_time >= next_frame_time) {
            constexpr uint32_t kMaxVblanksPerWake = 3;
            uint32_t vblanks_sent = 0;
            do {
              MarkVblank();
              next_frame_time += interval_ticks;
              ++vblanks_sent;
            } while (vsync_worker_running_ && vblanks_sent < kMaxVblanksPerWake &&
                     current_time >= next_frame_time);

            if (current_time >= next_frame_time) {
              next_frame_time = current_time + interval_ticks;
            }
          }

          current_time = chrono::Clock::QueryGuestTickCount();
          if (!vsync_enabled) {
            runtime::thread::Sleep(std::chrono::milliseconds(1));
          } else if (next_frame_time > current_time) {
            uint64_t sleep_ticks = next_frame_time - current_time;
            uint64_t sleep_us = sleep_ticks * 1000000 / guest_tick_frequency;
            if (sleep_us > 2000) {
              runtime::thread::Sleep(std::chrono::microseconds(sleep_us - 1000));
            } else {
              runtime::thread::MaybeYield();
            }
          } else {
            runtime::thread::MaybeYield();
          }
        }
        return 0;
      }));
  // TODO: set_can_debugger_suspend not yet ported
  // vsync_worker_thread_->set_can_debugger_suspend(true);
  vsync_worker_thread_->set_name("GPU VSync");
  vsync_worker_thread_->Create();

  return X_STATUS_SUCCESS;
}

void GuestGpu::Shutdown() {
  shutting_down_.store(true, std::memory_order_release);

  if (command_processor_) {
    command_processor_->Shutdown();
    command_processor_.reset();
  }

  if (vsync_worker_thread_) {
    vsync_worker_running_ = false;
    vsync_worker_thread_->Wait(0, 0, 0, nullptr);
    vsync_worker_thread_.reset();
  }
}

uint32_t GuestGpu::ReadRegisterThunk(void* ppc_context, GuestGpu* gs, uint32_t addr) {
  return gs->ReadRegister(addr);
}

void GuestGpu::WriteRegisterThunk(void* ppc_context, GuestGpu* gs, uint32_t addr,
                                        uint32_t value) {
  gs->WriteRegister(addr, value);
}

uint32_t GuestGpu::ReadRegister(uint32_t addr) {
  uint32_t r = (addr & 0xFFFF) / 4;

  switch (r) {
    case 0x0F00:  // RB_EDRAM_TIMING
      return 0x08100748;
    case 0x0F01:  // RB_BC_CONTROL
      return 0x0000200E;
    case 0x194C: {  // R500_D1MODE_V_COUNTER
      system::X_VIDEO_MODE video_mode;
      kernel::xboxkrnl::VdQueryVideoMode(&video_mode);
      return std::min(uint32_t(video_mode.display_height), uint32_t(0x0FFF));
    }
    case 0x1951:    // interrupt status
      return 1;     // vblank
    case 0x1961: {  // AVIVO_D1MODE_VIEWPORT_SIZE
      // Maximum [width(0x0FFF), height(0x0FFF)].
      system::X_VIDEO_MODE video_mode;
      kernel::xboxkrnl::VdQueryVideoMode(&video_mode);
      uint32_t viewport_width = std::min(uint32_t(video_mode.display_width), uint32_t(0x0FFF));
      uint32_t viewport_height = std::min(uint32_t(video_mode.display_height), uint32_t(0x0FFF));
      return (viewport_width << 16) | viewport_height;
    }
    default:
      if (!register_file_.GetRegisterInfo(r)) {
        RTGPU_DEBUG("GPU: Read from unknown register ({:04X})", r);
      }
  }

  assert_true(r < RegisterFile::kRegisterCount);
  return register_file_.values[r];
}

void GuestGpu::WriteRegister(uint32_t addr, uint32_t value) {
  uint32_t r = (addr & 0xFFFF) / 4;

  switch (r) {
    case 0x01C5:  // CP_RB_WPTR
      command_processor_->UpdateWritePointer(value);
      break;
    case 0x1844:  // AVIVO_D1GRPH_PRIMARY_SURFACE_ADDRESS
      break;
    default:
      RTGPU_WARN("Unknown GPU register {:04X} write: {:08X}", r, value);
      break;
  }

  assert_true(r < RegisterFile::kRegisterCount);
  register_file_.values[r] = value;
}

void GuestGpu::InitializeRingBuffer(uint32_t ptr, uint32_t size_log2) {
  command_processor_->InitializeRingBuffer(ptr, size_log2);
}

void GuestGpu::EnableReadPointerWriteBack(uint32_t ptr, uint32_t block_size_log2) {
  command_processor_->EnableReadPointerWriteBack(ptr, block_size_log2);
}

void GuestGpu::SetInterruptCallback(uint32_t callback, uint32_t user_data) {
  interrupt_callback_ = callback;
  interrupt_callback_data_ = user_data;
  RTGPU_INFO("SetInterruptCallback({:08X}, {:08X})", callback, user_data);
}

void GuestGpu::DispatchInterruptCallback(uint32_t source, uint32_t cpu) {
  if (shutting_down_.load(std::memory_order_acquire) || !interrupt_callback_) {
    return;
  }

  auto thread = system::XThread::GetCurrentThread();
  assert_not_null(thread);

  // Pick a CPU, if needed. We're going to guess 2. Because.
  if (cpu == 0xFFFFFFFF) {
    cpu = 2;
  }
  thread->SetActiveCpu(cpu);

  // RTGPU_INFO("Dispatching GPU interrupt at {:08X} w/ mode {} on cpu {}",
  //          interrupt_callback_, source, cpu);

  uint64_t args[] = {source, interrupt_callback_data_};
  function_dispatcher_->ExecuteInterrupt(thread->thread_state(), interrupt_callback_, args,
                                         runtime::countof(args));
}

void GuestGpu::MarkVblank() {
  // TODO: Enable profiling once ported
  // SCOPE_profile_cpu_f("gpu");

  // Increment vblank counter (so the game sees us making progress).
  if (command_processor_) {
    command_processor_->increment_counter();
  }

  // TODO(benvanik): we shouldn't need to do the dispatch here, but there's
  //     something wrong and the CP will block waiting for code that
  //     needs to be run in the interrupt.
  DispatchInterruptCallback(0, 2);
}

void GuestGpu::Pause() {
  paused_ = true;
  command_processor_->Pause();
}

void GuestGpu::Resume() {
  paused_ = false;
  command_processor_->Resume();
}

bool GuestGpu::Save(::runtime::stream::ByteStream* stream) {
  stream->Write<uint32_t>(interrupt_callback_);
  stream->Write<uint32_t>(interrupt_callback_data_);
  return command_processor_->Save(stream);
}

bool GuestGpu::Restore(::runtime::stream::ByteStream* stream) {
  interrupt_callback_ = stream->Read<uint32_t>();
  interrupt_callback_data_ = stream->Read<uint32_t>();
  return command_processor_->Restore(stream);
}

}  // namespace runtime::graphics
