/**
 * @file        tests/unit/core/mutant_abandon_test.cpp
 * @brief       Mutant tenu par un fil qui finit : rendu à l'attente suivante, qui apprend l'abandon une seule fois.
 */

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include <catch2/catch_test_macros.hpp>
#include <runtime/thread.h>

using namespace std::chrono_literals;
using namespace runtime::thread;

namespace {
void Join(Thread* thread) { REQUIRE(Wait(thread, false, 5000ms) == WaitResult::kSuccess); }
}  // namespace

TEST_CASE("A mutant left by a finished thread is abandoned once", "[thread][mutant]") {
  auto mutant = Mutant::Create(false);
  auto owner = Thread::Create({}, [&] {
    Wait(mutant.get(), false, 1000ms);
    Wait(mutant.get(), false, 1000ms);  // prise récursive
  });
  Join(owner.get());
  CHECK(Wait(mutant.get(), false, 500ms) == WaitResult::kAbandoned);
  CHECK(mutant->Release());
  CHECK_FALSE(mutant->Release());
  CHECK(Wait(mutant.get(), false, 500ms) == WaitResult::kSuccess);
  CHECK(mutant->Release());
}

TEST_CASE("Thread::Exit wakes a wait already blocked on the mutant", "[thread][mutant]") {
  auto mutant = Mutant::Create(false);
  auto held = Event::CreateManualResetEvent(false);
  auto go = Event::CreateManualResetEvent(false);
  auto owner = Thread::Create({}, [&] {
    Wait(mutant.get(), false, 1000ms);
    held->Set();
    Wait(go.get(), false, 5000ms);
    Thread::Exit(0);
  });
  REQUIRE(Wait(held.get(), false, 5000ms) == WaitResult::kSuccess);
  std::atomic<int> result{-1}, index{-1};
  std::thread waiter([&] {
    auto never = Event::CreateManualResetEvent(false);
    WaitHandle* handles[] = {never.get(), mutant.get()};
    auto r = WaitAny(handles, 2, false, 2000ms);
    result = static_cast<int>(r.first);
    index = static_cast<int>(r.second);
  });
  std::this_thread::sleep_for(20ms);
  go->Set();
  waiter.join();
  CHECK(result == static_cast<int>(WaitResult::kAbandoned));
  CHECK(index == 1);
  Join(owner.get());
}

TEST_CASE("A terminated thread abandons its mutant", "[thread][mutant]") {
  auto mutant = Mutant::Create(false);
  auto held = Event::CreateManualResetEvent(false);
  auto never = Event::CreateManualResetEvent(false);
  auto owner = Thread::Create({}, [&] {
    Wait(mutant.get(), false, 1000ms);
    held->Set();
    Wait(never.get(), false, 10000ms);
  });
  REQUIRE(Wait(held.get(), false, 5000ms) == WaitResult::kSuccess);
  owner->Terminate(0);
  Join(owner.get());
  CHECK(Wait(mutant.get(), false, 500ms) == WaitResult::kAbandoned);
}

TEST_CASE("Only mutants still owned are abandoned", "[thread][mutant]") {
  auto released = Mutant::Create(false);
  std::unique_ptr<Mutant> created;
  auto owner = Thread::Create({}, [&] {
    Wait(released.get(), false, 1000ms);
    released->Release();
    auto destroyed = Mutant::Create(true);
    destroyed.reset();
    created = Mutant::Create(true);
  });
  Join(owner.get());
  CHECK(Wait(released.get(), false, 500ms) == WaitResult::kSuccess);
  CHECK(Wait(created.get(), false, 500ms) == WaitResult::kAbandoned);
}

TEST_CASE("Contended mutants stay exclusive while owners come and go", "[thread][mutant]") {
  auto a = Mutant::Create(false);
  auto b = Mutant::Create(false);
  std::atomic<int> inside{0}, errors{0}, taken{0};
  std::vector<std::thread> threads;
  for (int t = 0; t < 8; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < 200 && errors == 0; ++i) {
        std::thread([&, t, i] {
          WaitHandle* handles[] = {t % 2 ? a.get() : b.get(), t % 2 ? b.get() : a.get()};
          const auto r = WaitAll(handles, 2, false, 3000ms);
          if (r != WaitResult::kSuccess && r != WaitResult::kAbandoned) {
            ++errors;
            return;
          }
          if (inside.fetch_add(1) != 0) ++errors;
          ++taken;
          inside.fetch_sub(1);
          if ((t + i) % 3) {
            a->Release();
            b->Release();
          }
        }).join();
      }
    });
  }
  for (auto& t : threads) t.join();
  CHECK(errors == 0);
  CHECK(taken == 1600);
}
