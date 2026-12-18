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

#include <algorithm>
#include <chrono>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <condition_variable>
#include <mutex>
#include <thread>

#include <runtime/assert.h>
#include <runtime/audio/audio_driver.h>
#include <runtime/audio/audio_system.h>
#include <runtime/audio/flags.h>
#include <runtime/audio/xma/decoder.h>
#include <runtime/dbg.h>
#include <runtime/logging.h>
#include <runtime/math.h>
#include <runtime/memory/ring_buffer.h>
#include <runtime/stream.h>
#include <runtime/string/buffer.h>
#include <runtime/platform/fpscr.h>
#include <runtime/system/thread_state.h>
#include <runtime/thread.h>
#include <runtime/cvar.h>

RTCVAR_DEFINE_INT32(
    audio_maxqframes, 16, "Audio",
    "Max buffered audio frames (range 2-64). Lower reduces latency and keeps the guest "
    "audio engine closer to hardware-like lockstep with playback (real hardware double "
    "buffers, ~2); may cause stuttering if too low for the machine.");

RTCVAR_DEFINE_INT32(audio_worker_thread_priority, 1, "Audio",
                     "Native audio worker thread priority (-2 lowest, -1 below normal, 0 normal, "
                     "1 above normal, 2 highest). The worker runs the guest's audio mixing on a "
                     "~5.3 ms deadline; above-normal keeps it scheduled ahead of the busy "
                     "emulation threads to avoid underrun crackle.")
    .range(-2, 2);

RTCVAR_DEFINE_BOOL(audio_worker_stats, false, "Audio",
                    "Log every 5 seconds how the audio worker spent its time: waiting for the "
                    "driver, in the guest's audio callback, and how many callbacks ran")
    .lifecycle(runtime::cvar::Lifecycle::kHotReload);

RTCVAR_DEFINE_BOOL(audio_silent_realtime, false, "Audio",
                    "When no audio device opens, still consume the guest's audio frames at "
                    "real-time rate instead of as fast as they come (closer to a machine with "
                    "sound, for testing)");

RTCVAR_DEFINE_INT32(audio_silent_burst, 1, "Audio",
                     "With audio_silent_realtime, consume this many frames at a time, as a "
                     "device with a larger period does (4 = PipeWire's 1024 samples)")
    .range(1, 16);

RTCVAR_DEFINE_STRING(audio_dump_path, "", "Audio",
                      "Append every audio frame the guest submits to this file, as raw 5.1 "
                      "(256 big-endian floats per channel, channels in sequence), to inspect "
                      "the guest's own mix for clicks or clipping (empty = off)");

namespace {

class SilentAudioDriver final : public runtime::audio::AudioDriver {
 public:
  SilentAudioDriver(runtime::memory::Memory* memory, runtime::thread::Semaphore* semaphore)
      : AudioDriver(memory), semaphore_(semaphore) {
    if (semaphore_ && RTCVAR_GET(audio_silent_realtime)) {
      pacer_ = std::thread([this] { PacerMain(); });
    }
  }

  ~SilentAudioDriver() override {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      stopping_ = true;
    }
    cv_.notify_one();
    if (pacer_.joinable()) {
      pacer_.join();
    }
  }

  void SubmitFrame(uint32_t /*samples_ptr*/) override {
    if (!semaphore_) {
      return;
    }
    if (!pacer_.joinable()) {
      semaphore_->Release(1, nullptr);
      return;
    }
    {
      std::lock_guard<std::mutex> lock(mutex_);
      submitted_++;
    }
    cv_.notify_one();
  }

