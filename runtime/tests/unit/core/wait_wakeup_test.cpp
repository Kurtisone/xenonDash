/**
 * @file        tests/unit/core/wait_wakeup_test.cpp
 * @brief       Attentes réveillées par le signal : ni sondage, ni réveil perdu, ni inscription laissée par un fil arrêté.
 */

#include <sys/resource.h>

#include <atomic>
#include <chrono>
#include <algorithm>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <runtime/thread.h>

using namespace std::chrono_literals;
using namespace runtime::thread;
using Clock = std::chrono::steady_clock;

namespace {
// Endormissements volontaires du fil pendant `wait`.
long Sleeps(const std::function<void()>& wait) {
  long count = 0;
  std::thread([&] {
    rusage before{}, after{};
    getrusage(RUSAGE_THREAD, &before);
    wait();
    getrusage(RUSAGE_THREAD, &after);
    count = after.ru_nvcsw - before.ru_nvcsw;
  }).join();
  return count;
}
}  // namespace

// Un sondage toutes les 1 ms donnait ~270 endormissements en 300 ms.
TEST_CASE("An idle wait does not poll", "[thread][wait]") {
  auto a = Event::CreateManualResetEvent(false);
  auto b = Event::CreateManualResetEvent(false);
  WaitHandle* handles[] = {a.get(), b.get()};
  CHECK(Sleeps([&] { Wait(a.get(), false, 300ms); }) < 20);
  CHECK(Sleeps([&] { Wait(a.get(), true, 300ms); }) < 20);
  CHECK(Sleeps([&] { WaitAny(handles, 2, false, 300ms); }) < 20);
  CHECK(Sleeps([&] { WaitAll(handles, 2, true, 300ms); }) < 20);
  CHECK(Sleeps([&] { AlertableSleep(300ms); }) < 20);
}

TEST_CASE("Every kind of object wakes a multiple wait", "[thread][wait]") {
  auto never = Event::CreateManualResetEvent(false);
  auto check = [&](WaitHandle* object, const std::function<void()>& signal) {
    std::atomic<int> result{-1}, index{-1};
    std::thread waiter([&] {
      WaitHandle* handles[] = {never.get(), object};
      auto r = WaitAny(handles, 2, false, 5000ms);
      result = static_cast<int>(r.first);
      index = static_cast<int>(r.second);
    });
    std::this_thread::sleep_for(20ms);
    signal();
    waiter.join();
    CHECK(result == static_cast<int>(WaitResult::kSuccess));
    CHECK(index == 1);
  };
  auto event = Event::CreateAutoResetEvent(false);
  check(event.get(), [&] { event->Set(); });
  auto semaphore = Semaphore::Create(0, 4);
  check(semaphore.get(), [&] { semaphore->Release(1, nullptr); });
  auto mutant = Mutant::Create(true);
  check(mutant.get(), [&] { mutant->Release(); });
  auto timer = Timer::CreateManualResetTimer();
  check(timer.get(), [&] { timer->SetOnceAfter(std::chrono::duration_cast<runtime::chrono::hundrednanoseconds>(1ms)); });
  std::atomic<bool> stop{false};
  auto thread = Thread::Create({}, [&] {
    while (!stop) Sleep(1ms);
  });
  check(thread.get(), [&] { stop = true; });
}

TEST_CASE("WaitAll returns once the last object is signaled and takes them all", "[thread][wait]") {
  auto a = Event::CreateAutoResetEvent(false);
  auto b = Semaphore::Create(0, 2);
  std::atomic<int> result{-1};
  std::thread waiter([&] {
    WaitHandle* handles[] = {a.get(), b.get()};
    result = static_cast<int>(WaitAll(handles, 2, false, 5000ms));
  });
  std::this_thread::sleep_for(20ms);
  a->Set();
  std::this_thread::sleep_for(20ms);
  CHECK(result == -1);
  b->Release(1, nullptr);
  waiter.join();
  CHECK(result == static_cast<int>(WaitResult::kSuccess));
  CHECK(Wait(a.get(), false, 0ms) == WaitResult::kTimeout);
  CHECK(Wait(b.get(), false, 0ms) == WaitResult::kTimeout);
}

