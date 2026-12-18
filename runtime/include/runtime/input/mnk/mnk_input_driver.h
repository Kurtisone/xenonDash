/**
 * @file        runtime/input/mnk/mnk_input_driver.h
 * @brief       Keyboard/mouse input driver - maps MnK to Xbox 360 controller.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once

#include <chrono>

#include <runtime/input/input_driver.h>
#include <runtime/ui/window.h>
#include <runtime/ui/window_listener.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <queue>
#include <string>

namespace runtime::input::mnk {

void SetMouseLookActive(bool active);
bool IsMouseLookActive();

class MnkInputDriver final : public InputDriver,
                             public runtime::ui::WindowInputListener,
                             public runtime::ui::WindowListener {
 public:
  explicit MnkInputDriver(runtime::ui::Window* window, size_t window_z_order);
  ~MnkInputDriver() override;

  X_STATUS Setup() override;

  void EnumerateDevices(std::vector<DeviceInfo>& out) override;
  X_RESULT GetDeviceState(DeviceId id, X_INPUT_STATE* out_state) override;
  // Keyboard/mouse reach the host UI directly; exposing the emulated pad here
  // would double-apply every keypress in overlay navigation.
  X_RESULT GetDeviceStateUi(DeviceId, X_INPUT_STATE*) override {
    return X_ERROR_DEVICE_NOT_CONNECTED;
  }
  X_RESULT GetDeviceCapabilities(DeviceId id, uint32_t flags,
                                 X_INPUT_CAPABILITIES* out_caps) override;
  X_RESULT SetDeviceVibration(DeviceId id, X_INPUT_VIBRATION* vibration) override;
  X_RESULT GetDeviceKeystroke(DeviceId id, uint32_t flags,
                              X_INPUT_KEYSTROKE* out_keystroke) override;

  void OnWindowAvailable(runtime::ui::Window* window) override;

  // WindowInputListener
  void OnKeyDown(runtime::ui::KeyEvent& e) override;
  void OnKeyUp(runtime::ui::KeyEvent& e) override;
  void OnKeyChar(runtime::ui::KeyEvent& e) override;
  void OnMouseDown(runtime::ui::MouseEvent& e) override;
  void OnMouseUp(runtime::ui::MouseEvent& e) override;
  void OnMouseMove(runtime::ui::MouseEvent& e) override;

  // WindowListener
  void OnClosing(runtime::ui::UIEvent& e) override;
  void OnLostFocus(runtime::ui::UISetupEvent& e) override;
  void OnGotFocus(runtime::ui::UISetupEvent& e) override;

 private:
  bool IsEnabled() const;
  void SetKeyState(uint16_t vk, bool down);
  void EnqueueKeystroke(uint16_t vk_pad, bool down);
  /// Appends to the keystroke queue, evicting the oldest entry once it is full.
  void PushKeystroke(const X_INPUT_KEYSTROKE& ks);
  /// Queues one raw key for the guest, with its unicode and modifier state.
  /// Passthrough only.
  void EnqueueRawKeystroke(const runtime::ui::KeyEvent& e, bool down);
  /// Re-evaluates every bind against the current key state and queues a
  /// keystroke for each pad button that changed. Call with state_mutex_ held
  /// after any key or mouse button moves.
  void RefreshBoundKeystrokesLocked();

  // Called from the guest thread. The rest of the capture path stays on the UI
  // thread, since every Window call in it reaches SDL.
  void QueueMouseCaptureUpdate(bool should_capture);
  void ApplyMouseCaptureFromUIThread();
  void ReleaseMouseCaptureFromUIThread(runtime::ui::Window* window);
  void RecenterCursorFromUIThread(int32_t x, int32_t y);
  // Safe to call from any thread.
  void DetachFromWindow();

  // Only the UI thread writes it, so only guest thread access needs the lock.
  runtime::ui::Window* attached_window_ = nullptr;

  std::mutex state_mutex_;
  bool key_down_[256] = {};
  // Appuis survenus depuis la dernière interrogation (frappes brèves).
  bool key_latched_[256] = {};

  // Mouse delta tracking. Fractional because relative motion arrives in
  // fractions of a pixel, and truncating each event drops slow movement.
  // Filled on the UI thread, drained on the guest thread, hence the lock.
  float mouse_dx_ = 0.0f;
  float mouse_dy_ = 0.0f;

  // UI thread only.
  int32_t prev_mouse_x_ = 0;
  int32_t prev_mouse_y_ = 0;
  bool mouse_captured_ = false;
  // Whether the window has the pointer locked and is reporting relative motion.
  bool relative_mouse_mode_ = false;
  // Cursor visibility to restore on capture release - the window owner may run
  // an auto-hide policy that capture must not permanently override.
  runtime::ui::Window::CursorVisibility precapture_cursor_visibility_ =
      runtime::ui::Window::CursorVisibility::kVisible;

  // Guest thread to UI thread. The queued flag coalesces the posts.
  std::atomic<bool> mouse_capture_requested_{false};
  std::atomic<bool> mouse_capture_update_queued_{false};

  std::atomic<bool> has_focus_{true};

  // Keystroke queue. In passthrough it carries raw keys; otherwise the
  // VK_PAD_* codes of the bound buttons.
  std::queue<X_INPUT_KEYSTROKE> keystroke_queue_;
  // Which binds were pressed at the last evaluation, to diff against. One bit
  // per entry of the bind table.
  uint32_t bound_pressed_ = 0;

  // Synthèse des keystrokes à partir des transitions de l'état manette émulé
  // (les UI XUI, comme le Dashboard, ne lisent que XamInputGetKeystrokeEx).
  uint32_t keystroke_last_buttons_ = 0;
  int keystroke_repeat_idx_ = -1;
  bool keystroke_repeating_ = false;
  std::chrono::steady_clock::time_point keystroke_repeat_time_{};

  // Packet number incremented on state change
  uint32_t packet_number_ = 0;
};

}  // namespace runtime::input::mnk