 private:
  // Consumes the submitted frames at the rate a device plays them (256
  // samples at 48 kHz), so the guest's audio clock runs as with real output.
  void PacerMain() {
    constexpr auto kFramePeriod = std::chrono::microseconds(256 * 1000000 / 48000);
    auto next = std::chrono::steady_clock::now();
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
      cv_.wait(lock, [this] { return stopping_ || submitted_; });
      if (stopping_) {
        return;
      }
      // A device with a large period (PipeWire's 1024 samples on the Steam
      // Deck) consumes, and so credits, several frames at once.
      const uint32_t burst = uint32_t(std::clamp(RTCVAR_GET(audio_silent_burst), 1, 16));
      next = std::max(next + kFramePeriod * burst, std::chrono::steady_clock::now());
      if (cv_.wait_until(lock, next, [this] { return stopping_; })) {
        return;
      }
      const uint32_t count = std::min(submitted_, burst);
      submitted_ -= count;
      semaphore_->Release(int(count), nullptr);
    }
  }

  runtime::thread::Semaphore* semaphore_;
  std::thread pacer_;
  std::mutex mutex_;
  std::condition_variable cv_;
  uint32_t submitted_ = 0;
  bool stopping_ = false;
};

int32_t AudioWorkerNativePriority() {
  switch (std::clamp(RTCVAR_GET(audio_worker_thread_priority), -2, 2)) {
    case -2:
      return runtime::thread::ThreadPriority::kLowest;
    case -1:
      return runtime::thread::ThreadPriority::kBelowNormal;
    case 1:
      return runtime::thread::ThreadPriority::kAboveNormal;
    case 2:
      return runtime::thread::ThreadPriority::kHighest;
    case 0:
    default:
      return runtime::thread::ThreadPriority::kNormal;
  }
}

}  // namespace

// As with normal Microsoft, there are like twelve different ways to access
// the audio APIs. Early games use XMA*() methods almost exclusively to touch
// decoders. Later games use XAudio*() and direct memory writes to the XMA
// structures (as opposed to the XMA* calls), meaning that we have to support
// both.
//
// For ease of implementation, most audio related processing is handled in
// AudioSystem, and the functions here call off to it.
// The XMA*() functions just manipulate the audio system in the guest context
// and let the normal AudioSystem handling take it, to prevent duplicate
// implementations. They can be found in xboxkrnl_audio_xma.cc

namespace runtime::audio {

namespace {
constexpr std::chrono::milliseconds kWorkerShutdownTimeout{500};
}  // namespace

AudioSystem::AudioSystem(exec::FunctionDispatcher* function_dispatcher)
    : memory_(function_dispatcher->memory()),
      function_dispatcher_(function_dispatcher),
      worker_running_(false) {
  std::memset(clients_, 0, sizeof(clients_));

  queued_frames_ = std::min(
      static_cast<uint32_t>(kMaximumQueuedFrames),
      std::max(static_cast<uint32_t>(RTCVAR_GET(audio_maxqframes)), static_cast<uint32_t>(2)));

  for (size_t i = 0; i < kMaximumClientCount; ++i) {
    client_semaphores_[i] = runtime::thread::Semaphore::Create(0, queued_frames_);
    assert_not_null(client_semaphores_[i]);
    wait_handles_[i] = client_semaphores_[i].get();
  }
  shutdown_event_ = runtime::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(shutdown_event_);
  wait_handles_[kMaximumClientCount] = shutdown_event_.get();

  xma_decoder_ = std::make_unique<runtime::audio::XmaDecoder>(function_dispatcher_);

  resume_event_ = runtime::thread::Event::CreateAutoResetEvent(false);
  assert_not_null(resume_event_);
}

AudioSystem::~AudioSystem() {
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }
}

X_STATUS AudioSystem::Setup(system::KernelState* kernel_state) {
  X_STATUS result = xma_decoder_->Setup(kernel_state);
  if (result) {
    return result;
  }

  worker_running_ = true;
  worker_thread_ = system::object_ref<system::XHostThread>(
      new system::XHostThread(kernel_state, 128 * 1024, 0, [this]() {
        WorkerThreadMain();
        return 0;
      }));

  worker_thread_->set_name("Audio Worker");
  worker_thread_->Create();
  if (worker_thread_->thread()) {
    worker_thread_->thread()->set_priority(AudioWorkerNativePriority());
  }

  return X_STATUS_SUCCESS;
}

