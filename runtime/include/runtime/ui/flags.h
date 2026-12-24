/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2020 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#pragma once

#include <runtime/cvar.h>

// Presenter
RTCVAR_DECLARE(bool, present_render_pass_clear);
RTCVAR_DECLARE(bool, present_letterbox);
RTCVAR_DECLARE(int32_t, present_safe_area_x);
RTCVAR_DECLARE(int32_t, present_safe_area_y);
RTCVAR_DECLARE(std::string, present_effect);
RTCVAR_DECLARE(double, present_cas_additional_sharpness);
RTCVAR_DECLARE(int32_t, present_fsr_max_upsampling_passes);
RTCVAR_DECLARE(double, present_fsr_sharpness_reduction);
RTCVAR_DECLARE(std::string, present_fsr_quality_mode);
RTCVAR_DECLARE(bool, present_dither);
RTCVAR_DECLARE(bool, present_allow_overscan_cutoff);
RTCVAR_DECLARE(bool, host_present_from_non_ui_thread);
RTCVAR_DECLARE(int32_t, window_width);
RTCVAR_DECLARE(int32_t, window_height);
RTCVAR_DECLARE(bool, fullscreen);
RTCVAR_DECLARE(bool, fullscreen_exclusive);
RTCVAR_DECLARE(int32_t, monitor);
RTCVAR_DECLARE(std::string, video_driver);

// Picture shape (defined in src/ui/presenter.cpp)
RTCVAR_DECLARE(std::string, present_aspect);
RTCVAR_DECLARE(int32_t, present_mode_size);

namespace runtime::ui {
// Shape the picture must take in the window: present_aspect if it forces one, else the mode chosen in the console's
// settings (present_mode_size). False: none chosen. Shared by the presenter and native_gpu's own swapchain.
bool ForcedPictureShape(uint32_t& x, uint32_t& y);
// Internal resolution of native rendering (1 = the guest's 1280x720): cvar render_scale, else the chosen mode.
// 1280x720 and below, or none chosen: 1.
float RenderScale();
}  // namespace runtime::ui

// Display (guest video mode; defined in src/ui/window.cpp)
RTCVAR_DECLARE(int32_t, video_mode_width);
RTCVAR_DECLARE(int32_t, video_mode_height);
RTCVAR_DECLARE(double, video_mode_refresh_rate);
RTCVAR_DECLARE(std::string, resolution);

#if RT_HAS_VULKAN
RTCVAR_DECLARE(bool, vulkan_log_debug_messages);
RTCVAR_DECLARE(bool, vulkan_allow_present_mode_immediate);
RTCVAR_DECLARE(bool, vulkan_allow_present_mode_mailbox);
RTCVAR_DECLARE(bool, vulkan_allow_present_mode_fifo_relaxed);
RTCVAR_DECLARE(bool, vulkan_validation_enabled);
RTCVAR_DECLARE(int32_t, vulkan_device);
RTCVAR_DECLARE(bool, vulkan_prefer_geometry_shader);
RTCVAR_DECLARE(bool, vulkan_prefer_fragment_stores_and_atomics);
RTCVAR_DECLARE(bool, vulkan_prefer_vertex_pipeline_stores_and_atomics);
RTCVAR_DECLARE(bool, vulkan_prefer_fill_mode_non_solid);
RTCVAR_DECLARE(bool, vulkan_require_geometry_shader);
RTCVAR_DECLARE(bool, vulkan_require_fragment_stores_and_atomics);
RTCVAR_DECLARE(bool, vulkan_require_vertex_pipeline_stores_and_atomics);
RTCVAR_DECLARE(bool, vulkan_require_fill_mode_non_solid);
#endif  // RT_HAS_VULKAN
