/**
 * @file        runtime/logging/macros.h
 * @brief       Logging macros - parameterized, per-subsystem aliases, category definition
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <runtime/logging/api.h>

/* Implementation macro - do not call directly. Uses raw pointer for zero
   ref-count overhead and gates on should_log() to skip format evaluation. */
#define RT_LOG_IMPL(cat, lvl, ...)                                                              \
  do {                                                                                           \
    auto* rt_log_ptr_ = ::runtime::GetLoggerRaw(cat);                                               \
    if (rt_log_ptr_ && rt_log_ptr_->should_log(lvl))                                           \
      rt_log_ptr_->log(spdlog::source_loc{__FILE__, __LINE__, __FUNCTION__}, lvl, __VA_ARGS__); \
  } while (0)

#define RT_LOG_NOISY_IMPL(cat, lvl, ...) \
  do {                                    \
    if (!RTCVAR_GET(log_noisy))          \
      break;                              \
    RT_LOG_IMPL(cat, lvl, __VA_ARGS__);  \
  } while (0)

/* --- Parameterized Macros (Primary API) --------------------------------- */

/** @{ */
#define RTLOG_CAT_TRACE(cat, ...) RT_LOG_IMPL(cat, spdlog::level::trace, __VA_ARGS__)
#define RTLOG_CAT_DEBUG(cat, ...) RT_LOG_IMPL(cat, spdlog::level::debug, __VA_ARGS__)
#define RTLOG_CAT_INFO(cat, ...) RT_LOG_IMPL(cat, spdlog::level::info, __VA_ARGS__)
#define RTLOG_CAT_WARN(cat, ...) RT_LOG_IMPL(cat, spdlog::level::warn, __VA_ARGS__)
#define RTLOG_CAT_ERROR(cat, ...) RT_LOG_IMPL(cat, spdlog::level::err, __VA_ARGS__)
#define RTLOG_CAT_CRITICAL(cat, ...) RT_LOG_IMPL(cat, spdlog::level::critical, __VA_ARGS__)
/** @} */

/* --- Noisy Parameterized Macros (cvar-gated) ------------------------------ */

#define RTLOG_CAT_NOISY_TRACE(cat, ...) RT_LOG_NOISY_IMPL(cat, spdlog::level::trace, __VA_ARGS__)
#define RTLOG_CAT_NOISY_DEBUG(cat, ...) RT_LOG_NOISY_IMPL(cat, spdlog::level::debug, __VA_ARGS__)

/* --- Per-Subsystem Alias Macros - Core Category -------------------------- */

/** @{ */
#define RTLOG_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::core(), __VA_ARGS__)
#define RTLOG_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::core(), __VA_ARGS__)
#define RTLOG_INFO(...) RTLOG_CAT_INFO(::runtime::log::core(), __VA_ARGS__)
#define RTLOG_WARN(...) RTLOG_CAT_WARN(::runtime::log::core(), __VA_ARGS__)
#define RTLOG_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::core(), __VA_ARGS__)
#define RTLOG_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::core(), __VA_ARGS__)
/** @} */

/* --- Per-Subsystem Alias Macros ------------------------------------------ */

/** @{ CPU */
#define RTCPU_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::cpu(), __VA_ARGS__)
#define RTCPU_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::cpu(), __VA_ARGS__)
#define RTCPU_INFO(...) RTLOG_CAT_INFO(::runtime::log::cpu(), __VA_ARGS__)
#define RTCPU_WARN(...) RTLOG_CAT_WARN(::runtime::log::cpu(), __VA_ARGS__)
#define RTCPU_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::cpu(), __VA_ARGS__)
#define RTCPU_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::cpu(), __VA_ARGS__)
/** @} */

/** @{ APU */
#define RTAPU_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::apu(), __VA_ARGS__)
#define RTAPU_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::apu(), __VA_ARGS__)
#define RTAPU_INFO(...) RTLOG_CAT_INFO(::runtime::log::apu(), __VA_ARGS__)
#define RTAPU_WARN(...) RTLOG_CAT_WARN(::runtime::log::apu(), __VA_ARGS__)
#define RTAPU_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::apu(), __VA_ARGS__)
#define RTAPU_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::apu(), __VA_ARGS__)
/** @} */

/** @{ GPU */
#define RTGPU_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::gpu(), __VA_ARGS__)
#define RTGPU_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::gpu(), __VA_ARGS__)
#define RTGPU_INFO(...) RTLOG_CAT_INFO(::runtime::log::gpu(), __VA_ARGS__)
#define RTGPU_WARN(...) RTLOG_CAT_WARN(::runtime::log::gpu(), __VA_ARGS__)
#define RTGPU_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::gpu(), __VA_ARGS__)
#define RTGPU_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::gpu(), __VA_ARGS__)
/** @} */

