/**
 * @file        ui/overlay/quit_overlay.cpp
 *
 * @brief       "Quit the game?" confirmation dialog. See quit_overlay.h.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#include <atomic>
#include <runtime/ui/overlay/quit_overlay.h>

#include <algorithm>
#include <cstdio>
#include <utility>
#include <vector>

#include <imgui.h>

namespace runtime::ui {

namespace {
std::atomic<bool> g_french{false};
}

void QuitDialog::SetFrench(bool french) { g_french.store(french, std::memory_order_relaxed); }
const char* QuitDialog::Text(const char* english, const char* french) {
  return g_french.load(std::memory_order_relaxed) ? french : english;
}

namespace {

// X_INPUT_GAMEPAD_* bits, kept local so the UI layer does not depend on input.
constexpr uint16_t kPadDpadUp = 0x0001;
constexpr uint16_t kPadDpadDown = 0x0002;
constexpr uint16_t kPadDpadLeft = 0x0004;
constexpr uint16_t kPadDpadRight = 0x0008;
constexpr uint16_t kPadA = 0x1000;
constexpr uint16_t kPadB = 0x2000;
constexpr int16_t kStickThreshold = 16000;

}  // namespace

QuitDialog::QuitDialog(ImGuiDrawer* imgui_drawer, PollGamepadCallback poll_gamepad,
                       ActionCallback on_quit, ActionCallback on_cancel, FrameRate frame_rate,
                       Vsync vsync, FrameRate resolution, FrameRate aspect)
    : ImGuiDialog(imgui_drawer),
      poll_gamepad_(std::move(poll_gamepad)),
      on_quit_(std::move(on_quit)),
      on_cancel_(std::move(on_cancel)),
      frame_rate_(std::move(frame_rate)),
      vsync_(std::move(vsync)),
      resolution_(std::move(resolution)),
      aspect_(std::move(aspect)) {}

void QuitDialog::SetDisplayRows(FrameRate window_mode, FrameRate present_aspect, bool display_only) {
  window_mode_ = std::move(window_mode);
  present_aspect_ = std::move(present_aspect);
  display_only_ = display_only;
  if (display_only_) {
    selection_ = !window_mode_.rates.empty() ? kWindow : kPresent;
  }
}

QuitDialog::FrameRate* QuitDialog::ChoiceFor(int row) {
  switch (row) {
    case kFrameRate: return &frame_rate_;
    case kResolution: return &resolution_;
    case kAspect: return &aspect_;
    case kWindow: return &window_mode_;
    case kPresent: return &present_aspect_;
    default: return nullptr;
  }
}

void QuitDialog::OnDraw(ImGuiIO& io) {
  if (acted_) {
    return;
  }

  // Gamepad: edge-triggered, so a held button or stick moves only once.
  bool confirm = false;
  bool cancel = false;
  int move_x = 0;
  int move_y = 0;
  if (poll_gamepad_) {
    Gamepad pad = poll_gamepad_();
    uint16_t buttons = pad.connected ? pad.buttons : 0;
    uint16_t pressed = buttons & ~previous_buttons_;
    previous_buttons_ = buttons;
    move_x = (pressed & kPadDpadLeft) ? -1 : (pressed & kPadDpadRight) ? 1 : 0;
    move_y = (pressed & kPadDpadUp) ? -1 : (pressed & kPadDpadDown) ? 1 : 0;
    int stick_direction = 0;
    if (pad.connected && pad.thumb_ly > kStickThreshold) {
      stick_direction = -1;
    } else if (pad.connected && pad.thumb_ly < -kStickThreshold) {
      stick_direction = 1;
    }
    if (stick_direction != 0 && stick_direction != previous_stick_direction_) {
      move_y = stick_direction;
    }
    previous_stick_direction_ = stick_direction;
    confirm |= (pressed & kPadA) != 0;
    cancel |= (pressed & kPadB) != 0;
  }

  // Keyboard, once the opening key press has been consumed.
  if (++frames_drawn_ > 2) {
    move_x = ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false)    ? -1
             : ImGui::IsKeyPressed(ImGuiKey_RightArrow, false) ? 1
                                                               : move_x;
    move_y = ImGui::IsKeyPressed(ImGuiKey_UpArrow, false)     ? -1
             : ImGui::IsKeyPressed(ImGuiKey_DownArrow, false) ? 1
                                                              : move_y;
    confirm |= ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
               ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false) ||
               ImGui::IsKeyPressed(ImGuiKey_Space, false);
    cancel |= ImGui::IsKeyPressed(ImGuiKey_Escape, false);
  }

  // Up and down go through the rows, top to bottom; left and right change the
  // row's value, or go between the buttons.
  const int rate_count = int(frame_rate_.rates.size());
  const bool has_vsync = bool(vsync_.set);
  std::vector<int> rows;
  if (rate_count) rows.push_back(kFrameRate);
  if (!resolution_.rates.empty()) rows.push_back(kResolution);
  if (!aspect_.rates.empty()) rows.push_back(kAspect);
  if (has_vsync) rows.push_back(kVsync);
  if (!window_mode_.rates.empty()) rows.push_back(kWindow);
  if (!present_aspect_.rates.empty()) rows.push_back(kPresent);
  if (!display_only_) rows.push_back(kCancel);
  if (rows.empty()) rows.push_back(kCancel);
  if (move_y != 0) {
    const int current_row = selection_ == kQuit ? kCancel : selection_;
    const auto found = std::find(rows.begin(), rows.end(), current_row);
    const int index = std::clamp(int(found - rows.begin()) + move_y, 0, int(rows.size()) - 1);
    if (rows[index] != current_row) selection_ = rows[index];
  }
  if (FrameRate* picked = ChoiceFor(selection_)) {
    FrameRate& choice = *picked;
    if (move_x != 0) {
      const int count = int(choice.rates.size());
      int index = 0;
      for (int i = 0; i < count; ++i) {
        if (choice.rates[i] == choice.current) index = i;
      }
      choice.current = choice.rates[(index + move_x + count) % count];
      if (choice.set) {
        choice.set(choice.current);
      }
    }
  } else if (selection_ == kVsync) {
    if (move_x != 0) {
      vsync_.enabled = !vsync_.enabled;
      vsync_.set(vsync_.enabled);
    }
  } else if (move_x != 0) {
    selection_ = selection_ == kCancel ? kQuit : kCancel;
  }

  ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                          ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  ImGui::SetNextWindowBgAlpha(0.92f);
  ImGui::PushFont(nullptr, 26.0f);
  if (ImGui::Begin(display_only_ ? "##display_dialog" : "##quit_dialog", nullptr,
                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize)) {
    const auto option = [](bool selected, const char* text) {
      ImGui::TextColored(selected ? ImVec4(0.45f, 1.0f, 0.5f, 1.0f) : ImVec4(0.6f, 0.6f, 0.6f, 1.0f),
                         "%s %s %s", selected ? "<" : " ", text, selected ? ">" : " ");
    };
    if (rate_count) {
      char text[64];
      std::snprintf(text, sizeof(text), frame_rate_.format, frame_rate_.current);
      option(selection_ == kFrameRate, text);
    }
    if (!resolution_.rates.empty()) {
      char text[64];
      std::snprintf(text, sizeof(text), resolution_.format, resolution_.current);
      option(selection_ == kResolution, text);
    }
    if (!aspect_.rates.empty()) {
      char text[64];
      std::snprintf(text, sizeof(text), aspect_.format, aspect_.current);
      option(selection_ == kAspect, text);
    }
    for (int row : {int(kWindow), int(kPresent)}) {
      const FrameRate* c = ChoiceFor(row);
      if (c->rates.empty()) continue;
      const char* label = "";
      for (size_t i = 0; i < c->rates.size() && i < c->labels.size(); ++i)
        if (c->rates[i] == c->current) label = c->labels[i];
      char text[96];
      std::snprintf(text, sizeof(text), "%s : %s", c->title, label);
      option(selection_ == row, text);
    }
    if (has_vsync) {
      option(selection_ == kVsync, vsync_.enabled ? Text("VSync: On", "VSync : Oui") : Text("VSync: Off", "VSync : Non"));
    }
    if (display_only_) {
      ImGui::Dummy(ImVec2(0.0f, 8.0f));
    } else {
    if (rows.size() > 1) {
      ImGui::Dummy(ImVec2(0.0f, 8.0f));
    }
    ImGui::TextUnformatted(Text("Quit the game?", "Quitter le jeu ?"));
    ImGui::PushFont(nullptr, 18.0f);
    ImGui::TextDisabled("%s", Text("Unsaved progress is lost.", "La progression non sauvegardée est perdue."));
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    const ImVec2 button_size(180.0f, 0.0f);
    const char* labels[] = {Text("Cancel", "Annuler"), Text("Quit", "Quitter")};
    for (int i = kCancel; i <= kQuit; ++i) {
      if (i != kCancel) {
        ImGui::SameLine();
      }
      // The selection must read at a glance from the couch: a bright, outlined
      // button against a dim one.
      const bool selected = selection_ == i;
      const ImVec4 fill = selected ? ImVec4(0.20f, 0.62f, 0.25f, 1.0f)
                                   : ImVec4(0.18f, 0.18f, 0.18f, 1.0f);
      ImGui::PushStyleColor(ImGuiCol_Button, fill);
      ImGui::PushStyleColor(ImGuiCol_ButtonHovered, fill);
      ImGui::PushStyleColor(ImGuiCol_Text, selected ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                                                    : ImVec4(0.6f, 0.6f, 0.6f, 1.0f));
      ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(1.0f, 1.0f, 1.0f, selected ? 1.0f : 0.0f));
      ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 2.0f);
      if (ImGui::Button(labels[i], button_size)) {
        selection_ = i;
        confirm = true;
      }
      ImGui::PopStyleVar();
      ImGui::PopStyleColor(4);
    }
    }  // !display_only_
    ImGui::PushFont(nullptr, 16.0f);
    ImGui::TextDisabled("%s", rows.size() > 1
                                  ? Text("Up / Down: row    A / Enter: select    B / Esc: back",
                                         "Haut / Bas : ligne    A / Entrée : choisir    B / Échap : retour")
                                  : Text("A / Enter: select    B / Esc: back",
                                         "A / Entrée : choisir    B / Échap : retour"));
    ImGui::PopFont();
  }
  ImGui::End();
  ImGui::PopFont();

  if (cancel || (confirm && (display_only_ || selection_ != kQuit))) {
    acted_ = true;
    if (on_cancel_) {
      on_cancel_();
    }
  } else if (confirm && selection_ == kQuit) {
    acted_ = true;
    if (on_quit_) {
      on_quit_();
    }
  }
}

}  // namespace runtime::ui
