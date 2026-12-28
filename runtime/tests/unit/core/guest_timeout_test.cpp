/**
 * @file        tests/unit/core/guest_timeout_test.cpp
 * @brief       Délais du noyau invité : relatifs, dates absolues, moins de 1 ms, infini.
 */

#include <cstdint>
#include <limits>

#include <catch2/catch_test_macros.hpp>
#include <runtime/chrono/guest_timeout.h>

using namespace runtime::chrono;

namespace {
constexpr uint64_t kNow = 133'000'000'000'000'000ull;
constexpr int64_t kForever = std::numeric_limits<int64_t>::min();
}  // namespace

TEST_CASE("Relative guest timeouts round up", "[chrono][timeout]") {
  CHECK(GuestTimeoutMillis(0, kNow) == 0);
  CHECK(GuestTimeoutMillis(-1, kNow) == 1);
  CHECK(GuestTimeoutMillis(-5000, kNow) == 1);
  CHECK(GuestTimeoutMillis(-10000, kNow) == 1);
  CHECK(GuestTimeoutMillis(-160000, kNow) == 16);
  CHECK(GuestTimeoutMicros(-5000, kNow).count() == 500);
}

TEST_CASE("Absolute guest timeouts count from the guest clock", "[chrono][timeout]") {
  CHECK(GuestTimeoutMillis(int64_t(kNow) + 500000, kNow) == 50);
  CHECK(GuestTimeoutMicros(int64_t(kNow) + 500000, kNow).count() == 50000);
  CHECK(GuestTimeoutMillis(int64_t(kNow), kNow) == 0);
  CHECK(GuestTimeoutMillis(int64_t(kNow) - 500000, kNow) == 0);
  CHECK(GuestTimeoutMillis(1, kNow) == 0);
}

TEST_CASE("Sleep(INFINITE) saturates", "[chrono][timeout]") {
  CHECK(GuestTimeoutMillis(kForever, kNow) == std::numeric_limits<uint32_t>::max());
  CHECK(GuestTimeoutMicros(kForever, kNow) == std::chrono::hours(24 * 365 * 100));
}