void AudioSystem::WorkerThreadMain() {
  // Initialize driver and ringbuffer.
  Initialize();

  // Main run loop.
  uint32_t diag_pump_count = 0;
  using StatsClock = std::chrono::steady_clock;
  auto stats_start = StatsClock::now();
  StatsClock::duration stats_wait{}, stats_callback{}, stats_callback_max{};
  uint32_t stats_waits = 0, stats_callbacks = 0;
  while (worker_running_) {
    const bool stats_enabled = RTCVAR_GET(audio_worker_stats);
    if (stats_enabled && StatsClock::now() - stats_start >= std::chrono::seconds(5)) {
      using Ms = std::chrono::duration<double, std::milli>;
      const double window_ms = Ms(StatsClock::now() - stats_start).count();
      RTAPU_INFO(
          "Audio worker ({:.1f}s): waits={} waiting={:.0f}% callbacks={} ({:.1f}/s) "
          "in_callback={:.0f}% callback_avg={:.3f}ms max={:.3f}ms",
          window_ms / 1000.0, stats_waits, 100.0 * Ms(stats_wait).count() / window_ms,
          stats_callbacks, stats_callbacks * 1000.0 / window_ms,
          100.0 * Ms(stats_callback).count() / window_ms,
          stats_callbacks ? Ms(stats_callback).count() / stats_callbacks : 0.0,
          Ms(stats_callback_max).count());
      stats_start = StatsClock::now();
      stats_wait = stats_callback = stats_callback_max = {};
      stats_waits = stats_callbacks = 0;
    }
    const auto wait_start = StatsClock::now();
    // These handles signify the number of submitted samples. Once we reach
    // 64 samples, we wait until our audio backend releases a semaphore
    // (signaling a sample has finished playing)
    auto result = runtime::thread::WaitAny(wait_handles_, runtime::countof(wait_handles_), true,
                                       std::chrono::milliseconds(500));
    if (stats_enabled) {
      stats_wait += StatsClock::now() - wait_start;
      stats_waits++;
    }
    if (result.first == runtime::thread::WaitResult::kFailed) {
      RTAPU_WARN("AudioWorker: WaitAny failed");
      continue;
    }

    if (result.first == runtime::thread::WaitResult::kTimeout) {
      if (diag_pump_count < 5) {
        RTAPU_NOISY_DEBUG("AudioWorker: WaitAny timed out (no semaphore signals)");
      }
    }

    if (result.first == thread::WaitResult::kSuccess && result.second == kMaximumClientCount) {
      // Shutdown event signaled.
      if (paused_) {
        pause_fence_.Signal();
        thread::Wait(resume_event_.get(), false);
      }

      continue;
    }

    // Number of clients pumped
    bool pumped = false;
    if (result.first == runtime::thread::WaitResult::kSuccess) {
      auto index = result.second;

      auto global_lock = global_critical_region_.Acquire();
      uint32_t client_callback = clients_[index].callback;
      uint32_t client_callback_arg = clients_[index].wrapped_callback_arg;
      global_lock.unlock();

      if (client_callback) {
        if (diag_pump_count < 10) {
          RTAPU_DEBUG("AudioWorker: dispatching callback {:08X} with arg {:08X} for client {}",
                       client_callback, client_callback_arg, index);
        }
        SCOPE_profile_cpu_i("apu", "runtime::audio::AudioSystem->client_callback");
        uint64_t args[] = {client_callback_arg};
        const auto callback_start = StatsClock::now();
        function_dispatcher_->Execute(worker_thread_->thread_state(), client_callback, args,
                                      runtime::countof(args));
        if (stats_enabled) {
          const auto callback_time = StatsClock::now() - callback_start;
          stats_callback += callback_time;
          stats_callback_max = std::max(stats_callback_max, callback_time);
          stats_callbacks++;
        }
        // Guest execution can return with host FP exceptions unmasked (the
        // FPSCR emulation leaks MXCSR state); the first host float op on this
        // thread then traps (seen as STATUS_FLOAT_INEXACT_RESULT in the gap
        // logging below). Re-mask before doing any host-side work.
        {
          const uint32_t csr = runtime::platform::FPSCRPlatform::getcsr();
          uint32_t masked = csr;
          runtime::platform::FPSCRPlatform::InitHostExceptions(masked);
          if (csr != masked) {
            runtime::platform::FPSCRPlatform::setcsr(masked);
          }
        }
        if (diag_pump_count < 10) {
          RTAPU_DEBUG("AudioWorker: callback returned for client {}", index);
        }
        diag_pump_count++;
      } else {
        RTAPU_DEBUG("AudioWorker: semaphore signaled for client {} but callback is 0", index);
      }

      pumped = true;
    }

    if (!worker_running_) {
      break;
    }

    if (!pumped) {
      SCOPE_profile_cpu_i("apu", "Sleep");
      runtime::thread::Sleep(std::chrono::milliseconds(500));
    }
  }
  worker_running_ = false;

  // TODO(benvanik): call module API to kill?
}

