// dash - backend audio "silencieux" pour machines sans carte son.
//
// Le NopAudioSystem du runtime refuse de créer un pilote (X_STATUS_NOT_IMPLEMENTED), ce
// qui fait échouer XAudioRegisterRenderDriverClient : le Dashboard désenregistre alors
// la classe XUI XuiSoundXAudio et aucune scène ne se charge.
//
// Ici, le pilote accepte les trames et les jette, en libérant le sémaphore du client
// au rythme d'une vraie sortie (256 échantillons à 48 kHz = 5,33 ms par trame), pour
// que le moteur audio invité soit cadencé normalement.

#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

#include <runtime/audio/audio_driver.h>
#include <runtime/audio/audio_system.h>
#include <runtime/thread.h>

namespace dash::audio {

using runtime::X_STATUS;  // requis par la macro X_STATUS_SUCCESS

class NullAudioDriver final : public runtime::audio::AudioDriver {
 public:
  NullAudioDriver(runtime::memory::Memory* memory, runtime::thread::Semaphore* semaphore)
      : AudioDriver(memory), semaphore_(semaphore), worker_([this] { Run(); }) {}

  ~NullAudioDriver() override {
    running_ = false;
    if (worker_.joinable()) worker_.join();
  }

  void SubmitFrame(uint32_t /*samples_ptr*/) override { pending_.fetch_add(1); }

 private:
  static constexpr auto kFramePeriod = std::chrono::microseconds(256 * 1000000 / 48000);

  void Run() {
    auto next = std::chrono::steady_clock::now();
    while (running_) {
      next += kFramePeriod;
      std::this_thread::sleep_until(next);
      // Une trame "jouée" : on rend une place au client, comme le ferait la carte son.
      uint32_t p = pending_.load();
      while (p > 0 && !pending_.compare_exchange_weak(p, p - 1)) {
      }
      if (p > 0) semaphore_->Release(1, nullptr);
    }
  }

  runtime::thread::Semaphore* semaphore_;
  std::atomic<uint32_t> pending_{0};
  std::atomic<bool> running_{true};
  std::thread worker_;
};

class NullAudioSystem final : public runtime::audio::AudioSystem {
 public:
  explicit NullAudioSystem(runtime::exec::FunctionDispatcher* fd) : AudioSystem(fd) {}

  static std::unique_ptr<runtime::audio::AudioSystem> Create(runtime::exec::FunctionDispatcher* fd) {
    return std::make_unique<NullAudioSystem>(fd);
  }

 protected:
  runtime::X_STATUS CreateDriver(size_t /*index*/, runtime::thread::Semaphore* semaphore,
                        runtime::audio::AudioDriver** out_driver) override {
    *out_driver = new NullAudioDriver(memory(), semaphore);
    return X_STATUS_SUCCESS;
  }

  void DestroyDriver(runtime::audio::AudioDriver* driver) override { delete driver; }
};

}  // namespace dash::audio
