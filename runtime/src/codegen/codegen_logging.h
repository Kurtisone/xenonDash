/**
 * @file        codegen/codegen_logging.h
 * @brief       Codegen subsystem logging category registration
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <string>
#include <vector>

#include <fmt/format.h>

#include <runtime/logging.h>

RTLOG_DEFINE_CATEGORY(codegen)

namespace runtime::codegen {

/// Per-thread log capture, active only on emission worker threads (codegen_writer.cpp):
/// messages are held with their source location and replayed in function order by the
/// writer, so the log stays identical to the serial run (tools/codegen_loop.py reads it).
class LogCapture {
 public:
  struct Entry {
    spdlog::level::level_enum level;
    const char* file;
    int line;
    const char* func;
    std::string text;
  };

  /// Capture of the current thread, nullptr = log directly.
  static LogCapture*& Current() {
    static thread_local LogCapture* current = nullptr;
    return current;
  }

  void Add(spdlog::level::level_enum level, const char* file, int line, const char* func,
           std::string text) {
    entries_.push_back({level, file, line, func, std::move(text)});
  }

  /// Emits the held messages (level already checked at capture time).
  void Replay() {
    auto* logger = ::runtime::GetLoggerRaw(::runtime::log::codegen());
    if (logger) {
      for (const auto& e : entries_) {
        logger->log(spdlog::source_loc{e.file, e.line, e.func}, e.level, "{}", e.text);
      }
    }
    entries_.clear();
  }

 private:
  std::vector<Entry> entries_;
};

}  // namespace runtime::codegen

#define RTCODEGEN_LOG_IMPL(lvl, ...)                                                          \
  do {                                                                                         \
    auto* rt_log_ptr_ = ::runtime::GetLoggerRaw(::runtime::log::codegen());                           \
    if (rt_log_ptr_ && rt_log_ptr_->should_log(lvl)) {                                       \
      if (auto* rt_cap_ = ::runtime::codegen::LogCapture::Current())                              \
        rt_cap_->Add(lvl, __FILE__, __LINE__, __FUNCTION__, fmt::format(__VA_ARGS__));        \
      else                                                                                     \
        rt_log_ptr_->log(spdlog::source_loc{__FILE__, __LINE__, __FUNCTION__}, lvl,           \
                          __VA_ARGS__);                                                        \
    }                                                                                          \
  } while (0)

/** @{ Codegen subsystem logging macros */
#define RTCODEGEN_TRACE(...) RTCODEGEN_LOG_IMPL(spdlog::level::trace, __VA_ARGS__)
#define RTCODEGEN_DEBUG(...) RTCODEGEN_LOG_IMPL(spdlog::level::debug, __VA_ARGS__)
#define RTCODEGEN_INFO(...) RTCODEGEN_LOG_IMPL(spdlog::level::info, __VA_ARGS__)
#define RTCODEGEN_WARN(...) RTCODEGEN_LOG_IMPL(spdlog::level::warn, __VA_ARGS__)
#define RTCODEGEN_ERROR(...) RTCODEGEN_LOG_IMPL(spdlog::level::err, __VA_ARGS__)
#define RTCODEGEN_CRITICAL(...) RTCODEGEN_LOG_IMPL(spdlog::level::critical, __VA_ARGS__)
/** @} */

/** @{ Codegen subsystem noisy logging macros */
#define RTCODEGEN_NOISY_TRACE(...)  \
  do {                               \
    if (!RTCVAR_GET(log_noisy))     \
      break;                         \
    RTCODEGEN_TRACE(__VA_ARGS__);   \
  } while (0)
#define RTCODEGEN_NOISY_DEBUG(...)  \
  do {                               \
    if (!RTCVAR_GET(log_noisy))     \
      break;                         \
    RTCODEGEN_DEBUG(__VA_ARGS__);   \
  } while (0)
/** @} */
