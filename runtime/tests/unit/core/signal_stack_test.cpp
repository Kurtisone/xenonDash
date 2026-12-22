// A runtime thread that exhausts its stack must still reach the fault handlers (crash trace): they run on an alternate stack.
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <csignal>
#include <cstring>

#include <sys/wait.h>
#include <unistd.h>

#include <runtime/thread.h>

namespace {
constexpr int kHandlerRan = 42;

void OnFault(int, siginfo_t*, void*) { _exit(kHandlerRan); }

volatile int g_sink = 0;
int Recurse(int depth) {  // never returns: 4 KB per level, not a tail call
  volatile char frame[4096];
  frame[depth % sizeof(frame)] = char(depth);
  return Recurse(depth + 1) + frame[0] + g_sink;
}
}  // namespace

TEST_CASE("stack overflow of a runtime thread reaches the fault handler", "[core][thread]") {
  const pid_t child = fork();
  REQUIRE(child >= 0);
  if (child == 0) {
    struct sigaction action;
    std::memset(&action, 0, sizeof(action));
    action.sa_sigaction = OnFault;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &action, nullptr);
    sigaction(SIGBUS, &action, nullptr);
    runtime::thread::Thread::CreationParameters params;
    params.stack_size = 256 * 1024;
    auto thread = runtime::thread::Thread::Create(params, [] { g_sink = Recurse(1); });
    runtime::thread::Sleep(std::chrono::seconds(20));
    _exit(1);
  }
  int status = 0;
  REQUIRE(waitpid(child, &status, 0) == child);
  REQUIRE(WIFEXITED(status));
  CHECK(WEXITSTATUS(status) == kHandlerRan);
}