// Le Set de b est réservé au fil déjà en attente ; celui-ci prend a : b redevient signalé, et le fil arrivé entre-temps doit
// être réveillé (il dormait jusqu'à son échéance, donc sans fin pour une attente sans délai).
TEST_CASE("A signal given back by a multiple wait wakes the next waiter", "[thread][wait]") {
  for (int round = 0; round < 20; ++round) {
    auto a = Event::CreateAutoResetEvent(false);
    auto b = Event::CreateAutoResetEvent(false);
    std::thread first([&] {
      WaitHandle* handles[] = {a.get(), b.get()};
      WaitAny(handles, 2, false, 5000ms);
    });
    std::this_thread::sleep_for(5ms);
    const auto start = Clock::now();
    a->Set();
    b->Set();
    CHECK(Wait(b.get(), false, 5000ms) == WaitResult::kSuccess);
    CHECK(Clock::now() - start < 2500ms);
    first.join();
  }
}

TEST_CASE("An alertable wait with no delay still sees a signaled object", "[thread][wait]") {
  auto idle = Event::CreateManualResetEvent(false);
  auto event = Event::CreateAutoResetEvent(true);
  WaitHandle* handles[] = {idle.get(), event.get()};
  CHECK(Wait(event.get(), true, 0ms) == WaitResult::kSuccess);
  CHECK(Wait(event.get(), true, 0ms) == WaitResult::kTimeout);
  event->Set();
  auto r = WaitAny(handles, 2, true, 0ms);
  CHECK(r.first == WaitResult::kSuccess);
  CHECK(r.second == 1);
}

TEST_CASE("SignalAndWait on a single object takes its own signal", "[thread][wait]") {
  auto event = Event::CreateAutoResetEvent(false);
  CHECK(SignalAndWait(event.get(), event.get(), false, 1000ms) == WaitResult::kSuccess);
  CHECK(Wait(event.get(), false, 0ms) == WaitResult::kTimeout);
}

TEST_CASE("A user callback ends an alertable wait only", "[thread][wait]") {
  for (int kind = 0; kind < 4; ++kind) {
    CAPTURE(kind);
    auto a = Event::CreateManualResetEvent(false);
    auto b = Event::CreateManualResetEvent(false);
    std::atomic<int> result{-1}, calls{0};
    auto thread = Thread::Create({}, [&] {
      WaitHandle* handles[] = {a.get(), b.get()};
      switch (kind) {
        case 0: result = static_cast<int>(Wait(a.get(), true)); break;
        case 1: result = static_cast<int>(WaitAny(handles, 2, true).first); break;
        case 2: result = AlertableSleep(60s) == SleepResult::kAlerted ? static_cast<int>(WaitResult::kUserCallback) : -2; break;
        default: result = static_cast<int>(Wait(a.get(), false)); break;
      }
    });
    std::this_thread::sleep_for(20ms);
    thread->QueueUserCallback([&] { ++calls; });
    if (kind == 3) {
      std::this_thread::sleep_for(20ms);
      CHECK(result == -1);
      a->Set();
    }
    REQUIRE(Wait(thread.get(), false, 5000ms) == WaitResult::kSuccess);
    CHECK(result == static_cast<int>(kind == 3 ? WaitResult::kSuccess : WaitResult::kUserCallback));
    CHECK(calls == (kind == 3 ? 0 : 1));
  }
}

// Son inscription restait sur l'objet : le signal suivant lui était réservé, et perdu.
TEST_CASE("A thread terminated while waiting does not keep the next signal", "[thread][wait]") {
  for (int kind = 0; kind < 4; ++kind) {
    CAPTURE(kind);
    auto a = Event::CreateAutoResetEvent(false);
    auto b = Event::CreateAutoResetEvent(false);
    auto thread = Thread::Create({}, [&] {
      WaitHandle* handles[] = {a.get(), b.get()};
      if (kind < 2) {
        Wait(a.get(), kind == 1);
      } else {
        WaitAny(handles, 2, kind == 3);
      }
    });
    std::this_thread::sleep_for(20ms);
    thread->Terminate(0);
    REQUIRE(Wait(thread.get(), false, 5000ms) == WaitResult::kSuccess);
    a->Set();
    CHECK(Wait(a.get(), false, 0ms) == WaitResult::kSuccess);
  }
}

