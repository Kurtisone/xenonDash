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

RTCVAR_DECLARE(bool, headless);
RTCVAR_DECLARE(bool, log_high_frequency_kernel_calls);
RTCVAR_DECLARE(uint32_t, license_mask);
RTCVAR_DECLARE(uint32_t, user_country);
RTCVAR_DECLARE(uint32_t, user_language);
RTCVAR_DECLARE(bool, kernel_pix);
RTCVAR_DECLARE(std::string, cl);
RTCVAR_DECLARE(bool, kernel_debug_monitor);
RTCVAR_DECLARE(bool, kernel_cert_monitor);
RTCVAR_DECLARE(bool, ignore_thread_priorities);
RTCVAR_DECLARE(bool, ignore_thread_affinities);
RTCVAR_DECLARE(bool, writable_code_segments);
RTCVAR_DECLARE(bool, protect_zero);
RTCVAR_DECLARE(bool, protect_on_release);
RTCVAR_DECLARE(bool, scribble_heap);
