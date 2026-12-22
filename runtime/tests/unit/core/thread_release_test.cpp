// A finished thread whose handle is dropped without a wait must give its stack back: guest titles start many workers that
// way, and a joinable pthread keeps its stack until the process ends.
#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

#include <runtime/thread.h>

namespace {
// Writable mappings only: the total size also counts the 64 MiB that malloc reserves for each new thread, and never returns.
size_t WritableMiB() {
  std::ifstream maps("/proc/self/maps");
  size_t total = 0;
  for (std::string line; std::getline(maps, line);) {
    size_t start = 0, end = 0;
    char access[5] = {};
    if (std::sscanf(line.c_str(), "%zx-%zx %4s", &start, &end, access) == 3 && access[1] == 'w') total += end - start;
  }
  return total / (1024 * 1024);
}

size_t ThreadCount() {
  std::filesystem::directory_iterator tasks("/proc/self/task");
  return static_cast<size_t>(std::distance(begin(tasks), end(tasks)));
}
}  // namespace

TEST_CASE("threads released without a wait give their stack back", "[core][thread]") {
  constexpr int kThreads = 32;
  constexpr size_t kStackMiB = 16;
  const size_t before = WritableMiB();
  const size_t threads_before = ThreadCount();
  REQUIRE(before > 0);

  std::atomic<int> started{0};
  std::vector<std::unique_ptr<runtime::thread::Thread>> threads;
  for (int i = 0; i < kThreads; ++i) {
    runtime::thread::Thread::CreationParameters params;
    params.stack_size = kStackMiB * 1024 * 1024;
    threads.push_back(runtime::thread::Thread::Create(params, [&started] { ++started; }));
    REQUIRE(threads.back());
  }
  while (started < kThreads) runtime::thread::Sleep(std::chrono::milliseconds(1));
  // The routine is over, not the thread: it still marks its own Thread object as finished.
  for (int i = 0; i < 2000 && ThreadCount() > threads_before; ++i) runtime::thread::Sleep(std::chrono::milliseconds(1));
  REQUIRE(ThreadCount() <= threads_before);
  threads.clear();

  // glibc keeps up to 40 MiB of finished stacks for reuse; the rest is unmapped as each thread ends.
  constexpr size_t kAllowedMiB = kThreads * kStackMiB / 4;
  size_t grown = 0;
  for (int i = 0; i < 200; ++i) {
    const size_t now = WritableMiB();
    grown = now > before ? now - before : 0;
    if (grown < kAllowedMiB) break;
    runtime::thread::Sleep(std::chrono::milliseconds(10));
  }
  CHECK(grown < kAllowedMiB);
}

TEST_CASE("a thread can be waited on several times, then released", "[core][thread]") {
  runtime::thread::Thread::CreationParameters params;
  auto thread = runtime::thread::Thread::Create(params, [] {});
  REQUIRE(thread);
  for (int i = 0; i < 3; ++i) {
    CHECK(runtime::thread::Wait(thread.get(), false, std::chrono::seconds(5)) == runtime::thread::WaitResult::kSuccess);
  }
}
