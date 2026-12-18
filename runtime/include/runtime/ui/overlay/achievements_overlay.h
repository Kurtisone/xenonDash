/**
 * @file        runtime/ui/overlay/achievements_overlay.h
 * @brief       Default ImGui achievements overlay dialog.
 *
 * @copyright   Copyright (c) 2026 Rien Gupta <rgupta9@scu.edu>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */
#pragma once

#include <runtime/system/achievement_manager.h>
#include <runtime/ui/imgui_dialog.h>
#include <runtime/ui/overlay/achievement_icon_cache.h>

namespace runtime {
class Runtime;
}  // namespace runtime

namespace runtime::ui {

class ImmediateDrawer;
class ImmediateTexture;

class AchievementsOverlayDialog : public ImGuiDialog {
 public:
  AchievementsOverlayDialog(ImGuiDrawer* imgui_drawer, ImmediateDrawer* immediate_drawer,
                            runtime::Runtime* runtime, runtime::system::AchievementManager* achievements);
  ~AchievementsOverlayDialog() override;

 protected:
  void OnDraw(ImGuiIO& io) override;

 private:
  // Lazily loads icon_path, or icons/<image_id>.png when icon_path is empty.
  ImmediateTexture* GetIcon(const runtime::system::AchievementInfo& achievement);

  runtime::system::AchievementManager* achievements_ = nullptr;
  AchievementIconCache icon_cache_;
};

}  // namespace runtime::ui
