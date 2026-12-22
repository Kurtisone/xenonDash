/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2019 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for Runtime runtime
 */

#include <algorithm>
#include <atomic>
#include <limits>
#include <mutex>
#include <thread>
#include <utility>

#include <runtime/chrono/clock.h>
#include <runtime/cvar.h>
#include <runtime/math.h>

RTCVAR_DEFINE_BOOL(clock_no_scaling, false, "Clock",
                    "Disable clock scaling (inverted: false = scaling enabled)");

RTCVAR_DEFINE_BOOL(clock_source_raw, false, "Clock", "Use raw clock source without scaling");

namespace runtime::chrono {

// Time scalar applied to all time operations.
double guest_time_scalar_ = 1.0;
// Tick frequency of guest.
uint64_t guest_tick_frequency_ = Clock::host_tick_frequency_platform();
// Base FILETIME of the guest system from app start.
uint64_t guest_system_time_base_ = Clock::QueryHostSystemTime();

// The guest tick count is guest_base + (host now - host_base) * numerator / denominator: computed from a fixed origin, so nothing is
// lost by rounding however often it is read (adding up truncated deltas made the guest clock run 1 to 16 % slow under mftb loops, and
// samples taken before the lock made it run fast between threads). The origin moves only when the ratio changes.
// Readers take no lock: guest_clock_sequence_ is odd while the origin is being written.
struct GuestClock {
  std::atomic<uint64_t> host_base;
  std::atomic<uint64_t> guest_base{0};
  std::atomic<uint64_t> numerator{1};
  std::atomic<uint64_t> denominator{1};
};
GuestClock guest_clock_{Clock::QueryHostTickCount()};
std::atomic<uint32_t> guest_clock_sequence_{0};
std::mutex tick_mutex_;  // writers

uint64_t ScaleTicks(uint64_t ticks, uint64_t numerator, uint64_t denominator) {
  uint64_t product;
  if (!__builtin_mul_overflow(ticks, numerator, &product)) {
    return product / denominator;
  }
  return static_cast<uint64_t>(static_cast<unsigned __int128>(ticks) * numerator / denominator);
}

// new_frequency: the guest ticks counted so far are converted too, so that the guest time (ticks / frequency) goes on.
void RecomputeGuestTickScalar(uint64_t new_frequency) {
  // Create a rational number with numerator (first) and denominator (second)
  auto frac = std::make_pair(new_frequency, Clock::QueryHostTickFrequency());
  // Doing it this way ensures we don't mess up our frequency scaling and
  // precisely controls the precision the guest_time_scalar_ can have.
  if (guest_time_scalar_ > 1.0) {
    frac.first *= static_cast<uint64_t>(guest_time_scalar_ * 10.0);
    frac.second *= 10;
  } else {
    frac.first *= 10;
    frac.second *= static_cast<uint64_t>(10.0 / guest_time_scalar_);
  }
  // Keep this a rational calculation and reduce the fraction
  reduce_fraction(frac);

  std::lock_guard<std::mutex> lock(tick_mutex_);
  const uint64_t host_now = Clock::QueryHostTickCount();
  const uint64_t host_base = guest_clock_.host_base.load(std::memory_order_relaxed);
  const uint64_t guest_now =
      guest_clock_.guest_base.load(std::memory_order_relaxed) +
      ScaleTicks(host_now > host_base ? host_now - host_base : 0,
                 guest_clock_.numerator.load(std::memory_order_relaxed),
                 guest_clock_.denominator.load(std::memory_order_relaxed));

  guest_clock_sequence_.fetch_add(1, std::memory_order_relaxed);
  std::atomic_thread_fence(std::memory_order_release);
  guest_clock_.host_base.store(host_now, std::memory_order_relaxed);
  guest_clock_.guest_base.store(ScaleTicks(guest_now, new_frequency, guest_tick_frequency_),
                                std::memory_order_relaxed);
  guest_clock_.numerator.store(frac.first, std::memory_order_relaxed);
  guest_clock_.denominator.store(frac.second, std::memory_order_relaxed);
  guest_tick_frequency_ = new_frequency;
  guest_clock_sequence_.fetch_add(1, std::memory_order_release);
}

// Current guest tick count.
uint64_t UpdateGuestClock() {
  while (true) {
    const uint32_t sequence = guest_clock_sequence_.load(std::memory_order_acquire);
    if (sequence & 1) {
      std::this_thread::yield();
      continue;
    }
    const uint64_t host_base = guest_clock_.host_base.load(std::memory_order_relaxed);
    const uint64_t guest_base = guest_clock_.guest_base.load(std::memory_order_relaxed);
    const uint64_t numerator = guest_clock_.numerator.load(std::memory_order_relaxed);
    const uint64_t denominator = guest_clock_.denominator.load(std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    if (guest_clock_sequence_.load(std::memory_order_relaxed) != sequence) {
      continue;
    }

    const uint64_t host_now = Clock::QueryHostTickCount();
    if (RTCVAR_GET(clock_no_scaling)) {
      return ScaleTicks(host_now, numerator, denominator);
    }
    return guest_base + ScaleTicks(host_now > host_base ? host_now - host_base : 0, numerator, denominator);
  }
}

// Offset of the current guest system file time relative to the guest base time.
inline uint64_t QueryGuestSystemTimeOffset() {
  if (RTCVAR_GET(clock_no_scaling)) {
    return Clock::QueryHostSystemTime() - guest_system_time_base_;
  }

  auto guest_tick_count = UpdateGuestClock();

  uint64_t numerator = 10000000;  // 100ns/10MHz resolution
  uint64_t denominator = guest_tick_frequency_;
  reduce_fraction(numerator, denominator);

  return guest_tick_count * numerator / denominator;
}

uint64_t Clock::QueryHostTickFrequency() {
#if RT_CLOCK_RAW_AVAILABLE
  if (RTCVAR_GET(clock_source_raw)) {
    return host_tick_frequency_raw();
  }
#endif
  return host_tick_frequency_platform();
}
uint64_t Clock::QueryHostTickCount() {
#if RT_CLOCK_RAW_AVAILABLE
  if (RTCVAR_GET(clock_source_raw)) {
    return host_tick_count_raw();
  }
#endif
  return host_tick_count_platform();
}

double Clock::guest_time_scalar() {
  return guest_time_scalar_;
}

void Clock::set_guest_time_scalar(double scalar) {
  if (RTCVAR_GET(clock_no_scaling)) {
    return;
  }

  guest_time_scalar_ = scalar;
  RecomputeGuestTickScalar(guest_tick_frequency_);
}

std::pair<uint64_t, uint64_t> Clock::guest_tick_ratio() {
  std::lock_guard<std::mutex> lock(tick_mutex_);
  return {guest_clock_.numerator.load(std::memory_order_relaxed),
          guest_clock_.denominator.load(std::memory_order_relaxed)};
}

uint64_t Clock::guest_tick_frequency() {
  return guest_tick_frequency_;
}

void Clock::set_guest_tick_frequency(uint64_t frequency) {
  RecomputeGuestTickScalar(frequency);
}

uint64_t Clock::guest_system_time_base() {
  return guest_system_time_base_;
}

void Clock::set_guest_system_time_base(uint64_t time_base) {
  guest_system_time_base_ = time_base;
}

uint64_t Clock::QueryGuestTickCount() {
  auto guest_tick_count = UpdateGuestClock();
  return guest_tick_count;
}

uint64_t Clock::QueryGuestSystemTime() {
  if (RTCVAR_GET(clock_no_scaling)) {
    return Clock::QueryHostSystemTime();
  }

  auto guest_system_time_offset = QueryGuestSystemTimeOffset();
  return guest_system_time_base_ + guest_system_time_offset;
}

uint32_t Clock::QueryGuestUptimeMillis() {
  return static_cast<uint32_t>(std::min<uint64_t>(QueryGuestSystemTimeOffset() / 10000,
                                                  std::numeric_limits<uint32_t>::max()));
}

void Clock::SetGuestSystemTime(uint64_t system_time) {
  if (RTCVAR_GET(clock_no_scaling)) {
    // Time is fixed to host time.
    return;
  }

  // Query the filetime offset to calculate a new base time.
  auto guest_system_time_offset = QueryGuestSystemTimeOffset();
  guest_system_time_base_ = system_time - guest_system_time_offset;
}

uint32_t Clock::ScaleGuestDurationMillis(uint32_t guest_ms) {
  if (RTCVAR_GET(clock_no_scaling)) {
    return guest_ms;
  }

  constexpr uint64_t max = std::numeric_limits<uint32_t>::max();

  if (guest_ms >= max) {
    return max;
  } else if (!guest_ms) {
    return 0;
  }
  uint64_t scaled_ms =
      static_cast<uint64_t>((static_cast<uint64_t>(guest_ms) * guest_time_scalar_));
  return static_cast<uint32_t>(std::min(scaled_ms, max));
}

int64_t Clock::ScaleGuestDurationFileTime(int64_t guest_file_time) {
  if (RTCVAR_GET(clock_no_scaling)) {
    return static_cast<uint64_t>(guest_file_time);
  }

  if (!guest_file_time) {
    return 0;
  } else if (guest_file_time > 0) {
    // Absolute time.
    uint64_t guest_time = Clock::QueryGuestSystemTime();
    int64_t relative_time = guest_file_time - static_cast<int64_t>(guest_time);
    int64_t scaled_time = static_cast<int64_t>(relative_time * guest_time_scalar_);
    return static_cast<int64_t>(guest_time) + scaled_time;
  } else {
    // Relative time.
    uint64_t scaled_file_time =
        static_cast<uint64_t>((static_cast<uint64_t>(guest_file_time) * guest_time_scalar_));
    // TODO(benvanik): check for overflow?
    return scaled_file_time;
  }
}

void Clock::ScaleGuestDurationTimeval(int32_t* tv_sec, int32_t* tv_usec) {
  if (RTCVAR_GET(clock_no_scaling)) {
    return;
  }

  uint64_t scaled_sec = static_cast<uint64_t>(static_cast<uint64_t>(*tv_sec) * guest_time_scalar_);
  uint64_t scaled_usec =
      static_cast<uint64_t>(static_cast<uint64_t>(*tv_usec) * guest_time_scalar_);
  if (scaled_usec > std::numeric_limits<uint32_t>::max()) {
    uint64_t overflow_sec = scaled_usec / 1000000;
    scaled_usec -= overflow_sec * 1000000;
    scaled_sec += overflow_sec;
  }
  *tv_sec = int32_t(scaled_sec);
  *tv_usec = int32_t(scaled_usec);
}

}  // namespace runtime::chrono
