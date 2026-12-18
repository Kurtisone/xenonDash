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

#include <runtime/cvar.h>

// Input/HID configuration flags
RTCVAR_DECLARE(bool, guide_button);
RTCVAR_DECLARE(bool, guide_chord_steam);
RTCVAR_DECLARE(std::string, hid_mappings_file);
RTCVAR_DECLARE(std::string, input_backend);
RTCVAR_DECLARE(bool, vibration);
RTCVAR_DECLARE(double, left_stick_deadzone_percentage);
RTCVAR_DECLARE(double, right_stick_deadzone_percentage);