int AudioSystem::FindFreeClient() {
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      return i;
    }
  }

  return -1;
}

void AudioSystem::Initialize() {}

void AudioSystem::Shutdown() {
  if (!worker_running_) {
    return;
  }

  // Shut down XMA decoder first - its worker can stall in FFmpeg
  if (xma_decoder_) {
    xma_decoder_->Shutdown();
  }

  worker_running_ = false;
  shutdown_event_->Set();
  if (worker_thread_) {
    // The worker may be stuck inside a guest callback that is itself blocked on
    // guest objects (e.g. KeWaitForMultipleObjects), so terminating is the last
    // resort. Give it a chance to unwind first: TerminateThread abandons any
    // lock the thread holds, including the CRT heap lock.
    runtime::thread::Thread* host_thread = worker_thread_->thread();
    bool exited = host_thread && runtime::thread::Wait(host_thread, false, kWorkerShutdownTimeout) ==
                                     runtime::thread::WaitResult::kSuccess;
    if (!exited) {
      RTAPU_WARN("Audio worker did not exit within {} ms; terminating",
                  kWorkerShutdownTimeout.count());
      worker_thread_->Terminate(0);
    }
    worker_thread_.reset();
  }

  // Destroy all active client drivers (closes SDL audio devices, stopping
  // callback threads) before the semaphores they reference are destroyed.
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      DestroyDriver(clients_[i].driver);
      if (clients_[i].wrapped_callback_arg) {
        memory()->SystemHeapFree(clients_[i].wrapped_callback_arg);
      }
      clients_[i] = {nullptr, 0, 0, 0, false};
    }
  }
}

X_STATUS AudioSystem::RegisterClient(uint32_t callback, uint32_t callback_arg, size_t* out_index) {
  RTAPU_DEBUG("AudioSystem::RegisterClient: callback={:08X} callback_arg={:08X}", callback,
               callback_arg);
  auto global_lock = global_critical_region_.Acquire();

  auto index = FindFreeClient();
  assert_true(index >= 0);
  RTAPU_DEBUG("AudioSystem::RegisterClient: using client index={} queued_frames={}", index,
               queued_frames_);

  auto client_semaphore = client_semaphores_[index].get();
  auto ret = client_semaphore->Release(queued_frames_, nullptr);
  assert_true(ret);

  AudioDriver* driver;
  auto result = CreateDriver(index, client_semaphore, &driver);
  if (XFAILED(result)) {
    RTAPU_WARN(
        "AudioSystem::RegisterClient: audio driver creation failed with status {:08X}; "
        "using silent audio fallback",
        result);
    driver = new SilentAudioDriver(memory_, client_semaphore);
  }
  assert_not_null(driver);

  uint32_t ptr = memory()->SystemHeapAlloc(0x4);
  memory::store_and_swap<uint32_t>(memory()->TranslateVirtual(ptr), callback_arg);

  clients_[index] = {driver, callback, callback_arg, ptr, true};

  if (out_index) {
    *out_index = index;
  }

  return X_STATUS_SUCCESS;
}

