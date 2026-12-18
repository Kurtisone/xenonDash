/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <runtime/audio/audio_system.h>

namespace runtime::audio::nop {

class NopAudioSystem : public AudioSystem {
 public:
  explicit NopAudioSystem(exec::FunctionDispatcher* function_dispatcher);
  ~NopAudioSystem() override;

  static bool IsAvailable() { return true; }

  static std::unique_ptr<AudioSystem> Create(exec::FunctionDispatcher* function_dispatcher);

  X_STATUS CreateDriver(size_t index, runtime::thread::Semaphore* semaphore,
                        AudioDriver** out_driver) override;
  void DestroyDriver(AudioDriver* driver) override;
};

}  // namespace runtime::audio::nop
