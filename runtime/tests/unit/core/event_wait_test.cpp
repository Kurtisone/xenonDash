/**
 * @file        tests/unit/core/event_wait_test.cpp
 * @brief       Attente multiple et Set/Reset immédiat (pulse) sur les événements POSIX.
 */

#include <atomic>
#include <chrono>
#include <thread>

#include <catch2/catch_test_macros.hpp>
#include <runtime/thread.h>

using namespace std::chrono_literals;
using runtime::thread::Event;
using runtime::thread::WaitHandle;
using runtime::thread::WaitResult;

// Un Set suivi aussitôt d'un Reset pendant une attente multiple doit la satisfaire (comme sur la console), même entre
// deux sondages de l'attente (amont a7cae756).
TEST_CASE("WaitAny returns the manual reset event set then reset while waiting", "[thread][event]") {
  for (int round = 0; round < 20; ++round) {
    auto a = Event::CreateManualResetEvent(false);
    auto b = Event::CreateManualResetEvent(false);
    std::atomic<int> index{-1};
    std::atomic<int> result{-1};
    std::thread waiter([&] {
      WaitHandle* handles[] = {b.get(), a.get()};
      auto r = runtime::thread::WaitAny(handles, 2, false, 2000ms);
      result = static_cast<int>(r.first);
      index = static_cast<int>(r.second);
    });
    std::this_thread::sleep_for(20ms);  // l'attente est inscrite
    a->Set();
    a->Reset();
    waiter.join();
    REQUIRE(result == static_cast<int>(WaitResult::kSuccess));
    REQUIRE(index == 1);
  }
}

TEST_CASE("Pulse wakes a thread in a multiple wait", "[thread][event]") {
  auto a = Event::CreateAutoResetEvent(false);
  auto b = Event::CreateManualResetEvent(false);
  std::atomic<int> result{-1};
  std::thread waiter([&] {
    WaitHandle* handles[] = {a.get(), b.get()};
    result = static_cast<int>(runtime::thread::WaitAny(handles, 2, false, 2000ms).first);
  });
  std::this_thread::sleep_for(20ms);
  b->Pulse();
  waiter.join();
  REQUIRE(result == static_cast<int>(WaitResult::kSuccess));
}

TEST_CASE("An unsatisfied multiple wait times out and leaves the event usable", "[thread][event]") {
  auto a = Event::CreateAutoResetEvent(false);
  auto b = Event::CreateAutoResetEvent(false);
  WaitHandle* handles[] = {a.get(), b.get()};
  REQUIRE(runtime::thread::WaitAny(handles, 2, false, 30ms).first == WaitResult::kTimeout);
  a->Set();  // aucun fil inscrit : l'événement reste signalé
  auto r = runtime::thread::WaitAny(handles, 2, false, 30ms);
  REQUIRE(r.first == WaitResult::kSuccess);
  REQUIRE(r.second == 0);
  REQUIRE(runtime::thread::WaitAny(handles, 2, false, 10ms).first == WaitResult::kTimeout);  // auto-reset consommé
}

// Set, Reset et Pulse rendent l'état d'avant l'appel (KeSetEvent/KeResetEvent, amont e2d2bee9).
TEST_CASE("Event Set Reset and Pulse report the previous signal state", "[thread][event]") {
  auto manual = Event::CreateManualResetEvent(false);
  REQUIRE_FALSE(manual->Set());
  REQUIRE(manual->Set());
  REQUIRE(manual->Reset());
  REQUIRE_FALSE(manual->Reset());
  REQUIRE_FALSE(manual->Pulse());
  REQUIRE_FALSE(manual->Reset());  // le Pulse laisse l'événement non signalé
  manual->Set();
  REQUIRE(manual->Pulse());

  auto automatic = Event::CreateAutoResetEvent(true);
  REQUIRE(automatic->Set());  // déjà signalé, aucun fil en attente
  REQUIRE(automatic->Reset());
  REQUIRE_FALSE(automatic->Reset());
}

// Deux handles du même événement dans une attente multiple : le second trylock du même verrou échouait toujours, l'attente
// tournait sans fin et ignorait son délai.
TEST_CASE("A multiple wait accepts the same event twice", "[thread][event]") {
  auto a = Event::CreateAutoResetEvent(false);
  auto b = Event::CreateManualResetEvent(false);
  WaitHandle* handles[] = {b.get(), a.get(), a.get()};
  REQUIRE(runtime::thread::WaitAny(handles, 3, false, 30ms).first == WaitResult::kTimeout);

  a->Set();
  auto any = runtime::thread::WaitAny(handles, 3, false, 30ms);
  REQUIRE(any.first == WaitResult::kSuccess);
  REQUIRE(any.second == 1);
  REQUIRE(runtime::thread::WaitAny(handles, 3, false, 10ms).first == WaitResult::kTimeout);  // consommé une seule fois

  a->Set();
  REQUIRE(runtime::thread::WaitAll(handles, 3, false, 10ms) == WaitResult::kTimeout);  // b manque : a reste signalé
  b->Set();
  REQUIRE(runtime::thread::WaitAll(handles, 3, false, 30ms) == WaitResult::kSuccess);
  REQUIRE(runtime::thread::Wait(a.get(), false, 0ms) == WaitResult::kTimeout);
}

// KeResetEvent est mis en ligne par le XDK : le jeu écrit 0 dans le SignalState de l'en-tête, sans appeler le noyau
// (sans cela, Crackdown terminait des pistes sonores à peine choisies et appelait des voix absentes).
TEST_CASE("Clearing the guest signal word resets the event", "[thread][event]") {
  for (bool manual : {false, true}) {
    std::atomic<uint32_t> word{0xFFFFFFFFu};
    auto e = manual ? Event::CreateManualResetEvent(false) : Event::CreateAutoResetEvent(false);
    e->ShareGuestSignal(&word);
    REQUIRE(word == 0);
    e->Set();
    REQUIRE(word == 0x01000000u);  // 1 gros-boutien
    word = 0;
    REQUIRE(runtime::thread::Wait(e.get(), false, 0ms) == WaitResult::kTimeout);
    auto other = Event::CreateAutoResetEvent(false);
    WaitHandle* handles[] = {e.get(), other.get()};
    REQUIRE(runtime::thread::WaitAny(handles, 2, false, 5ms).first == WaitResult::kTimeout);
    REQUIRE_FALSE(e->Set());  // rendu de KeSetEvent : l'événement n'était plus signalé
    REQUIRE(runtime::thread::Wait(e.get(), false, 0ms) == WaitResult::kSuccess);
    REQUIRE(word == (manual ? 0x01000000u : 0u));
  }
}

TEST_CASE("A thread already waiting keeps the signal cleared right after it", "[thread][event]") {
  for (bool manual : {false, true}) {
    std::atomic<uint32_t> word{0};
    auto e = manual ? Event::CreateManualResetEvent(false) : Event::CreateAutoResetEvent(false);
    e->ShareGuestSignal(&word);
    std::atomic<int> result{-1};
    std::thread waiter([&] { result = static_cast<int>(runtime::thread::Wait(e.get(), false, 2000ms)); });
    std::this_thread::sleep_for(20ms);
    e->Set();
    word = 0;
    waiter.join();
    REQUIRE(result == static_cast<int>(WaitResult::kSuccess));
    REQUIRE(runtime::thread::Wait(e.get(), false, 0ms) == WaitResult::kTimeout);
  }
}