void AudioSystem::SubmitFrame(size_t index, uint32_t samples_ptr) {
  SCOPE_profile_cpu_f("apu");

  static uint32_t submit_count = 0;
  if (submit_count < 10) {
    RTAPU_DEBUG("AudioSystem::SubmitFrame called: index={} samples_ptr={:08X}", index,
                 samples_ptr);
    submit_count++;
  }

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  assert_true(clients_[index].driver != NULL);

  const std::string dump_path = RTCVAR_GET(audio_dump_path);
  if (!dump_path.empty()) {
    static FILE* dump_file = [&dump_path] {
      FILE* file = std::fopen(dump_path.c_str(), "ab");
      if (file) {
        RTAPU_INFO("Recording the guest's audio frames to {}", dump_path);
      } else {
        RTAPU_ERROR("Can't open audio_dump_path {}: {}", dump_path, std::strerror(errno));
      }
      return file;
    }();
    if (dump_file) {
      std::fwrite(memory()->TranslateVirtual(samples_ptr), sizeof(float), 256 * 6, dump_file);
    }
  }

  (clients_[index].driver)->SubmitFrame(samples_ptr);
}

void AudioSystem::UnregisterClient(size_t index) {
  SCOPE_profile_cpu_f("apu");

  auto global_lock = global_critical_region_.Acquire();
  assert_true(index < kMaximumClientCount);
  DestroyDriver(clients_[index].driver);
  memory()->SystemHeapFree(clients_[index].wrapped_callback_arg);
  clients_[index] = {nullptr, 0, 0, 0, false};

  // Drain the semaphore of its count.
  auto client_semaphore = client_semaphores_[index].get();
  runtime::thread::WaitResult wait_result;
  do {
    wait_result = runtime::thread::Wait(client_semaphore, false, std::chrono::milliseconds(0));
  } while (wait_result == runtime::thread::WaitResult::kSuccess);
  assert_true(wait_result == runtime::thread::WaitResult::kTimeout);
}

bool AudioSystem::Save(stream::ByteStream* stream) {
  stream->Write(kAudioSaveSignature);

  // Count the number of used clients first.
  // Any gaps should be handled gracefully.
  uint32_t used_clients = 0;
  for (size_t i = 0; i < kMaximumClientCount; i++) {
    if (clients_[i].in_use) {
      used_clients++;
    }
  }

  stream->Write(used_clients);
  for (uint32_t i = 0; i < kMaximumClientCount; i++) {
    auto& client = clients_[i];
    if (!client.in_use) {
      continue;
    }

    stream->Write(i);
    stream->Write(client.callback);
    stream->Write(client.callback_arg);
    stream->Write(client.wrapped_callback_arg);
  }

  return true;
}

bool AudioSystem::Restore(stream::ByteStream* stream) {
  if (stream->Read<uint32_t>() != kAudioSaveSignature) {
    RTAPU_ERROR("AudioSystem::Restore - Invalid magic value!");
    return false;
  }

  uint32_t num_clients = stream->Read<uint32_t>();
  for (uint32_t i = 0; i < num_clients; i++) {
    auto id = stream->Read<uint32_t>();
    assert_true(id < kMaximumClientCount);

    auto& client = clients_[id];

    // Reset the semaphore and recreate the driver ourselves.
    if (client.driver) {
      UnregisterClient(id);
    }

    client.callback = stream->Read<uint32_t>();
    client.callback_arg = stream->Read<uint32_t>();
    client.wrapped_callback_arg = stream->Read<uint32_t>();

    client.in_use = true;

    auto client_semaphore = client_semaphores_[id].get();
    auto ret = client_semaphore->Release(queued_frames_, nullptr);
    assert_true(ret);

    AudioDriver* driver = nullptr;
    auto status = CreateDriver(id, client_semaphore, &driver);
    if (XFAILED(status)) {
      RTAPU_WARN(
          "AudioSystem::Restore - Call to CreateDriver failed with status "
          "{:08X}; using silent audio fallback",
          status);
      driver = new SilentAudioDriver(memory_, client_semaphore);
    }

    assert_not_null(driver);
    client.driver = driver;
  }

  return true;
}

void AudioSystem::Pause() {
  if (paused_) {
    return;
  }
  paused_ = true;

  // Kind of a hack, but it works.
  shutdown_event_->Set();
  pause_fence_.Wait();

  xma_decoder_->Pause();
}

void AudioSystem::Resume() {
  if (!paused_) {
    return;
  }
  paused_ = false;

  resume_event_->Set();

  xma_decoder_->Resume();
}

}  // namespace runtime::audio
