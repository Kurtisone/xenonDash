#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include <catch2/catch_test_macros.hpp>

#include <runtime/filesystem/vfs.h>

using runtime::filesystem::VirtualFileSystem;

// Un fil monte des paquets (liens créés puis retirés) pendant que l'invité ouvre un lien : plantage
// du Dashboard au démarrage (2027-01-01, SIGSEGV dans FindSymbolicLink).
TEST_CASE("symbolic link lookup while another thread registers links", "[vfs]") {
  VirtualFileSystem vfs;
  REQUIRE(vfs.RegisterSymbolicLink("game:", "\\Device\\Game"));

  std::atomic<bool> done{false};
  std::thread writer([&] {
    for (int round = 0; round < 50; ++round) {
      for (int i = 0; i < 200; ++i) {
        vfs.RegisterSymbolicLink("package" + std::to_string(i) + ":", "\\Device\\Content\\1\\");
      }
      for (int i = 0; i < 200; ++i) {
        vfs.UnregisterSymbolicLink("package" + std::to_string(i) + ":");
      }
    }
    done = true;
  });

  std::string target;
  bool found = true;
  while (!done) {
    found = vfs.FindSymbolicLink("game:\\default.xex", target) && found;
    // Pause : le verrou n'est pas équitable, une boucle serrée affame le fil d'écriture.
    std::this_thread::sleep_for(std::chrono::microseconds(10));
  }
  writer.join();

  CHECK(found);
  CHECK(target == "\\Device\\Game");
}
