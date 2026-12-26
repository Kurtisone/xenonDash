#pragma once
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

#include <functional>
#include <array>
#include <atomic>
#include <bitset>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <runtime/input/device_assignment.h>
#include <runtime/input/input.h>
#include <runtime/input/input_driver.h>
#include <runtime/input/state_merge.h>
#include <runtime/system/interfaces/input.h>

namespace runtime::ui {
class Window;
}

namespace runtime::input {

class InputSystem : public system::IInputSystem {
 public:
  explicit InputSystem(runtime::ui::Window* window);
  ~InputSystem() override;

  runtime::ui::Window* window() const { return window_; }

  X_STATUS Setup() override;
  void Shutdown() override;

  void AddDriver(std::unique_ptr<InputDriver> driver);
  void AttachWindow(runtime::ui::Window* window);
  void SetActiveCallback(std::function<bool()> callback);
  void SetMenuChordCallback(std::function<void()> callback);

  /// Replaces any previous assignment. Call before the guest starts polling.
  void SetDeviceAssignment(std::unique_ptr<DeviceAssignment> assignment);

  X_RESULT GetCapabilities(uint32_t user_index, uint32_t flags, X_INPUT_CAPABILITIES* out_caps);
  X_RESULT GetState(uint32_t user_index, X_INPUT_STATE* out_state);
  // Merged raw pad state for host UI overlays: all connected pads across all
  // drivers and devices, bypassing the is_active suppression and the
  // menu-chord edge tracking of the guest-facing GetState. Safe to call from
  // the UI thread. Returns false when no pad is connected.
  bool GetUiGamepadState(X_INPUT_GAMEPAD* out_gamepad);
  /// GetState for the emulator's own UI, which reads while the guest is blocked.
  X_RESULT GetStateForUI(uint32_t user_index, X_INPUT_STATE* out_state);
  X_RESULT SetState(uint32_t user_index, X_INPUT_VIBRATION* vibration);
  X_RESULT GetKeystroke(uint32_t user_index, uint32_t flags, X_INPUT_KEYSTROKE* out_keystroke);

  /// While any blocker is held the guest reads a neutral pad. Buttons still
  /// held when the last one drops stay masked until released, so the press
  /// that dismissed the dialog does not also reach the game.
  void AddUIInputBlocker();
  void RemoveUIInputBlocker();

  bool GetVibrationEnabled() const;
  void ToggleVibration();

  std::bitset<kMaxGuestUsers> GetConnectedUsers() const { return connected_users_; }
  /// Guest user whose device most recently produced a button press.
  uint32_t GetLastUsedUser() const { return last_used_user_; }

 private:
  using JoystickValue = std::pair<uint16_t, uint16_t>;
  /// Re-enumerates every driver and notifies the assignment when the set
  /// changed.
  void RefreshDevices();
  InputDriver* DriverForDevice(DeviceId id);
  std::optional<DeviceInfo> DeviceInfoFor(DeviceId id) const;
  /// The assignment's answer for a user, copied under devices_mutex_.
  std::vector<DeviceId> DevicesOfUser(uint32_t user_index) const;
  /// The device that speaks for a user, preferring the one most recently in
  /// the player's hands.
  DeviceId ChooseDeviceForUser(uint32_t user_index) const;

  void UpdateConnectedUser(uint32_t user_index, bool connected);
  void AdjustDeadzoneLevels(uint32_t user_index, X_INPUT_GAMEPAD* gamepad) const;
  X_INPUT_VIBRATION ModifyVibrationLevel(const X_INPUT_VIBRATION* vibration) const;

  runtime::ui::Window* window_ = nullptr;

  // RefreshDevices() reconstruit devices_/device_owners_, et il est appele depuis plusieurs fils :
  // le thread principal (lame Guide, GetStateForUI) et les fils invites (GetState, XInputGetState).
  // Sans ce verrou, un fil remplit les vecteurs pendant qu'un autre les lit ou les trie — c'est un
  // plantage dans std::stable_sort (segfault observe le 2026-11-20 sur Steam Deck, pile :
  // GuideFrame -> GetStateForUI -> RefreshDevices -> std::__merge_adaptive).
  mutable std::mutex devices_mutex_;

  std::vector<std::unique_ptr<InputDriver>> drivers_;
  std::function<bool()> active_callback_ = nullptr;
  std::function<void()> menu_chord_callback_ = nullptr;
  bool menu_chord_down_[kMaxGuestUsers] = {};  // per user: every slot is polled each frame

  std::unique_ptr<DeviceAssignment> assignment_;
  ActiveDeviceTracker active_devices_;

  // Ordered by ordinal. Ordinals are never recycled, so unplugging pad one
  // does not renumber pad two.
  std::vector<DeviceInfo> devices_;
  std::vector<InputDriver*> device_owners_;

  std::bitset<kMaxGuestUsers> connected_users_;
  uint32_t last_used_user_ = 0;
  // {left, right} stick maxima, scaling the deadzone percentages.
  std::array<std::pair<JoystickValue, JoystickValue>, kMaxGuestUsers> user_max_joystick_value_ = {};

  std::atomic<int> ui_input_blockers_{0};
  // Masked out per user until the guest sees them released.
  std::array<uint16_t, kMaxGuestUsers> consumed_buttons_ = {};
};

/// Create a default InputSystem with SDL + MnK + NOP drivers.
/// In tool mode, only the NOP driver is added.
std::unique_ptr<InputSystem> CreateDefaultInputSystem(bool tool_mode);

}  // namespace runtime::input
