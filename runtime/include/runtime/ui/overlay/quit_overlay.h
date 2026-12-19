/**
 * @file        ui/overlay/quit_overlay.h
 *
 * @brief       "Quit the game?" confirmation dialog, usable with a gamepad.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <vector>

#include <runtime/ui/imgui_dialog.h>

namespace runtime::ui {

// Small centered confirmation that lets the player leave the game from the
// couch: guest input is gated while it is open, so it reads the pad through
// the poll callback (raw UI state), and also takes keyboard and mouse input.
class QuitDialog final : public ImGuiDialog {
 public:
  struct Gamepad {
    bool connected = false;
    uint16_t buttons = 0;  // X_INPUT_GAMEPAD_* bits
    int16_t thumb_ly = 0;
  };
  using PollGamepadCallback = std::function<Gamepad()>;
  using ActionCallback = std::function<void()>;
  // The game's language, for this dialog and the settings it offers.
  static void SetFrench(bool french);
  static const char* Text(const char* english, const char* french);
  // Optional frame rate row: applied as soon as it changes. No rates, no row.
  struct FrameRate {
    std::vector<int> rates;
    int current = 0;
    std::function<void(int)> set;
    const char* format = "Frame rate: %d FPS";
    // Non-empty: the row shows labels[index of current] instead of `format`.
    std::vector<const char*> labels;
    const char* title = "";  // label prefix with `labels`, e.g. "Window mode"
  };

  // Optional vsync row, the same way. No callback, no row.
  struct Vsync {
    bool enabled = false;
    std::function<void(bool)> set;
  };

  QuitDialog(ImGuiDrawer* imgui_drawer, PollGamepadCallback poll_gamepad, ActionCallback on_quit,
             ActionCallback on_cancel, FrameRate frame_rate, Vsync vsync, FrameRate resolution,
             FrameRate aspect);

  // Window mode and picture shape rows. With `display_only` the dialog is a plain
  // "Display" menu (no quit question): A / B / Enter / Esc close it.
  void SetDisplayRows(FrameRate window_mode, FrameRate present_aspect, bool display_only);

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  enum Choice : int { kCancel = 0, kQuit = 1, kFrameRate = 2, kVsync = 3, kResolution = 4, kAspect = 5, kWindow = 6, kPresent = 7 };

  FrameRate* ChoiceFor(int row);

  PollGamepadCallback poll_gamepad_;
  ActionCallback on_quit_;
  ActionCallback on_cancel_;
  FrameRate frame_rate_;
  Vsync vsync_;
  FrameRate resolution_;
  FrameRate aspect_;
  FrameRate window_mode_;
  FrameRate present_aspect_;
  bool display_only_ = false;
  int selection_ = kCancel;
  // The buttons that opened the dialog (a chord including Start, or A on a
  // menu) are still held on the first frames; ignore them until released.
  uint16_t previous_buttons_ = 0xFFFF;
  int previous_stick_direction_ = 0;
  // Same for the key that opened it (Escape is queued before the first draw).
  int frames_drawn_ = 0;
  bool acted_ = false;
};

}  // namespace runtime::ui