// Chaque jeton est pris une fois et une seule, quel que soit le mélange d'attentes en concurrence.
TEST_CASE("Concurrent waits lose and duplicate no signal", "[thread][wait]") {
  constexpr int kThreads = 6, kPerThread = 2000;
  auto semaphore = Semaphore::Create(0, kThreads * kPerThread);
  auto event = Event::CreateAutoResetEvent(false);
  auto done = Event::CreateManualResetEvent(false);
  std::atomic<int> tokens{0}, events{0}, failures{0};
  std::vector<std::thread> waiters;
  for (int t = 0; t < kThreads; ++t) {
    waiters.emplace_back([&, t] {
      WaitHandle* handles[] = {semaphore.get(), event.get(), done.get()};
      while (true) {
        auto r = WaitAny(handles, 3, t % 2 == 0, 20000ms);
        if (r.first != WaitResult::kSuccess) {
          ++failures;
          return;
        }
        if (r.second == 0) ++tokens;
        if (r.second == 1) ++events;
        if (r.second == 2) return;
      }
    });
  }
  int sent = 0;
  for (int i = 0; i < kThreads * kPerThread; ++i) {
    semaphore->Release(1, nullptr);
    if (i % 8 == 0) {
      const int before = events;
      event->Set();
      ++sent;
      const auto limit = Clock::now() + 10s;
      while (events == before && Clock::now() < limit) std::this_thread::yield();
    }
  }
  done->Set();  // moindre priorité que le sémaphore dans l'attente : les jetons restants partent d'abord
  for (auto& w : waiters) w.join();
  CHECK(failures == 0);
  CHECK(tokens == kThreads * kPerThread);
  CHECK(events == sent);
}

// Thread::Interrupt ends the waits made inside an InterruptibleScope, and only those (guest thread termination).
TEST_CASE("Interrupt ends interruptible waits only", "[thread][wait]") {
  auto event = Event::CreateAutoResetEvent(false);
  std::atomic<int> infinite{-1}, later{-1}, plain{-1};
  std::atomic<bool> ready{false};
  auto thread = Thread::Create({}, [&] {
    ready = true;
    {
      InterruptibleScope interruptible;
      infinite = static_cast<int>(Wait(event.get(), false));
      // Sticky, and a signal stays for the others.
      event->Set();
      later = static_cast<int>(Wait(event.get(), false, 5000ms));
    }
    InterruptibleSleep(5s);
    plain = static_cast<int>(Wait(event.get(), false, 100ms));
  });
  while (!ready) std::this_thread::yield();
  std::this_thread::sleep_for(20ms);
  const auto start = Clock::now();
  thread->Interrupt();
  REQUIRE(Wait(thread.get(), false, 5000ms) == WaitResult::kSuccess);
  CHECK(Clock::now() - start < 2s);
  CHECK(infinite == static_cast<int>(WaitResult::kInterrupted));
  CHECK(later == static_cast<int>(WaitResult::kInterrupted));
  CHECK(plain == static_cast<int>(WaitResult::kSuccess));
}

// Two ticks of the same period fire on the same grid point: one wakeup of the tick thread.
TEST_CASE("Ticks of one period share a wakeup", "[thread][timer]") {
  // Written by the tick thread only, read once both timers are destroyed.
  std::vector<Clock::time_point> a, b;
  a.reserve(256);
  b.reserve(256);
  auto first = HighResolutionTimer::CreateRepeating(5ms, [&] { a.push_back(Clock::now()); });
  std::this_thread::sleep_for(2ms);
  auto second = HighResolutionTimer::CreateRepeating(5ms, [&] { b.push_back(Clock::now()); });
  std::this_thread::sleep_for(200ms);
  first.reset();
  second.reset();
  REQUIRE(a.size() > 20);
  REQUIRE(b.size() > 20);
  // Either order within a tick: each firing of the second has one of the first right beside it.
  size_t apart = 0;
  for (const auto t : b) {
    apart += std::none_of(a.begin(), a.end(), [t](auto u) { return u - t < 2ms && t - u < 2ms; });
  }
  CHECK(apart < b.size() / 4);
}
