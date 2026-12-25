#include <runtime/export_stats.h>

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace runtime::exportstats {
namespace {

// Format lu par tools/exports.py : en-tête de 16 octets puis kSlots enregistrements de 104 octets.
struct Record {
  char name[95];
  char kind;
  std::atomic<uint64_t> count;
};
static_assert(sizeof(Record) == 104);

constexpr size_t kSlots = 4096;
constexpr size_t kHeader = 16;
constexpr size_t kSize = kHeader + kSlots * sizeof(Record);
constexpr char kMagic[kHeader] = "XDEXPORTS1";

Record* Open() {
  const char* dir = std::getenv("RT_EXPORT_STATS");
  if (!dir || !*dir) return nullptr;
  char path[4096];
  std::snprintf(path, sizeof(path), "%s/exports-%d.bin", dir, static_cast<int>(getpid()));
  const int fd = ::open(path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    std::fprintf(stderr, "[export] %s illisible : comptage désactivé\n", path);
    return nullptr;
  }
  void* map = MAP_FAILED;
  if (::ftruncate(fd, kSize) == 0) map = ::mmap(nullptr, kSize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  ::close(fd);
  if (map == MAP_FAILED) return nullptr;
  std::memcpy(map, kMagic, kHeader);
  return reinterpret_cast<Record*>(static_cast<char*>(map) + kHeader);
}

}  // namespace

std::atomic<uint64_t>* Slot(const char* symbol, char kind) noexcept {
  static Record* const records = Open();
  if (!records) return nullptr;
  if (std::strncmp(symbol, "__imp__", 7) == 0) symbol += 7;
  static std::mutex mutex;
  const std::lock_guard<std::mutex> lock(mutex);
  for (size_t i = 0; i < kSlots; ++i) {
    Record& r = records[i];
    if (!r.name[0]) {
      std::strncpy(r.name, symbol, sizeof(r.name) - 1);
      r.kind = kind;
      return &r.count;
    }
    if (r.kind == kind && std::strncmp(r.name, symbol, sizeof(r.name) - 1) == 0) return &r.count;
  }
  return nullptr;
}

}  // namespace runtime::exportstats
