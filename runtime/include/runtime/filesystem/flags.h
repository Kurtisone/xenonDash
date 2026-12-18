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

#include <runtime/cvar.h>

RTCVAR_DECLARE(std::string, dump_source);
RTCVAR_DECLARE(std::string, dump_path);
RTCVAR_DECLARE(int32_t, filesystem_debug_log_fe_asset_ops_remaining);
RTCVAR_DECLARE(int32_t, filesystem_debug_log_team_profile_background_remaining);
