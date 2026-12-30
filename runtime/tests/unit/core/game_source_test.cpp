// Données d'un jeu lues à leur source (runtime/filesystem/devices/game_source.h).
#include <unistd.h>

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include <runtime/filesystem.h>
#include <runtime/filesystem/devices/game_source.h>
#include <runtime/filesystem/devices/host_path_entry.h>

using runtime::filesystem::CreateGameDevice;
using runtime::filesystem::HostFileFor;

namespace {
namespace fs = std::filesystem;

struct TempDir {
  fs::path path = fs::temp_directory_path() / ("runtime_game_source_" + std::to_string(getpid()));
  TempDir() { fs::create_directories(path); }
  ~TempDir() { fs::remove_all(path); }
};

std::string Read(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), {}};
}

// Image XDVDFS minimale : descripteur au secteur 32, racine au secteur 33 (un fichier « a.bin »), données au secteur 34.
fs::path WriteImage(const fs::path& dir) {
  std::vector<uint8_t> image(35 * 2048, 0);
  auto u32 = [&](size_t at, uint32_t v) { std::memcpy(image.data() + at, &v, 4); };  // hôte petit-boutien
  std::memcpy(image.data() + 32 * 2048, "MICROSOFT*XBOX*MEDIA", 20);
  u32(32 * 2048 + 20, 33);
  u32(32 * 2048 + 24, 2048);
  const size_t entry = 33 * 2048;  // fils gauche et droit nuls
  u32(entry + 4, 34);
  u32(entry + 8, 5);
  image[entry + 12] = 0x80;
  image[entry + 13] = 5;
  std::memcpy(image.data() + entry + 14, "a.bin", 5);
  std::memcpy(image.data() + 34 * 2048, "alpha", 5);
  const fs::path file = dir / "jeu.iso";
  std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(image.data()), image.size());
  return file;
}
}  // namespace

TEST_CASE("Game data is read from a folder or from its disc image", "[vfs][game_source]") {
  TempDir tmp;
  std::ofstream(tmp.path / "a.bin", std::ios::binary) << "alpha";

  auto folder = CreateGameDevice("\\Game", tmp.path, true);
  REQUIRE(folder);
  auto* on_host = folder->ResolvePath("a.bin");
  REQUIRE(on_host);
  CHECK(HostFileFor(on_host) == tmp.path / "a.bin");

  auto image = CreateGameDevice("\\Disc", WriteImage(tmp.path), true);
  REQUIRE(image);
  auto* on_disc = image->ResolvePath("A.BIN");  // casse indifférente, comme sur la console
  REQUIRE(on_disc);
  const auto copy = HostFileFor(on_disc);
  REQUIRE_FALSE(copy.empty());
  CHECK(Read(copy) == "alpha");
  CHECK(HostFileFor(on_disc) == copy);
}

TEST_CASE("A file that is no disc image or package is refused", "[vfs][game_source]") {
  TempDir tmp;
  std::ofstream(tmp.path / "court.iso", std::ios::binary) << "rien";
  std::ofstream(tmp.path / "court.pkg", std::ios::binary) << "LIVE";
  CHECK_FALSE(CreateGameDevice("\\Disc", tmp.path / "court.iso", true));
  CHECK_FALSE(CreateGameDevice("\\Disc", tmp.path / "court.pkg", true));
  CHECK_FALSE(CreateGameDevice("\\Disc", tmp.path / "absent.iso", true));
}