/** @{ Kernel */
#define RTKRNL_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::krnl(), __VA_ARGS__)
#define RTKRNL_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::krnl(), __VA_ARGS__)
#define RTKRNL_INFO(...) RTLOG_CAT_INFO(::runtime::log::krnl(), __VA_ARGS__)
#define RTKRNL_WARN(...) RTLOG_CAT_WARN(::runtime::log::krnl(), __VA_ARGS__)
#define RTKRNL_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::krnl(), __VA_ARGS__)
#define RTKRNL_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::krnl(), __VA_ARGS__)
/** @} */

/** @{ System */
#define RTSYS_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::sys(), __VA_ARGS__)
#define RTSYS_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::sys(), __VA_ARGS__)
#define RTSYS_INFO(...) RTLOG_CAT_INFO(::runtime::log::sys(), __VA_ARGS__)
#define RTSYS_WARN(...) RTLOG_CAT_WARN(::runtime::log::sys(), __VA_ARGS__)
#define RTSYS_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::sys(), __VA_ARGS__)
#define RTSYS_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::sys(), __VA_ARGS__)
/** @} */

/** @{ Filesystem */
#define RTFS_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::fs(), __VA_ARGS__)
#define RTFS_DEBUG(...) RTLOG_CAT_DEBUG(::runtime::log::fs(), __VA_ARGS__)
#define RTFS_INFO(...) RTLOG_CAT_INFO(::runtime::log::fs(), __VA_ARGS__)
#define RTFS_WARN(...) RTLOG_CAT_WARN(::runtime::log::fs(), __VA_ARGS__)
#define RTFS_ERROR(...) RTLOG_CAT_ERROR(::runtime::log::fs(), __VA_ARGS__)
#define RTFS_CRITICAL(...) RTLOG_CAT_CRITICAL(::runtime::log::fs(), __VA_ARGS__)
/** @} */

/* --- Noisy Aliases - Per-Subsystem ---------------------------------------- */

#define RTLOG_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::core(), __VA_ARGS__)
#define RTLOG_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::core(), __VA_ARGS__)
#define RTCPU_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::cpu(), __VA_ARGS__)
#define RTCPU_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::cpu(), __VA_ARGS__)
#define RTAPU_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::apu(), __VA_ARGS__)
#define RTAPU_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::apu(), __VA_ARGS__)
#define RTGPU_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::gpu(), __VA_ARGS__)
#define RTGPU_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::gpu(), __VA_ARGS__)
#define RTKRNL_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::krnl(), __VA_ARGS__)
#define RTKRNL_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::krnl(), __VA_ARGS__)
#define RTSYS_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::sys(), __VA_ARGS__)
#define RTSYS_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::sys(), __VA_ARGS__)
#define RTFS_NOISY_TRACE(...) RTLOG_CAT_NOISY_TRACE(::runtime::log::fs(), __VA_ARGS__)
#define RTFS_NOISY_DEBUG(...) RTLOG_CAT_NOISY_DEBUG(::runtime::log::fs(), __VA_ARGS__)

/* --- Custom Category Definition ----------------------------------------- */

/**
 * Define a custom log category with Meyers singleton, guaranteed to
 * initialize on first use regardless of static init order.
 *
 * Usage (in a header):
 *   RTLOG_DEFINE_CATEGORY(codegen)
 *   #define RTCODEGEN_TRACE(...) RTLOG_CAT_TRACE(::runtime::log::codegen(), __VA_ARGS__)
 *   // ... etc for DEBUG, INFO, WARN, ERROR, CRITICAL
 *
 * Expands to an inline function runtime::log::codegen() returning LogCategoryId.
 */
#define RTLOG_DEFINE_CATEGORY(name)                                          \
  namespace runtime::log {                                                        \
  inline ::runtime::LogCategoryId name() {                                        \
    static const ::runtime::LogCategoryId id = ::runtime::RegisterLogCategory(#name); \
    return id;                                                                \
  }                                                                           \
  }

// For dynamic parents (defined via RTLOG_DEFINE_CATEGORY)
#define RTLOG_DEFINE_SUBCATEGORY(child, parent)                     \
  namespace runtime::log {                                               \
  inline ::runtime::LogCategoryId parent##_##child() {                   \
    static const ::runtime::LogCategoryId id =                           \
        ::runtime::RegisterLogSubcategory(#child, ::runtime::log::parent()); \
    return id;                                                       \
  }                                                                  \
  }

/* --- Built-in SDK Categories ---------------------------------------------- */

RTLOG_DEFINE_CATEGORY(core)
RTLOG_DEFINE_CATEGORY(cpu)
RTLOG_DEFINE_CATEGORY(apu)
RTLOG_DEFINE_CATEGORY(gpu)
RTLOG_DEFINE_CATEGORY(krnl)
RTLOG_DEFINE_CATEGORY(sys)
RTLOG_DEFINE_CATEGORY(fs)
