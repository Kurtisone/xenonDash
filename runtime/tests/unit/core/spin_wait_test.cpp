/**
 * @file        core/spin_wait_test.cpp
 * @brief       rt_spin_wait : le fil cède son cœur quand l'attente dure, et la voit finir
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <thread>

#include <time.h>

#include <runtime/ppc/func.h>

namespace {

double ThreadCpuMs() {
  timespec t{};
  clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
  return double(t.tv_sec) * 1e3 + double(t.tv_nsec) / 1e6;
}

}  // namespace

TEST_CASE("A long spin wait gives the core back and still ends", "[spin_wait]") {
  std::atomic<bool> done{false};
  double cpu = 0;
  std::thread waiter([&] {
    const double t0 = ThreadCpuMs();
    while (!done.load(std::memory_order_acquire))
      rt_spin_wait();
    cpu = ThreadCpuMs() - t0;
  });
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  done.store(true, std::memory_order_release);
  waiter.join();
  CHECK(cpu < 100);  // 200 ms sans les sommeils
}

TEST_CASE("Short separate waits never sleep", "[spin_wait]") {
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 400; ++i)
    rt_spin_wait();
  CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(5));
}
